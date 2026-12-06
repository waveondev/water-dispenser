#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "nvs_flash.h"
#include "esp_mac.h"

#include "ble_task.h"
/* NimBLE 필수 헤더 */
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "console/console.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "app_config_flash.h"
#include "ble_parse.h"
#include "setting_cmd.h"
#include "ble_tracker_id.h"
#include "opmode_task.h"
#include "device_config.h"
#include "aws_iot_task.h"
#include "esp_central.h"
#include "app_led.h"
#include "FreeRTOS_CLI.h"
static const char *TAG = __FILE__;

#define SEC_TO_US(sec) ((uint64_t)(sec) * 1000000ULL)
#define MIN_TO_US(min) ((uint64_t)(min) * 60ULL * 1000000ULL)

#define MY_UUID128_BASE(XX, YY) \
    BLE_UUID128_DECLARE(0x9E, 0xCA, 0xDC, 0x24, 0x0E, 0xE5, 0xA9, 0xE0, \
                        0xF3, 0x93, 0xB5, 0xA3, YY, XX, 0x40, 0x6E)
// 1. 전형적인 Nordic UART 서비스(NUS) UUID 배열 구조로 재정의 (엔디안 주의)
// BLE 128비트 UUID는 역순(Little Endian)으로 배치됩니다.
// 중괄호 { } 를 제거하고 알맹이 데이터만 남겨둡니다.
#define BLE_SVC_UUID128_ARR   0x9E, 0xCA, 0xDC, 0x24, 0x0E, 0xE5, 0xA9, 0xE0,  0x93,0xF3, 0xA3, 0xB5, 0x01, 0x00, 0x40, 0x6E
#define BLE_CHR_1_UUID128_ARR 0x9E, 0xCA, 0xDC, 0x24, 0x0E, 0xE5, 0xA9, 0xE0,  0x93,0xF3, 0xA3, 0xB5, 0x03, 0x00, 0x40, 0x6E
#define BLE_CHR_2_UUID128_ARR 0x9E, 0xCA, 0xDC, 0x24, 0x0E, 0xE5, 0xA9, 0xE0,  0x93,0xF3, 0xA3, 0xB5, 0x02, 0x00, 0x40, 0x6E

static const ble_uuid128_t nus_svc_uuid = BLE_UUID128_INIT(BLE_SVC_UUID128_ARR);
static const ble_uuid128_t nus_rx_uuid  = BLE_UUID128_INIT(BLE_CHR_1_UUID128_ARR);
static const ble_uuid128_t nus_tx_uuid  = BLE_UUID128_INIT(BLE_CHR_2_UUID128_ARR);

static uint8_t own_addr_type;
static uint16_t ble_spp_svc_gatt_notify_val_handle;

static void mac_send_timer_callback(void* arg);


extern void ble_store_config_init(void);
static int ble_spp_server_gap_event(struct ble_gap_event *event, void *arg);
static void registation_timer_set(bool state, uint64_t discon_timeout);
static uint16_t current_conn_handle = BLE_HS_CONN_HANDLE_NONE;
static QueueHandle_t ble_rx_queue = NULL;
static QueueHandle_t ble_tx_queue = NULL; // 이름을 수신용(rx)에서 송신용(tx) 개념으로
static SemaphoreHandle_t g_attr_handle_mutex = NULL;
uint16_t g_ble_max_payload = 20; // ble로 최대 보낼 수 있는 Length 저장
#define BLE_TRX_TASK_STACK_SIZE (configMINIMAL_STACK_SIZE * 2)
static bool qc_mode = false;
static esp_timer_handle_t Mac_sending_timer;
static esp_timer_handle_t Registation_timer;
// NimBLE 예제에 정의된 주소 출력 함수
static volatile bool g_is_connecting = false; // 연결 진행 중 상태 플래그

client_info_t connected_clients[CONFIG_BT_NIMBLE_MAX_CONNECTIONS];

static void print_addr(const void *addr)
{
    const uint8_t *u8p = addr;
    MODLOG_DFLT(INFO, "%02x:%02x:%02x:%02x:%02x:%02x",
                u8p[5], u8p[4], u8p[3], u8p[2], u8p[1], u8p[0]);
}

static void ble_spp_server_print_conn_desc(struct ble_gap_conn_desc *desc)
{
    MODLOG_DFLT(INFO, "handle=%d our_ota_addr_type=%d our_ota_addr=", 
                desc->conn_handle, desc->our_ota_addr.type);
    print_addr(desc->our_ota_addr.val);

    MODLOG_DFLT(INFO, " peer_id_addr_type=%d peer_id_addr=", 
                desc->peer_id_addr.type);
    print_addr(desc->peer_id_addr.val);

    MODLOG_DFLT(INFO, " encrypted=%d authenticated=%d bonded=%d\n", 
                desc->sec_state.encrypted, desc->sec_state.authenticated, desc->sec_state.bonded);
}
/**
 * [추가] 주변 비콘 스캔 시작 함수
 */
static void ble_spp_client_scan(void)
{
    struct ble_gap_disc_params disc_params;


    memset(&disc_params, 0, sizeof(disc_params));
    disc_params.filter_duplicates = 0; 
    disc_params.passive = 1;           // Active 스캔 필수 (이름 요청용)

    // 🔴 [수정] 500ms 비콘 스캔을 위한 타이밍 최적화
    // interval과 window를 같게 설정하면 ESP32가 쉬지 않고 100% 확률로 계속 스캔 대기를 합니다.
    disc_params.itvl = 32;   // 32 * 0.625ms = 20ms
    disc_params.window = 32; // 20ms (100% Duty Cycle)

        int rc = ble_gap_disc(
            own_addr_type,
            BLE_HS_FOREVER,
            &disc_params,
            ble_spp_server_gap_event,
            NULL
        );

        if (rc == 0) {
            ESP_LOGI(TAG, "Scan started");
        } else {
            ESP_LOGE(TAG, "Scan start failed rc=%d", rc);
        }

}

#define DEVICE_NAME CONFIG_BLE_DEVICE_NAME
//#define DEVICE_NAME "W-100"
static void ble_spp_server_advertise(void)
{
    struct ble_gap_adv_params adv_params;
    struct ble_hs_adv_fields fields;
    struct ble_hs_adv_fields rsp_fields;
    int rc;
  
    rc = ble_gap_adv_stop();
    if (rc != 0) {
        ESP_LOGD(TAG, "adv_stop rc=%d", rc);
    }

    char device_name[30] = {0};
    if (qc_mode == true) {
        snprintf(device_name, sizeof(device_name), "%s-QC", DEVICE_NAME);
    } else {
        snprintf(device_name, sizeof(device_name), "%s-R", DEVICE_NAME);
    }

    ESP_LOGI(TAG, "DEVICE_NAME = '%s'", DEVICE_NAME);
    ESP_LOGI(TAG, "device_name = '%s', len=%d",
         device_name, (int)strlen(device_name));
    // GAP 스택 이름 업데이트
    ble_svc_gap_device_name_set(device_name);

    // 3. Main Advertising Packet (Flags + Device Name)
    memset(&fields, 0, sizeof fields);

    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;

    // 💡 ble_svc_gap_device_name() 대신 생성한 device_name을 직접 지정
    fields.name = (uint8_t *)device_name;
    fields.name_len = strlen(device_name);
    fields.name_is_complete = 1;

    rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gap_adv_set_fields 실패 rc=%d", rc); 
        return;
    }

    // 4. Scan Response Packet (Manufacturer Specific Data)
    memset(&rsp_fields, 0, sizeof rsp_fields);



    rc = ble_gap_adv_rsp_set_fields(&rsp_fields);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gap_adv_rsp_set_fields 실패 rc=%d", rc);
        return;
    }

    // 5. 광고 시작
    memset(&adv_params, 0, sizeof adv_params);

    adv_params.conn_mode = BLE_GAP_CONN_MODE_UND;
    adv_params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    adv_params.itvl_max = BLE_GAP_ADV_ITVL_MS(40);
    adv_params.itvl_min = BLE_GAP_ADV_ITVL_MS(20);

    
    adv_params.filter_policy = BLE_HCI_ADV_FILT_NONE;

    rc = ble_gap_adv_start(
        own_addr_type,
        NULL,
        BLE_HS_FOREVER,
        &adv_params,
        ble_spp_server_gap_event,
        NULL
    );
    ESP_LOGI(TAG, "ble_spp_server_advertise 완료 rc=%d", rc); 
}




uint16_t GetHandle(uint8_t index)
{
    if(index >= CONFIG_BT_NIMBLE_MAX_CONNECTIONS)
        return 0;

    return connected_clients[index].conn_handle;
}
void print_connected_clients(void)
{
    for (int i = 0; i < CONFIG_BT_NIMBLE_MAX_CONNECTIONS; i++) {
        client_info_t *client = &connected_clients[i];

        if (client->is_connected) 
        {
            APP_String_printf(
                    "[%d] conn_handle=%u, "
                    "MAC=%02X:%02X:%02X:%02X:%02X:%02X, "
                    "timer_count=%lu, "
                    "xMotionTimer=%p, "
                    "xtimer=%p\r\n",
                    i,
                    client->conn_handle,
                    client->mac_addr[0],
                    client->mac_addr[1],
                    client->mac_addr[2],
                    client->mac_addr[3],
                    client->mac_addr[4],
                    client->mac_addr[5],
                    (unsigned long)client->timer_count,
                    (void *)client->xMotionTimer,
                    (void *)client->xtimer);
        }
    }
}
static void Tracker_Motion_retry(TimerHandle_t xTimer) {
    for (int i = 0; i < CONFIG_BT_NIMBLE_MAX_CONNECTIONS; i++) {
        // 타이머 핸들이 일치하고, 현재 해당 기기가 실제로 연결되어 있는지 확인
        if (connected_clients[i].is_connected && connected_clients[i].xMotionTimer == xTimer) {
            motion_msg_send(connected_clients[i].conn_handle,connected_clients[i].attribute_handle,MOTION_START_REQUEST,2);
            break; 
        }
    }
}


void Health_Timer_Set(const uint8_t *mac, bool state)
{
    if (mac == NULL) return;

    client_info_t *client = NULL;

    // 1. MAC 주소로 해당 클라이언트 검색
    for (int i = 0; i < CONFIG_BT_NIMBLE_MAX_CONNECTIONS; i++) {
        if (connected_clients[i].is_connected && 
            memcmp(connected_clients[i].mac_addr, mac, 6) == 0) {
            
            client = &connected_clients[i]; 
            break; // 찾았으므로 루프 탈출
        }
    }

    // 2. 클라이언트를 찾지 못한 경우 방어
    if (client == NULL) {
        ESP_LOGW("TIMER", "일치하는 MAC 주소의 클라이언트를 찾을 수 없습니다.");
        return;
    }

    // 3. 타이머 객체 존재 여부 확인
    if (client->xHealthTimer == NULL) {
        ESP_LOGE("TIMER", "타이머 핸들이 NULL입니다.");
        return;
    }

    xTimerStop(client->xHealthTimer, 0);

    if (state == true) {
        xTimerStart(client->xHealthTimer, 0);
        ESP_LOGI("TIMER", "Handle %d 클라이언트의 Health 타이머 시작", client->conn_handle);
    } else {
        ESP_LOGI("TIMER", "Handle %d 클라이언트의 Health 타이머 중지", client->conn_handle);
    }
}
void Motion_Timer_Set(const uint8_t *mac, bool state)
{
    if (mac == NULL) return;

    client_info_t *client = NULL;

    // 1. MAC 주소로 해당 클라이언트 검색
    for (int i = 0; i < CONFIG_BT_NIMBLE_MAX_CONNECTIONS; i++) {
        if (connected_clients[i].is_connected && 
            memcmp(connected_clients[i].mac_addr, mac, 6) == 0) {
            
            client = &connected_clients[i]; 
            break; // 찾았으므로 루프 탈출
        }
    }

    // 2. 클라이언트를 찾지 못한 경우 방어
    if (client == NULL) {
        ESP_LOGW("TIMER", "일치하는 MAC 주소의 클라이언트를 찾을 수 없습니다.");
        return;
    }

    // 3. 타이머 객체 존재 여부 확인
    if (client->xMotionTimer == NULL) {
        ESP_LOGE("TIMER", "타이머 핸들이 NULL입니다.");
        return;
    }

    xTimerStop(client->xMotionTimer, 0);

    if (state == true) {
        xTimerStart(client->xMotionTimer, 0);
        ESP_LOGI("TIMER", "Handle %d 클라이언트의 Motion 타이머 시작", client->conn_handle);
    } else {
        ESP_LOGI("TIMER", "Handle %d 클라이언트의 Motion 타이머 중지", client->conn_handle);
    }
}


void Tracker_All_Send(uint8_t cmd, uint8_t sub_cmd)
{
    for (int i = 0; i < CONFIG_BT_NIMBLE_MAX_CONNECTIONS; i++) {
        // 타이머 핸들이 일치하고, 현재 해당 기기가 실제로 연결되어 있는지 확인
        if (connected_clients[i].is_connected) {
            motion_msg_send(connected_clients[i].conn_handle,connected_clients[i].attribute_handle,cmd,sub_cmd);
        }
    }
}
#include "esp_random.h"

static void Health_send(TimerHandle_t xTimer) {
    for (int i = 0; i < CONFIG_BT_NIMBLE_MAX_CONNECTIONS; i++) {
        // 타이머 핸들이 일치하고, 현재 해당 기기가 실제로 연결되어 있는지 확인
        if (connected_clients[i].is_connected && connected_clients[i].xHealthTimer == xTimer) {
            motion_msg_send(connected_clients[i].conn_handle,connected_clients[i].attribute_handle, HEALTH_DATA_REQUEST,1);
            break; 
        }
    }
    ESP_LOGI(TAG," Health_send 종료");
}
static void Tracker_Motion_send(TimerHandle_t xTimer) {
    for (int i = 0; i < CONFIG_BT_NIMBLE_MAX_CONNECTIONS; i++) {
        // 타이머 핸들이 일치하고, 현재 해당 기기가 실제로 연결되어 있는지 확인
        if (connected_clients[i].is_connected && connected_clients[i].xtimer == xTimer) {
            connected_clients[i].timer_count++;
            uint16_t conn_handle = connected_clients[i].conn_handle;
            app_config_t* app_config = get_app_config();
            if(connected_clients[i].timer_count % app_config->motion_data_time == 0)
            {
                if(connected_clients[i].data == NULL)
                    motion_msg_send(conn_handle,connected_clients[i].attribute_handle, MOTION_START_REQUEST,1);
            }

            break; 
        }
    }
}

#define BLACK_LIST_COUNT 2
typedef struct {
    /* [Group 1] 4바이트 정렬 멤버 (총 28 바이트) */
    TimerHandle_t xblacktimer;     // 4B (Offset 0)
    uint8_t mac[6];
} black_info_t;
black_info_t black_info[BLACK_LIST_COUNT];
bool Black_check(uint8_t* mac)
{
    for (int i = 0; i < BLACK_LIST_COUNT; i++) {
        if (black_info[i].xblacktimer != NULL) {
            if(memcmp(black_info[i].mac,mac,6) == 0)
                return false;
        }
    }
    return true;
}
static void Black_Timeout(TimerHandle_t xTimer) {
    for (int i = 0; i < BLACK_LIST_COUNT; i++) {
        if (black_info[i].xblacktimer == xTimer) {
            black_info[i].xblacktimer = NULL; // = 로 수정 및 Delete 전 초기화
            xTimerDelete(xTimer, 0);
            return;
        }
    }
}
void black_list_init(uint8_t* mac, uint32_t sec)
{
    if (mac == NULL || sec == 0) return; // 0초 들어올 때 FreeRTOS Assert 리셋 방지
    
    for (int i = 0; i < BLACK_LIST_COUNT; i++) {
        if (black_info[i].xblacktimer == NULL) {
            memcpy(black_info[i].mac, mac, 6);
            black_info[i].xblacktimer = xTimerCreate("black", pdMS_TO_TICKS(sec * 1000), pdFALSE, NULL, Black_Timeout);
            if (black_info[i].xblacktimer != NULL) {
                client_terminate(mac);
                xTimerStart(black_info[i].xblacktimer, 0);
            }
            break; // 1개 슬롯만 등록 후 루프 종료
        }
    }
}

// 1. CONNECT 이벤트 발생 시 저장
client_info_t* add_client(uint16_t conn_handle, const uint8_t *mac) {
    for (int i = 0; i < CONFIG_BT_NIMBLE_MAX_CONNECTIONS; i++) {
        if (!connected_clients[i].is_connected) {
            connected_clients[i].conn_handle = conn_handle;
            for (int j = 0; j < 6; j++)
            {
                connected_clients[i].mac_addr[j] = mac[5 - j];
            }
            ESP_LOGI(TAG," add_client = %02x%02x%02x%02x%02x%02x",connected_clients[i].mac_addr[0],connected_clients[i].mac_addr[1],connected_clients[i].mac_addr[2],connected_clients[i].mac_addr[3],connected_clients[i].mac_addr[4],connected_clients[i].mac_addr[5]);
            connected_clients[i].is_connected = true;
            connected_clients[i].xtimer = xTimerCreate("adv_delay", pdMS_TO_TICKS(1000), pdTRUE, NULL, Tracker_Motion_send);
            connected_clients[i].xMotionTimer = xTimerCreate("motion", pdMS_TO_TICKS(1000), pdTRUE, NULL, Tracker_Motion_retry);
            connected_clients[i].xHealthTimer = xTimerCreate("health", pdMS_TO_TICKS(3000), pdFALSE, NULL, Health_send);

            
            connected_clients[i].first_delay_ms = (esp_random() % 20) + 1;     
            xTimerStart(connected_clients[i].xtimer, 0);            
            return &connected_clients[i];
        }
    }
    return NULL;
}
client_info_t* get_conn_client_by_mac(const uint8_t *mac)
{
    if (mac == NULL) {
        return NULL;
    }

    for (int i = 0; i < CONFIG_BT_NIMBLE_MAX_CONNECTIONS; i++) {
        // 연결된 상태이고 MAC 주소가 6바이트 일치하는지 확인
        if (connected_clients[i].is_connected && 
            memcmp(connected_clients[i].mac_addr, mac, 6) == 0) {
            
            return &connected_clients[i];
        }
    }

    // 일치하는 클라이언트를 찾지 못한 경우
    return NULL; 
}

uint8_t count_client(void)
{
    uint8_t active_conn_cnt = 0;
    for (int i = 0; i < CONFIG_BT_NIMBLE_MAX_CONNECTIONS; i++) {
        if (connected_clients[i].is_connected) {
            active_conn_cnt++;
        }
    }

    return active_conn_cnt;
}
void client_terminate_all(void)
{
    for (int i = 0; i < CONFIG_BT_NIMBLE_MAX_CONNECTIONS; i++) {
        if (connected_clients[i].is_connected) {
            client_terminate(connected_clients[i].mac_addr);
        }
    }
}
void client_terminate(uint8_t* mac)
{
    for (int i = 0; i < CONFIG_BT_NIMBLE_MAX_CONNECTIONS; i++) {
        if (connected_clients[i].is_connected && memcmp(mac,connected_clients[i].mac_addr,6) == 0) {
            ble_gap_terminate(connected_clients[i].conn_handle,BLE_ERR_REM_USER_CONN_TERM);
            connected_clients[i].is_connected = false;
            connected_clients[i].conn_handle = BLE_HS_CONN_HANDLE_NONE;
            xTimerStop(connected_clients[i].xtimer, 0);
            xTimerDelete(connected_clients[i].xtimer, 0);
            xTimerStop(connected_clients[i].xMotionTimer, 0);
            xTimerDelete(connected_clients[i].xMotionTimer, 0);
            xTimerStop(connected_clients[i].xHealthTimer, 0);
            xTimerDelete(connected_clients[i].xHealthTimer, 0);
            memset(&connected_clients[i],0,sizeof(connected_clients[i]));
        }
    }
}
// 2. DISCONNECT 이벤트 발생 시 삭제
void remove_client(uint16_t conn_handle) {
    for (int i = 0; i < CONFIG_BT_NIMBLE_MAX_CONNECTIONS; i++) {
        if (connected_clients[i].is_connected && connected_clients[i].conn_handle == conn_handle) {
            connected_clients[i].is_connected = false;
            connected_clients[i].conn_handle = BLE_HS_CONN_HANDLE_NONE;
            xTimerStop(connected_clients[i].xtimer, 0);
            xTimerDelete(connected_clients[i].xtimer, 0);
            xTimerStop(connected_clients[i].xMotionTimer, 0);
            xTimerDelete(connected_clients[i].xMotionTimer, 0);
            xTimerStop(connected_clients[i].xHealthTimer, 0);
            xTimerDelete(connected_clients[i].xHealthTimer, 0);
            memset(&connected_clients[i],0,sizeof(connected_clients[i]));
            break;
        }
    }
}
// 지연 광고 재개 콜백 함수
static void delay_scan_timer_cb(TimerHandle_t xTimer) {

        ESP_LOGI("BLE_GAP", "지연 후 scan 재개...");
        ble_spp_client_scan();

}
// 지연 광고 재개 콜백 함수
static void delay_adv_timer_cb(TimerHandle_t xTimer) {
    
    // 현재 활성 연결 수가 최대 연결 수보다 적을 때만 재개
   // if (count_client() < CONFIG_BT_NIMBLE_MAX_CONNECTIONS) {
        ESP_LOGI("BLE_GAP", "지연 후 광고 재개...");
        ble_spp_server_advertise(); // 프로젝트의 실제 광고 함수 호출
        //ble_spp_client_scan();
    //}
}

static void ble_spp_client_write_subscribe(const struct peer *peer, client_info_t* client)
{
    uint8_t value[2];
    int rc;
    const struct peer_dsc *dsc;

    /* 128-bit UUID 적용:
     * CCCD(0x2902)는 16-bit 표준 Descriptor이므로 BLE_UUID16_DECLARE를 유지하고,
     * Service 및 Characteristic UUID 부분만 128-bit (.u)로 변경합니다.
     */
    dsc = peer_dsc_find_uuid(peer,
                            &nus_svc_uuid.u,
                            &nus_tx_uuid.u, // Notify를 수신할 TX Characteristic의 UUID
                            BLE_UUID16_DECLARE(BLE_GATT_DSC_CLT_CFG_UUID16));
    if (dsc == NULL) {
        MODLOG_DFLT(ERROR, "Error: Peer lacks a CCCD for the characteristic\n");
        goto err;
    }

    value[0] = 1;
    value[1] = 0;
    rc = ble_gattc_write_flat(peer->conn_handle, dsc->dsc.handle,
                              value, sizeof(value), NULL, NULL);

    if (rc != 0) {
        MODLOG_DFLT(ERROR, "Error: Failed to subscribe to characteristic; rc=%d\n", rc);
        goto err;
    }
    return;

err:
    /* Terminate the connection. */
    ble_gap_terminate(peer->conn_handle, BLE_ERR_REM_USER_CONN_TERM);
}

static void ble_spp_client_set_handle(const struct peer *peer, client_info_t* client)
{
    const struct peer_chr *chr;
    const struct peer_dsc *dsc;
    uint8_t value[2];

    // 128-bit RX Characteristic UUID로 검색 (데이터를 쓸 주소)
    chr = peer_chr_find_uuid(peer,
                             &nus_svc_uuid.u,
                             &nus_rx_uuid.u);

    if (chr == NULL) {
        MODLOG_DFLT(ERROR, "Error: Peer lacks SPP characteristic\n");
        return;
    }

    if (g_attr_handle_mutex != NULL) {
        xSemaphoreTake(g_attr_handle_mutex, portMAX_DELAY);
    }
    
    client->attribute_handle = chr->chr.val_handle;
    MODLOG_DFLT(INFO, "attribute_handle %x\n", client->attribute_handle);

    if (g_attr_handle_mutex != NULL) {
        xSemaphoreGive(g_attr_handle_mutex);
    }

    // Notification 구독용 CCCD(0x2902) Descriptor Handle 검색
    dsc = peer_dsc_find_uuid(peer,
                             &nus_svc_uuid.u,
                             &nus_tx_uuid.u,
                             BLE_UUID16_DECLARE(BLE_GATT_DSC_CLT_CFG_UUID16));
    if (dsc == NULL) {
        MODLOG_DFLT(ERROR, "Error: Peer lacks a CCCD for the subscribable characteristic\n");
        return;
    }

    value[0] = 1;
    value[1] = 0;
    ble_gattc_write_flat(peer->conn_handle, dsc->dsc.handle,
                          value, sizeof(value), NULL, NULL);
}
/**
 * Called when service discovery of the specified peer has completed.
 */
static void
ble_spp_client_on_disc_complete(const struct peer *peer, int status, void *arg)
{
    if (status != 0) {
        /* Service discovery failed.  Terminate the connection. */
        MODLOG_DFLT(ERROR, "Error: Service discovery failed; status=%d "
                    "conn_handle=%d\n", status, peer->conn_handle);
        ble_gap_terminate(peer->conn_handle, BLE_ERR_REM_USER_CONN_TERM);
        return;
    }
    client_info_t* client = (client_info_t*) arg;
    /* Service discovery has completed successfully.  Now we have a complete
     * list of services, characteristics, and descriptors that the peer
     * supports.
     */
    MODLOG_DFLT(INFO, "Service discovery complete; status=%d "
                "conn_handle=%d\n", status, peer->conn_handle);

    ble_spp_client_set_handle(peer,client);
    ble_spp_client_write_subscribe(peer,client);

}

static int ble_spp_server_gap_event(struct ble_gap_event *event, void *arg)
{
    struct ble_gap_conn_desc desc;
    struct ble_hs_adv_fields fields;
    int rc;


    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:

        MODLOG_DFLT(INFO, "connection %s; status=%d \n",
                    event->connect.status == 0 ? "established" : "failed", event->connect.status);
        ESP_LOGE(TAG, "BLE_GAP_EVENT_CONNECT");

        if (ble_gap_conn_find(event->connect.conn_handle, &desc) == 0) {
            ble_spp_server_print_conn_desc(&desc);
        }

        if (desc.role == BLE_GAP_ROLE_MASTER) { // 또는 BLE_GAP_ROLE_CENTRAL
            if (event->connect.status == 0) {  
                g_is_connecting = false; // 연결 완료(성공 또는 타임아웃/실패) 시 해제
                ESP_LOGI("BLE", "[Central 모드] 내가 상대방(Peripheral)에게 직접 연결함!");
                client_info_t* client = add_client(event->connect.conn_handle, desc.peer_ota_addr.val);
                ESP_LOGI("BLE_GAP", "현재 연결된 기기 수: %d / %d(%d)", 
                        count_client(), CONFIG_BT_NIMBLE_MAX_CONNECTIONS,event->connect.conn_handle);
                rc = peer_add(event->connect.conn_handle);
                if (rc != 0) {
                    MODLOG_DFLT(ERROR, "Failed to add peer; rc=%d\n", rc);
                    return 0;
                }
                /* Perform service discovery. */
                rc = peer_disc_all(event->connect.conn_handle,
                                ble_spp_client_on_disc_complete, client);
                if (rc != 0) {
                    MODLOG_DFLT(ERROR, "Failed to discover services; rc=%d\n", rc);
                    return 0;
                }

            } 

        } else if (desc.role == BLE_GAP_ROLE_SLAVE) { // 또는 BLE_GAP_ROLE_PERIPHERAL
        // 1. 연결 성공 시 (status == 0)
            if (event->connect.status == 0) {  
                current_conn_handle = event->connect.conn_handle;
                if (esp_timer_is_active(Mac_sending_timer)) {
                    esp_timer_stop(Mac_sending_timer);
                }
                if (esp_timer_is_active(Registation_timer)) {
                    esp_timer_stop(Registation_timer);
                } 
                ESP_ERROR_CHECK(esp_timer_start_periodic(Mac_sending_timer,    3000000));


            } 
            if (event->connect.status == 26) {  
                
                if (ble_gap_conn_find(event->connect.conn_handle, &desc) == 0) {
                    // 2. 클라이언트 목록 배열에 추가!
                    add_client(event->connect.conn_handle, desc.peer_ota_addr.val);
                        ESP_LOGI("BLE", "conn_itvl       = %u (%.2f ms)",
                    desc.conn_itvl, desc.conn_itvl * 1.25f);

                    ESP_LOGI("BLE", "conn_latency    = %u",
                            desc.conn_latency);

                    ESP_LOGI("BLE", "supervision_timeout = %u (%.2f ms)",
                            desc.supervision_timeout,
                            desc.supervision_timeout * 10.0f);
                }
                ESP_LOGI("BLE_GAP", "현재 연결된 기기 수: %d / %d(%d)", 
                            count_client(), CONFIG_BT_NIMBLE_MAX_CONNECTIONS,event->connect.conn_handle);
            } 
        }
        

        delay_scan_timer_cb(NULL);

        return 0;
        case BLE_GAP_EVENT_NOTIFY_RX:

        uint8_t rx_buffer[64] = {0};
        uint16_t data_len = OS_MBUF_PKTLEN(event->notify_rx.om);
        struct ble_gap_conn_desc desc;
        uint16_t conn_handle = event->notify_rx.conn_handle;
        const uint8_t *mac = NULL;
        // 1. conn_handle로 상대방 기기 정보(MAC 주소 포함) 조회
        if (ble_gap_conn_find(conn_handle, &desc) == 0) {
            // desc.peer_ota_addr.val 에 6바이트 MAC 주소가 담겨있습니다. (Little Endian)
            mac = desc.peer_ota_addr.val;
            if (data_len > 0 && ble_rx_queue != NULL) {
                
                // 1. 구조체 변수를 스택에 임시 선언
                ble_data_msg_t msg;
                os_mbuf_copydata(event->notify_rx.om, 0, data_len, rx_buffer);
                // 2. 실제 복사할 데이터 길이 계산 및 구조체 입력
                msg.conn_handle = event->notify_rx.conn_handle;
                msg.len = data_len; 
                for (int j = 0; j < 6; j++)
                {
                    msg.mac[j] = mac[5 - j];
                }
                // 3. ★ 매우 중요: 힙(Heap) 영역에 실제 데이터를 담을 공간 할당!
                msg.data = (uint8_t *)malloc(msg.len);
                if (msg.data == NULL) {
                    ESP_LOGE("BLE_RX", "Failed to allocate memory for RX data!");
                    return 0; // 메모리가 부족할 때 NimBLE에 에러 반환
                }
                memcpy(msg.data, rx_buffer, msg.len);
                // 5. 큐로 구조체 메시지 송신 (구조체 내부의 '포인터 주소값'만 복사되어 전달됩니다)
                if (xQueueSend(ble_rx_queue, &msg, 0) != pdPASS) {
                    ESP_LOGW("BLE_RX", "Queue full! Dropping packet and freeing memory.");
                    // 큐가 꽉 차서 전송에 실패했다면, 메모리가 공중에 붕 뜨지 않게 여기서 즉시 해제해 주어야 합니다!
                    free(msg.data); 
                }
            }
            ESP_LOGI("BLE_RX", "[MAC: %02X:%02X:%02X:%02X:%02X:%02X] Notify 수신 (Handle: %d, Len: %d)",
                    mac[5], mac[4], mac[3], mac[2], mac[1], mac[0],
                    conn_handle, data_len);
        } else {
            ESP_LOGI("BLE_RX", "[Conn Handle: %d] Notify 수신 (Len: %d)", conn_handle, data_len);
        }

        /* Attribute data is contained in event->notify_rx.om. Use
         * `os_mbuf_copydata` to copy the data received in notification mbuf */
        return 0;
    case BLE_GAP_EVENT_DISCONNECT:
        
        MODLOG_DFLT(INFO, "disconnect; reason=%d \n", event->disconnect.reason);
        if(current_conn_handle == event->disconnect.conn.conn_handle)
        {
            ESP_LOGE(TAG, "Peri BLE_GAP_EVENT_DISCONNECT");
            led_bit_disable(PAIRING_BIT);
            current_conn_handle = BLE_HS_CONN_HANDLE_NONE;
        }
        else
        {
                remove_client(event->disconnect.conn.conn_handle);
                if (esp_timer_is_active(Mac_sending_timer)) {
                    esp_timer_stop(Mac_sending_timer);
                }

                peer_delete(event->disconnect.conn.conn_handle);


        }

        delay_scan_timer_cb(NULL);

        //delay_adv_timer_cb(NULL);
        return 0;

    case BLE_GAP_EVENT_SUBSCRIBE:
        MODLOG_DFLT(INFO, "subscribe event; conn_handle=%d attr_handle=%d \n",
                    event->subscribe.conn_handle, event->subscribe.attr_handle);

        return 0;

    case BLE_GAP_EVENT_ADV_COMPLETE:
           ESP_LOGE(TAG, "BLE_GAP_EVENT_ADV_COMPLETE");
        return 0;
    case BLE_GAP_EVENT_DISC_COMPLETE:

        ESP_LOGI(TAG, "Scan stopped");
        return 0;
    case BLE_GAP_EVENT_CONN_UPDATE:
            MODLOG_DFLT(INFO, "Connection updated; status=%d\n", event->conn_update.status);
            
            // 현재 커넥션 핸들의 세부 정보를 가져옵니다.
            if (ble_gap_conn_find(event->conn_update.conn_handle, &desc) == 0) {
                MODLOG_DFLT(INFO, "--- BLE Conn Parameters ---\n");
                MODLOG_DFLT(INFO, "Conn Interval: %d (%.2f ms)\n", desc.conn_itvl, desc.conn_itvl * 1.25);
                MODLOG_DFLT(INFO, "Slave Latency: %d\n", desc.conn_latency);
                MODLOG_DFLT(INFO, "Supervision Timeout: %d (%d ms)\n", desc.supervision_timeout, desc.supervision_timeout * 10);
                
                // 💡 NimBLE 버전에 따라 desc 구조체 내부에 sec_state나 다른 멤버로 PHY가 찍히기도 하지만,
                // 가장 확실한 방법은 연결 직후 nRF52나 폰이 2Mbps를 지원하는지 '조회'하는 기능을 넣는 것입니다.
            }
            return 0;
    // 🔴 [추가] 주변에서 비콘 패킷을 가로챘을 때 일어나는 이벤트
    case BLE_GAP_EVENT_DISC:
    {
        uint8_t ev_type = event->disc.event_type;
        bool is_connectable = false;


        rc = ble_hs_adv_parse_fields(&fields, event->disc.data, event->disc.length_data);
        if (rc != 0) {
            return 0;
        }
        int name_len = 0;
        //#define DEVICE_STR "Pallo_T"
        #define DEVICE_STR "Pallo"
        if (fields.name != NULL && fields.name_len > 0) {
            if (strncmp((const char*)fields.name, DEVICE_STR, strlen(DEVICE_STR)) != 0) {
                return 0; // 이름이 없거나 "T100"으로 시작하지 않으면 차단
            }          
            name_len = fields.name_len;
        }     
        else 
            return 0;    

        // 1. 연결 가능 여부 판별
        if (ev_type == BLE_HCI_ADV_RPT_EVTYPE_ADV_IND || 
            ev_type == BLE_HCI_ADV_RPT_EVTYPE_DIR_IND) {
            if(name_len == strlen(DEVICE_STR))
                is_connectable = true;
            
        }

        Tracker_Device_t* Tracker_Device = Get_Tracker_Device(event->disc.addr.val);
        
        // 현재 패킷에서 이름을 추출해 봅니다.
        char current_packet_name[32] = "";
        if (Tracker_Device != NULL) {
            // 이번 패킷에 이름은 없지만 기존 캐시 리스트에 저장된 이름이 있다면 가져옵니다.
            strcpy(current_packet_name, Tracker_Device->dev_info.name);
        }
        else
        {
            memcpy(current_packet_name, fields.name, name_len);
            current_packet_name[name_len] = '\0';
        }


        // -----------------------------------------------------------------
        // 3. ⚡️ Service UUID 16-bit 검사 (0x1234 인지 확인)
        // -----------------------------------------------------------------
        if (fields.svc_data_uuid16 == NULL || fields.svc_data_uuid16_len <= 0) {
            return 0; // 서비스 데이터가 아예 없으면 차단
        }


        // 주변 기기 정보를 통합 저장할 저장소 (최대 20개)
        app_config_t* app_config = get_app_config();
// 1. UUID 2바이트 추출 (Little Endian 기준)
        uint16_t svc_uuid = (fields.svc_data_uuid16[1] << 8) | fields.svc_data_uuid16[0];
        char env_data[20] = {0};

        // 2. 실제 데이터 추출
        // 전체 길이에서 UUID(2바이트)를 제외한 나머지가 실제 데이터입니다.
        if (fields.svc_data_uuid16_len > 2) {
            uint8_t data_len = fields.svc_data_uuid16_len - 2;
            const uint8_t* p_data = fields.svc_data_uuid16 + 2;

            if(data_len < sizeof(env_data))
            {
                memcpy(env_data, (char*)p_data, data_len);

            }
            else 
            {
                return 0;
            }

        } else {
            return 0;
        }
        dev_info_t dev_list;
        memset(&dev_list, 0,sizeof(dev_info_t));
        for (int i = 0; i < 6; i++)
        {
            dev_list.addr[i] = event->disc.addr.val[5-i];
        }
        if(is_connectable && Black_check(dev_list.addr)
            &&  aws_connected_state() && strcmp(env_data, app_config->env_mode) == 0
        )
        {
            // [패킷 수신 처리 블록]
            if (!g_is_connecting && count_client() < (CONFIG_BT_NIMBLE_MAX_CONNECTIONS - 1)) {
                
                // 1. 즉시 플래그를 세워 뒤따라오는 큐 잔여 패킷 차단
                g_is_connecting = true;

                // 2. 스캔 취소
                ble_gap_disc_cancel();

                // 3. 연결 시도
                rc = ble_gap_connect(own_addr_type, &event->disc.addr, 10000, NULL, ble_spp_server_gap_event, NULL);
                if (rc != 0) {
                    ESP_LOGE(TAG, "연결 시도 실패 (rc=%d), 스캔 재개", rc);
                    g_is_connecting = false; // 실패했으므로 플래그 복구
                    ble_spp_client_scan();
                }
            }
        }
        if (svc_uuid == 0x1234)
        {
            if (event->disc.rssi < app_config->gate_way_rssi_th)
            {
                return 0; // RSSI 기준 미달 차단
            }
        }
        else if (svc_uuid == 0x4321)
        {
            if (event->disc.rssi < -50)
            {
                return 0; // RSSI 기준 미달 차단
            }
        }
        else
        {
            return 0; // 다른 서비스 UUID는 차단
        }
        strcpy((char*)dev_list.env_data, env_data);    
        // 최신 이름과 RSSI 데이터 업데이트 저장
        strcpy(dev_list.name, current_packet_name);
        dev_list.rssi = event->disc.rssi;
        //ESP_LOGI(TAG,"UUID: 0x%04X, Data Len: %d, Data: %s ", svc_uuid, data_len,env_data);
        Tracker_In_ID(&dev_list, dev_list.name);

        return 0;
    }

    default:
        return 0;
    }
}

static void ble_spp_server_on_reset(int reason)
{
    MODLOG_DFLT(ERROR, "Resetting state; reason=%d\n", reason);
}

static void ble_spp_server_on_sync(void)
{
    int rc = ble_hs_util_ensure_addr(0);
    assert(rc == 0);

    rc = ble_hs_id_infer_auto(0, &own_addr_type);
    if (rc != 0) {
        MODLOG_DFLT(ERROR, "error determining address type; rc=%d\n", rc);
        return;
    }

    // 내 신호 전송 시작

    //app_wifi_config_t* wifi_config = get_wifi_config();
    if(read_nvs_registration_flag() == false)
        ble_advertising_reset(true);
    // 🔴 [추가] 동기화 완료 후 비콘 스캔 엔진 가동
    ble_spp_client_scan();
}

void ble_spp_server_host_task(void *param)
{
    MODLOG_DFLT(INFO, "BLE Host Task Started\n");
    nimble_port_run();
    nimble_port_freertos_deinit();
}
struct ble_npl_event adv_update_event;
static bool advertising_flag = false;
void ble_advertising_reset(bool state)
{

    advertising_flag = state;
    ESP_LOGI(TAG, "ble_advertising_reset %d", state?1:0); 
    ble_npl_eventq_put(
    nimble_port_get_dflt_eventq(),
    &adv_update_event
    );
}
static void registation_timer_set(bool state, uint64_t discon_timeout)
{
    if(state)
    {
        esp_timer_start_once(Registation_timer, SEC_TO_US(discon_timeout));
        ESP_LOGI(TAG, "Registation_timer set"); 
    }
}
static void adv_update_event_fn(struct ble_npl_event *ev)
{
    // 여기서는 NimBLE host context

    if (esp_timer_is_active(Registation_timer)) {
        ESP_LOGI(TAG, "Registation_timer reset"); 
        esp_timer_stop(Registation_timer);
    } 
    led_bit_disable(PAIRING_BIT);
    ble_gap_adv_stop();
    bool *p_flag = (bool *)ble_npl_event_get_arg(ev);
    bool is_enabled = (p_flag != NULL) ? *p_flag : false;
    if (is_enabled) {
        led_bit_enable(PAIRING_BIT);
        // true일 때 로직
        registation_timer_set(true,300);
        ESP_LOGI(TAG, "adv_update_event_fn %d", is_enabled? 1:0); 
        delay_adv_timer_cb(NULL);
    }
}
/**
 * GATT 캐릭터리스틱 처리 (중괄호 블록을 넣어 컴파일 에러 완전 수정)
 */
static int ble_svc_gatt_handler(uint16_t conn_handle, uint16_t attr_handle, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    switch (ctxt->op) {
    case BLE_GATT_ACCESS_OP_WRITE_CHR: 
    { // 🟢 중괄호 추가로 switch-unreachable 변수선언 문제 해결
        uint16_t data_len = OS_MBUF_PKTLEN(ctxt->om);
        int8_t rssi = 0;
        // 현재 연결 핸들(conn_handle)의 RSSI를 조회합니다.

        struct ble_gap_conn_desc desc;
        uint8_t peer_mac[6] = {0};

        if (ble_gap_conn_find(conn_handle, &desc) == 0) {
            // desc.peer_id_addr.val 에 6바이트 MAC 주소가 들어있습니다.
            memcpy(peer_mac, desc.peer_id_addr.val, 6);
            
            // NimBLE의 MAC 주소 배열은 역순(Little-Endian)으로 들어올 수 있으므로
            // 대문자 16진수 문자열로 출력하여 확인해봅니다.
            ESP_LOGI(TAG, "Connected Peer MAC: %02X:%02X:%02X:%02X:%02X:%02X",
                     peer_mac[5], peer_mac[4], peer_mac[3], 
                     peer_mac[2], peer_mac[1], peer_mac[0]);
        } else {
            ESP_LOGW(TAG, "Failed to find connection info for handle: %d", conn_handle);
        }


        int rc = ble_gap_conn_rssi(conn_handle, &rssi);
        if (rc == 0) {
            ESP_LOGI(TAG,"BLE Write Received - Data Len: %d, RSSI: %d dBm\n", data_len, rssi);
        } else {
            ESP_LOGI(TAG,"BLE Write Received - Data Len: %d, (Failed to get RSSI, rc=%d)\n", data_len, rc);
        }     
        if (data_len > 0 && ble_rx_queue != NULL) {
            // 1. 구조체 변수를 스택에 임시 선언
            ble_data_msg_t msg;

            // 2. 실제 복사할 데이터 길이 계산 및 구조체 입력
            msg.conn_handle = conn_handle;
            msg.len = data_len; 
            memcpy(msg.mac,peer_mac,sizeof(msg.mac));
            // 3. ★ 매우 중요: 힙(Heap) 영역에 실제 데이터를 담을 공간 할당!
            msg.data = (uint8_t *)malloc(msg.len);
            if (msg.data == NULL) {
                ESP_LOGE("BLE_RX", "Failed to allocate memory for RX data!");
                return 0; // 메모리가 부족할 때 NimBLE에 에러 반환
            }

            // 4. mbuf 내부의 이진 데이터를 방금 할당한 플랫 버퍼(msg.data)로 복사
            uint16_t copied_len = 0;
            ble_hs_mbuf_to_flat(ctxt->om, msg.data, msg.len, &copied_len);

            // 5. 큐로 구조체 메시지 송신 (구조체 내부의 '포인터 주소값'만 복사되어 전달됩니다)
            if (xQueueSend(ble_rx_queue, &msg, 0) != pdPASS) {
                ESP_LOGW("BLE_RX", "Queue full! Dropping packet and freeing memory.");
                // 큐가 꽉 차서 전송에 실패했다면, 메모리가 공중에 붕 뜨지 않게 여기서 즉시 해제해 주어야 합니다!
                free(msg.data); 
            }
        }
        break;
    } // 🟢 블록 마감

    default:
        break;
    }
    return 0;
}
// 2. GATT 정의부 수정
static const struct ble_gatt_svc_def new_ble_svc_gatt_defs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &nus_svc_uuid.u, // 캐스팅 대신 구조체 주소 전달
        .characteristics = (struct ble_gatt_chr_def[]) {
            {
                .uuid = &nus_rx_uuid.u,
                .access_cb = ble_svc_gatt_handler,
                // 시리얼 통신 특성상 Write 응답 없는 편이 속도와 안정성에 좋습니다.
                .flags = BLE_GATT_CHR_F_WRITE_NO_RSP |BLE_GATT_CHR_F_WRITE, 
            },
            {
                .uuid = &nus_tx_uuid.u,
                .access_cb = ble_svc_gatt_handler,
                .val_handle = &ble_spp_svc_gatt_notify_val_handle, 
                .flags = BLE_GATT_CHR_F_NOTIFY ,
            },
            { 0 } 
        },
    },
    { 0 }, 
};

static void gatt_svr_register_cb(struct ble_gatt_register_ctxt *ctxt, void *arg)
{
    char buf[BLE_UUID_STR_LEN];
    switch (ctxt->op) {
    case BLE_GATT_REGISTER_OP_SVC:
        MODLOG_DFLT(DEBUG, "registered service %s with handle=%d\n", ble_uuid_to_str(ctxt->svc.svc_def->uuid, buf), ctxt->svc.handle);
        break;
    case BLE_GATT_REGISTER_OP_CHR:
        MODLOG_DFLT(DEBUG, "registering characteristic %s with def_handle=%d val_handle=%d\n", ble_uuid_to_str(ctxt->chr.chr_def->uuid, buf), ctxt->chr.def_handle, ctxt->chr.val_handle);
        break;
    default:
        break;
    }
}

int gatt_svr_init(void)
{
    ble_svc_gap_init();
    ble_svc_gatt_init();

    int rc = ble_gatts_count_cfg(new_ble_svc_gatt_defs);
    if (rc != 0) return rc;

    rc = ble_gatts_add_svcs(new_ble_svc_gatt_defs);
    if (rc != 0) return rc;

    return 0;
}

void ble_server_send_notify(uint16_t conn_handle, uint8_t *data, uint16_t len)
{
    struct os_mbuf *om;
    om = ble_hs_mbuf_from_flat(data, len);
    if (om != NULL) {
        esp_err_t err = ble_gatts_notify_custom(conn_handle, ble_spp_svc_gatt_notify_val_handle, om);

            if (err != ESP_OK) {
                // [4] 에러 분기 처리
                switch (err) {
                    case ESP_ERR_INVALID_STATE:
                        // 주로 상대방 기기(스마트폰 등)가 Notification을 On(구독)하지 않았을 때 발생
                        ESP_LOGW(TAG, "Notify failed: Client has not enabled notifications (CCCD not registered).");
                        break;

                    case ESP_ERR_NO_MEM:
                        // BLE 링버퍼나 패킷 큐가 가득 찼을 때 (너무 빠르게 연속으로 보낼 때 발생)
                        ESP_LOGE(TAG, "Notify failed: Out of memory / BLE TX Buffer Congested! Slow down the transfer rate.");
                        // 팁: 여기서 조금 대기(vTaskDelay)했다가 재시도(Retry)하는 로직을 추가할 수도 있습니다.
                        break;

                    case ESP_ERR_INVALID_ARG:
                        ESP_LOGE(TAG, "Notify failed: Invalid parameter (check handle or data length).");
                        break;

                    default:
                        // 정의되지 않은 기타 시스템 에러
                        ESP_LOGE(TAG, "Notify failed with system error code: 0x%X (%s)", err, esp_err_to_name(err));
                        break;
                }
                return;
            }

            // 성공 시 가볍게 디버깅 로그 (필요할 때만 켭니다)
            ESP_LOGD(TAG, "Notification sent successfully. Len: %d", len);
            //return ESP_OK;
            return;
    }
    ESP_LOGD(TAG, "om is NULL");
}
/**
 * @brief 스마트폰으로 보낼 데이터를 BLE 송신 큐에 집어넣는 함수
 * * @param data 보낼 데이터의 바이트 배열 포인터
 * @param len  보낼 데이터의 길이 (바이트 단위)
 * @return true 큐에 성공적으로 진입함, false 큐가 가득 찼거나 비활성화 상태
 */
bool ble_send_data_to_queue(uint16_t* conn_handle, uint16_t* attribute_handle,const uint8_t *data, uint16_t len)
{
    // 1. 안전 장치: 데이터가 없거나 길이가 0인 경우 차단
    if (data == NULL || len == 0) {
        return false;
    }

    // 2. 안전 장치: 큐가 생성되지 않은 상태라면 차단
    if (ble_tx_queue == NULL) {
        ESP_LOGI(TAG,"[BLE TX FUNC] 에러: ble_tx_queue가 초기화되지 않았습니다.");
        return false;
    }

    ble_data_msg_t msg;
    memset(&msg,0,sizeof(ble_data_msg_t));
    // 3. 방어 코드: 구조체 배열 크기(512바이트)를 넘지 않도록 길이 제한
    msg.len = len;
    if(conn_handle == NULL)
        msg.conn_handle = current_conn_handle;
    else
        msg.conn_handle = *conn_handle;
    if(attribute_handle != NULL)
        msg.attribute_handle = *attribute_handle;
    if(msg.conn_handle == BLE_HS_CONN_HANDLE_NONE)
        return false;
    // 3. ★ 매우 중요: 힙(Heap) 영역에 실제 데이터를 담을 공간 할당!
    msg.data = (uint8_t *)malloc(msg.len);
    if (msg.data == NULL) {
        ESP_LOGE("BLE_RX", "Failed to allocate memory for RX data!");
        return false; // 메모리가 부족할 때 NimBLE에 에러 반환
    }
    // 4. 데이터 실제 복사
    memcpy(msg.data, data, msg.len);

    // 5. 큐로 전송 (포트 대기 시간은 0으로 설정하여 현재 태스크가 멈추지 않게 함)
    if (xQueueSend(ble_tx_queue, &msg, 0) != pdTRUE) {
        ESP_LOGW("BLE_RX", "Queue full! Dropping packet and freeing memory.");
        // 큐가 꽉 차서 전송에 실패했다면, 메모리가 공중에 붕 뜨지 않게 여기서 즉시 해제해 주어야 합니다!
        free(msg.data); 
        return false;
    }
    return true;
}
static void ble_rx_processing_task(void *pvParameters)
{
    ble_data_msg_t msg;
    MODLOG_DFLT(INFO, "사용자 데이터 처리 태스크 시작\n");

    while (1) {
        if (xQueueReceive(ble_rx_queue, &msg, portMAX_DELAY) == pdTRUE) {
            BLE_Receive_data(msg.mac, msg.data, msg.len);
            free(msg.data);   
        }
    }
}
static void ble_tx_processing_task(void *pvParameters)
{
    ble_data_msg_t msg;

    MODLOG_DFLT(INFO, "BLE 송신 전송 전담 태스크 시작\n");
    int rc;
    while (1) {
        // 내가 폰으로 보낼 데이터가 큐에 들어올 때까지 대기
        if (xQueueReceive(ble_tx_queue, &msg, portMAX_DELAY) == pdTRUE) {
             if (msg.conn_handle != BLE_HS_CONN_HANDLE_NONE) {
                uint16_t offset = 0;
                while (offset < msg.len) { // MTU 길이만큼 데이터를 나눠서 보낸다.
                    // 이번 턴에 보낼 길이: 남은 길이와 MTU 최대치 중 작은 값
                    uint16_t send_len = (msg.len - offset > g_ble_max_payload) ? g_ble_max_payload : (msg.len - offset);
                    
                    // msg.data의 offset 위치부터 send_len 만큼 잘라서 쏘기
                    if(msg.attribute_handle != 0)
                    {
                        rc = ble_gattc_write_flat(msg.conn_handle, msg.attribute_handle,  &msg.data[offset], send_len, NULL, NULL);
                        if (rc == 0) {
                            ESP_LOGI(TAG, "Write in uart task success!");
                        } else {
                            ESP_LOGI(TAG, "Error in writing characteristic rc=%d", rc);
                        }
                    }
                    else
                    {
                        ble_server_send_notify(msg.conn_handle, &msg.data[offset], send_len);
                        ESP_LOGI(TAG,"[TX 태스크] 스마트폰으로 %d 바이트 Notify 전송 완료", msg.len);
                    }
                    ESP_LOGI(TAG,"[TX 태스크] %d 바이트 중 %d 바이트 쪼개서 전송 완료 (offset: %d)", msg.len, send_len, offset);
                    ESP_LOG_BUFFER_HEXDUMP(TAG, msg.data, msg.len, ESP_LOG_INFO);

                    offset += send_len;
                    
                    // 연속 전송 시 BLE 컨트롤러 큐 오버플로우 방지 (필수)
                    vTaskDelay(pdMS_TO_TICKS(15));
                }
  
            } else {
                ESP_LOGI(TAG,"[TX 태스크] 경고: 스마트폰이 연결되어 있지 않아 전송 취소");
            }
            free(msg.data);   
        }
    }
}
static void Registation_timer_callback(void* arg)
{
    if(qc_mode == false)
        ble_advertising_reset(false);
}
static void mac_send_timer_callback(void* arg)
{
    esp_timer_stop(Mac_sending_timer);
    uint8_t mac[6];
    char Str[150];
    esp_read_mac(mac,ESP_MAC_WIFI_STA);
    // sprintf((char*)Str, "Wifi MAC %02X%02X%02X%02X%02X%02X", 
    // mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    char buffer[20];
    sprintf(buffer,"v%d.%d.%d",WATER_MAJOR,WATER_MINOR,WATER_PATCH);
    // [by.jeon] ble 연결 직후 meta 데이터를 보내야 한다.
    snprintf(Str, sizeof(Str), 
             "{\"event_type\":\"meta\",\"data\":{\"serial\":\"%s-%02X%02X%02X%02X%02X%02X\",\"model\":\"%s\",\"hw_rev\":\"%s\",\"fw\":\"%s\"}}", 
             CONFIG_DEVICE_PREFIX,                               // 
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],     // MAC Address
             CONFIG_DEVICE_TYPE,                                 //
             CONFIG_HW_REV,                                      // r1.0
             buffer);                                 // v1.0.0
    ESP_LOGI(TAG,"send %s ", Str);
    ble_send_data_to_queue(NULL,NULL, (const uint8_t*)Str, strlen((const char*)Str));
}

#include <sys/time.h> // gettimeofday(), settimeofday() 함수 선언
#include <time.h>     // time_t, struct tm, gmtime() 등
bool time_sync_get(void);

void motion_msg_send(uint16_t conn_handle, uint16_t attribute_handle , uint8_t cmd,uint8_t sub_cmd)
{
    Motion_Packet_t Motion_Packet;
    memset(&Motion_Packet,0,sizeof(Motion_Packet));
    struct timeval tv;
    switch(cmd)
    {
        case MOTION_START_REQUEST:
            Motion_Packet.event_code = cmd;
            Motion_Packet.motion_start_req.req_type = sub_cmd;
        break;
        case HEALTH_DATA_REQUEST:
            Motion_Packet.event_code = cmd;
            Motion_Packet.health_data_req.req_type = sub_cmd;
        break;    
        case MOTION_DATA_ACK:
            Motion_Packet.event_code = cmd;
            Motion_Packet.motion_ack.ack_seq_no = sub_cmd;
        break;
        case OTA_MODE_REQUEST:
            Motion_Packet.event_code = cmd;
            Motion_Packet.ota_req.cmd_type = sub_cmd;
        break;   
        case TIME_RESPONSE:
            if(time_sync_get() == false)
                return;
            gettimeofday(&tv, NULL);
            Motion_Packet.event_code = cmd;
            Motion_Packet.time_res.epoch_sec = tv.tv_sec;
        break;   
     
        default : 
        return;            
    }



    ble_send_data_to_queue(&conn_handle,&attribute_handle, (uint8_t*)&Motion_Packet,sizeof(Motion_Packet));
    // 설정값이 0보다 클 때만 타이머 실행 (안전성 강화)
}
#include "esp_bt.h" // 필요한 헤더 포함
void ble_task_init(bool qc)
{
    esp_err_t ret;
    ret = nimble_port_init();
    if (ret != ESP_OK) {
        MODLOG_DFLT(ERROR, "Failed to init nimble %d \n", ret);
        return;
    }


    ble_hs_cfg.reset_cb = ble_spp_server_on_reset;
    ble_hs_cfg.sync_cb = ble_spp_server_on_sync;
    ble_hs_cfg.gatts_register_cb = gatt_svr_register_cb;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;

    esp_err_t err = esp_ble_tx_power_set(ESP_BLE_PWR_TYPE_DEFAULT, ESP_PWR_LVL_P9);
    
    if (err == ESP_OK) {
        ESP_LOGI(TAG,"BLE TX Power set successfully!");
    } else {
        ESP_LOGI(TAG,"Failed to set BLE TX Power: %d", err);
    }
    int rc;
    rc = peer_init(MYNEWT_VAL(BLE_MAX_CONNECTIONS), 64, 64, 64);
    assert(rc == 0);
    #ifndef CONFIG_EXAMPLE_IO_TYPE
    #define CONFIG_EXAMPLE_IO_TYPE 3 
    #endif
    ble_hs_cfg.sm_io_cap = CONFIG_EXAMPLE_IO_TYPE;

    ESP_LOGI("motion", "Motion_Packet_t = %d", sizeof(Motion_Packet_t));

    assert(gatt_svr_init() == 0);

    char device_name[30] = {0};
    qc_mode = qc;
    if(qc_mode == true)
    {
        snprintf(device_name, sizeof(device_name), "%s-QC", DEVICE_NAME);
    }
    else
    {
        if (read_nvs_registration_flag() == false) {
            snprintf(device_name, sizeof(device_name), "%s-R-water", DEVICE_NAME);
        } 
    }


    assert(ble_svc_gap_device_name_set(device_name) == 0);
    
    ble_store_config_init();

    const esp_timer_create_args_t mac_sending_timer_args = {
        .callback = &mac_send_timer_callback,
        .name = "mac_sending_timer"
    };
    ESP_ERROR_CHECK(esp_timer_create(&mac_sending_timer_args, &Mac_sending_timer));


    
    const esp_timer_create_args_t Registation_timer_args = {
        .callback = &Registation_timer_callback,
        .name = "Registation_timer"
    };
    ESP_ERROR_CHECK(esp_timer_create(&Registation_timer_args, &Registation_timer));

    ble_rx_queue = xQueueCreate(10, sizeof(ble_data_msg_t));
    ble_tx_queue = xQueueCreate(10, sizeof(ble_data_msg_t));



    ble_npl_event_init(
        &adv_update_event,
        adv_update_event_fn,
        &advertising_flag
    );
    if (xTaskCreate(
            ble_rx_processing_task,                  // 태스크 함수
            "ble_rx_task",                // 태스크 이름
            BLE_TRX_TASK_STACK_SIZE,       // 스택 크기
            NULL,        // 파라미터
            tskIDLE_PRIORITY + 3,      // 우선순위
            NULL
        ) != pdPASS) {                 // pdTRUE 대신 pdPASS를 쓰는 것이 FreeRTOS 관례입니다.
                ESP_LOGE(TAG, "Error creating ble_rx_task on Core 1");
    }

    if (xTaskCreate(
            ble_tx_processing_task,                  // 태스크 함수
            "ble_tx_task",                // 태스크 이름
            BLE_TRX_TASK_STACK_SIZE,       // 스택 크기
            NULL,        // 파라미터
            tskIDLE_PRIORITY + 3,      // 우선순위
            NULL
        ) != pdPASS) {                 // pdTRUE 대신 pdPASS를 쓰는 것이 FreeRTOS 관례입니다.
              ESP_LOGE(TAG, "Error creating ble_tx_task on Core 1");
    }

    nimble_port_freertos_init(ble_spp_server_host_task);
}