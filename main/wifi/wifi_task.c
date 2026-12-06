#include "string.h"
#include "wifi_task.h"
#include "esp_netif.h"

#include "protocol_examples_common.h"
#include "esp_event.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_log.h"

#include "protocol_examples_common.h"
#include "example_common_private.h"
#include "app_led.h"
#include "ble_task.h"
#include "app_config_flash.h"
#include "opmode_task.h"
static const char* TAG = __FILE__;

#define USER_CONFIG_EXAMPLE_WIFI_SSID "iptime_lab0"
#define USER_CONFIG_EXAMPLE_WIFI_PASSWORD "gunpo!0929"
//#define USER_CONFIG_EXAMPLE_HOST_IP_ADDR CONFIG_EXAMPLE_IPV4_ADDR
#define USER_CONFIG_EXAMPLE_HOST_PORT CONFIG_EXAMPLE_PORT

#include <esp_https_ota.h>

#include <esp_ota_ops.h>
#include "esp_netif_sntp.h"
#include "esp_sntp.h"  // v5.x 호환용
static esp_timer_handle_t s_ntp_retry_timer = NULL;
//메인 초기화 부분에 선언해두었던 이벤트 그룹과 비트들을 가져옵니다 (extern 또는 동일 파일 내 선언)
EventGroupHandle_t s_wifi_event_group;
#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAIL_BIT      BIT1
static int s_retry_num = 0;
#define MAXIMUM_RETRY  5
static bool s_allow_reconnect = true; // 💡 자동 재연결 허용 플래그
// 백그라운드 이벤트 핸들러
#include "esp_timer.h"

#define WIFI_RECONNECT_DELAY_US   (3LL * 60LL * 1000000LL)

static esp_timer_handle_t s_wifi_retry_timer;
void start_ntp_retry_timer(void);
/**
 * @brief 기존 Wi-Fi 연결을 안전하게 끊습니다.
 * (esp_wifi_stop()까지는 할 필요 없이 disconnect 만으로 충분합니다)
 */
void Wifi_Disconnect(void)
{
    wifi_ap_record_t ap_info;

    ESP_LOGI(TAG, "기존 Wi-Fi 연결 및 재시도 타이머를 중단합니다...");
    s_allow_reconnect = false;
    
    // 1. 백그라운드 30분 재시도 타이머가 돌고 있다면 중지
    if (s_wifi_retry_timer != NULL && esp_timer_is_active(s_wifi_retry_timer)) {
        esp_timer_stop(s_wifi_retry_timer);
    }
    esp_err_t status = esp_wifi_sta_get_ap_info(&ap_info);
    if (status == ESP_OK) {
        ESP_LOGI(TAG, "현재 연결된 AP가 존재합니다. 연결을 해제합니다...");
        esp_wifi_disconnect();
        // 끊어질 시간을 잠깐 부여
        vTaskDelay(pdMS_TO_TICKS(500)); 
    } else {
        ESP_LOGI(TAG, "현재 연결된 AP가 없습니다. 해제 생략.");
    }
   
}

/**
 * @brief 새로운 SSID와 비밀번호로 Wi-Fi를 연결하고 결과를 기다립니다.
 */
void Wifi_Connect(const char* target_ssid, const char* target_password)
{
    // 1. 만약 어딘가 연결되어 있다면 먼저 끊어줍니다.
    Wifi_Disconnect();

    // 2. 새로운 설정을 담을 빈 구조체 생성
    wifi_config_t wifi_config = {0};

    // 3. 메모리 오버플로우를 막기 위해 안전한 strncpy 사용 (SSID 최대 32자, PASS 최대 64자)
    strncpy((char *)wifi_config.sta.ssid, target_ssid, sizeof(wifi_config.sta.ssid) - 1);
    strncpy((char *)wifi_config.sta.password, target_password, sizeof(wifi_config.sta.password) - 1);

    ESP_LOGI(TAG, "새로운 AP로 연결 시도: SSID = %s", wifi_config.sta.ssid);

    // 4. 새로운 Wi-Fi 환경설정을 드라이버에 덮어씌웁니다.
    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &wifi_config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi 설정 적용 실패!");
        ble_send_data_to_queue(NULL,NULL, (uint8_t*)"CONNECT_AP FAIL", strlen("CONNECT_AP FAIL"));
        return;
    }

    // 5. 이전에 남아있던 성공/실패 찌꺼기 비트를 깨끗하게 지웁니다.
    xEventGroupClearBits(s_wifi_event_group, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT);
    s_retry_num = 0;
    s_allow_reconnect = true;
    // 6. 연결 시작! (이벤트 핸들러가 백그라운드에서 동작하기 시작함)
    esp_wifi_connect();

    // 7. 결과가 나올 때까지 대기 (무한 대기 방지를 위해 최대 15초만 기다림)
    ESP_LOGI(TAG, "연결 결과를 기다리는 중...");
    EventBits_t bits = xEventGroupWaitBits(
        s_wifi_event_group,
        WIFI_CONNECTED_BIT | WIFI_FAIL_BIT,
        pdFALSE,
        pdFALSE,
        pdMS_TO_TICKS(15000) // 💡 15초(15000ms) 타임아웃 방어 로직
    );

    // 8. 대기 결과에 따른 처리
    if (bits & WIFI_CONNECTED_BIT) {
        ESP_LOGI(TAG, "새 AP 연결 최종 성공!");
    } else if (bits & WIFI_FAIL_BIT) {
        ESP_LOGE(TAG, "새 AP 연결 실패 (비밀번호 오류 또는 AP 없음)!");
    } else {
        ESP_LOGE(TAG, "새 AP 연결 타임아웃! (15초 초과)");
       // esp_wifi_disconnect(); // 타임아웃 났으니 연결 시도 중단
    }

}
/*
void wifi_init_sta_static_ip(char* WIFI_SSID, char* WIFI_PASS)
{
    // 1. 기본 네트워크 인터페이스 초기화
 //   esp_netif_init();
    esp_event_loop_create_default();
    esp_netif_t *netif = esp_netif_create_default_wifi_sta();

    // 2. DHCP 클라이언트 중지
    esp_netif_dhcpc_stop(netif);

    // 3. 고정 IP 설정
    esp_netif_ip_info_t ip_info;
    ip_info.ip.addr = ipaddr_addr("192.168.0.61");
    ip_info.gw.addr = ipaddr_addr("192.168.0.1");
    ip_info.netmask.addr = ipaddr_addr("255.255.255.0");

    esp_netif_set_ip_info(netif, &ip_info);

    // 4. Wi-Fi 초기화 및 시작
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_wifi_init(&cfg);
    esp_wifi_set_mode(WIFI_MODE_STA);

    wifi_config_t wifi_config ;
    memcpy(wifi_config.sta.ssid,WIFI_SSID,sizeof(wifi_config.sta.ssid));
    memcpy(wifi_config.sta.password,WIFI_PASS,sizeof(wifi_config.sta.password));
//
    esp_wifi_set_config(ESP_IF_WIFI_STA, &wifi_config);
    esp_wifi_start();
    esp_wifi_connect();

    ESP_LOGI(TAG, "Wi-Fi STA static IP setup done");
}*/

wifi_ap_record_t* ap_list = NULL;
uint16_t total_found_count = 0; // 중복 제거 후 최종적으로 모은 AP 개수
void wifi_list_clear(void)
{
    if (ap_list != NULL) {
        free(ap_list);
        ap_list = NULL;
    }
}
uint16_t remove_duplicate_best_rssi(wifi_ap_record_t *list, uint16_t count)
{

    uint16_t new_count = 0;

    for (int i = 0; i < count; i++)
    {
        int found = -1;

        for (int j = 0; j < new_count; j++)
        {
// SSID 최대 길이는 32바이트이므로 안전하게 strncmp 사용
            if (strncmp((char*)list[i].ssid, (char*)list[j].ssid, sizeof(list[i].ssid)) == 0)
            {
                found = j;
                break;
            }
        }

        if (found >= 0)
        {
            // 더 강한 신호로 교체
            if (list[i].rssi > list[found].rssi)
            {
                memcpy(&list[found], &list[i], sizeof(wifi_ap_record_t));
            }
        }
        else
        {
            if (i != new_count)
            {
                memcpy(&list[new_count], &list[i], sizeof(wifi_ap_record_t));
            }
            new_count++;
        }
    }

    return new_count;
}

uint16_t wifi_scan_start(void)
{
    wifi_list_clear();
    total_found_count = 0;
    // 스캔 설정
    wifi_scan_config_t scan_config = {
        .ssid = NULL,
        .bssid = NULL,
        .channel = 0,
        .show_hidden = false,
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
        .scan_time.active.min = 0,
        .scan_time.active.max = 0
    };
// 1. 최대 30개 크기 버퍼 임시 할당
    wifi_ap_record_t *temp_ap_list = malloc(sizeof(wifi_ap_record_t) * WIFI_MAX_VALUE);
    if (temp_ap_list == NULL) {
        ESP_LOGE(TAG, "임시 스캔 버퍼 동적 할당 실패");
        return 0;
    }

    // 전역/기존 버퍼 초기화
    memset(temp_ap_list, 0, sizeof(wifi_ap_record_t) * WIFI_MAX_VALUE);

    for (int scan_iter = 1; scan_iter <= 3; scan_iter++) {
        ESP_LOGI(TAG, "[스캔 %d회차] Wi-Fi 스캔 시작...", scan_iter);
        
        // 스캔 수행 (완료될 때까지 블로킹)
        esp_err_t ret = esp_wifi_scan_start(&scan_config, true);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "esp_wifi_scan_start 실패: %d", ret);
            continue; // 실패 시 다음 회차 시도
        }

        // 이번 회차에 발견된 AP 총 개수 확인
        uint16_t current_scan_num = 0;
        esp_wifi_scan_get_ap_num(&current_scan_num);
        
        if (current_scan_num > 0) {
            // 이번 회차 데이터를 임시로 받아올 버퍼 선언
            wifi_ap_record_t *temp_records = malloc(sizeof(wifi_ap_record_t) * current_scan_num);
            if (temp_records == NULL) {
                ESP_LOGE(TAG, "메모리 할당 실패");
                break;
            }

            // 임시 버퍼에 이번 스캔 결과 채우기
            uint16_t fetch_num = current_scan_num;
            esp_wifi_scan_get_ap_records(&fetch_num, temp_records);

            for (int i = 0; i < fetch_num; i++) {
                if (total_found_count < WIFI_MAX_VALUE) {
                    temp_ap_list[total_found_count] = temp_records[i];
                    total_found_count++;
                } else {
                    break;
                }
            }

            // 임시 버퍼 해제
            free(temp_records);

            // ⭐️ 이어 붙인 전체 리스트에서 중복 제거 및 정렬 수행
            total_found_count = remove_duplicate_best_rssi(temp_ap_list, total_found_count);
        }

        ESP_LOGI(TAG, "[스캔 %d회차 결과] 현재까지 중복 제거 후 수집된 AP: %d개 / 목표: %d개", 
                 scan_iter, total_found_count, WIFI_MAX_VALUE);
                
        if (total_found_count >= WIFI_MAX_VALUE) {
            ESP_LOGI(TAG, "목표한 개수(%d개)를 모두 채워 스캔을 조기 종료합니다.", WIFI_MAX_VALUE);
            break; 
        }

        // 연속 스캔 시 칩과 환경에 무리가 안 가도록 잠시 쉬어줍니다 (예: 200ms)
        if (scan_iter < 3) {
            vTaskDelay(pdMS_TO_TICKS(200));
        }
    }
// 2. 검색된 AP가 0개인 경우
    if (total_found_count == 0) {
        free(temp_ap_list);
        ap_list = NULL;
        ESP_LOGW(TAG, "스캔 완료: 발견된 AP가 없습니다.");
        return 0;
    }

    // 3. 실제 찾은 개수만큼 메모리 축소 재할당
    wifi_ap_record_t *realloc_ptr = realloc(temp_ap_list, sizeof(wifi_ap_record_t) * total_found_count);

    if (realloc_ptr != NULL) {
        // realloc 성공 시 새 포인터 할당
        ap_list = realloc_ptr;
    } else {
        // realloc 실패 시 원래 축소 전 버퍼(temp_ap_list)를 그대로 유지
        ap_list = temp_ap_list;
    }
    
    ESP_LOGI(TAG, "최종 스캔 종료: 총 %d 개의 AP 확정", total_found_count);
    return total_found_count;
}

static esp_timer_handle_t schedule_check_timer = NULL;
bool time_sync_flag = false;
void rtc_init_nvs_save_set(uint32_t date);




bool time_sync_get(void)
{
    return time_sync_flag;
}
/**
 * @brief 현재 ESP32 RTC 시간을 읽어 등록된 모든 sleep_schedule 중 활성화된 스케줄이 있는지 확인
 */
/**
 * @brief 단일 슬롯이 현재 RTC 시간 기준 활성 상태인지 확인
 * @note  days_of_week 비트맵 기준: bit 0 = 일요일(0), bit 1 = 월요일(1), ..., bit 6 = 토요일(6)
 */
bool is_sleep_schedule_slot_active(const sleep_schedule_slot_t *slot, const struct tm *now)
{
    if (slot == NULL || now == NULL || !slot->enabled) {
        return false;
    }

    int now_mins   = now->tm_hour * 60 + now->tm_min;
    int start_mins = slot->start_hour * 60 + slot->start_minute;
    int end_mins   = slot->end_hour * 60 + slot->end_minute;

    // 1. 시작 == 종료인 경우 비활성 처리
    if (start_mins == end_mins) {
        return false;
    }

    // 2. 당일 내 구간 (예: 09:00 ~ 18:00)
    if (start_mins < end_mins) {
        if ((slot->days_of_week & (1 << now->tm_wday)) == 0) {
            return false;
        }
        return (now_mins >= start_mins && now_mins < end_mins);
    }
    // 3. 자정을 넘기는 야간 구간 (예: 22:00 ~ 07:00)
    else {
        // [구간 A] 자정 이전 (22:00 ~ 23:59) -> "오늘" 요일 비트 확인
        if (now_mins >= start_mins) {
            return ((slot->days_of_week & (1 << now->tm_wday)) != 0);
        }
        // [구간 B] 자정 이후 (00:00 ~ 06:59) -> "어제" 요일 비트 확인
        else if (now_mins < end_mins) {
            int yesterday_wday = (now->tm_wday + 6) % 7;
            return ((slot->days_of_week & (1 << yesterday_wday)) != 0);
        }
    }

    return false;
}

/**
 * @brief 현재 ESP32 RTC 시간을 읽어 전체 슬롯(MAX_SLEEP_SCHEDULES) 중 enabled=true이면서 활성 시간인 스케줄이 있는지 확인
 */
bool is_any_sleep_schedule_active(const sleep_schedule_slot_t *slots)
{
    if (slots == NULL) {
        return false;
    }

    time_t now_ts = 0;
    struct tm timeinfo = {0};
    time(&now_ts);
    localtime_r(&now_ts, &timeinfo);

    // SNTP 시간 동기화가 아직 안 된 상태(연도가 2020년 미만) 방어
    if (timeinfo.tm_year < (2020 - 1900)) {
        return false;
    }

    for (uint8_t i = 0; i < MAX_SLEEP_SCHEDULES; i++) {
        // enabled가 false면 즉시 스킵
        if (!slots[i].enabled) {
            continue;
        }

        if (is_sleep_schedule_slot_active(&slots[i], &timeinfo)) {
            return true;
        }
    }

    return false;
}

// 주기적으로 스케줄을 검사할 타이머 콜백 (1초 주기)
static void schedule_timer_callback(void *arg)
{
    static int prev_sleep_state = -1; // -1: 초기 미설정 상태
    app_config_t* app_config = get_app_config();
    // count 없이 배열 포인터만 전달
    bool is_sleep = is_any_sleep_schedule_active(&app_config->sleep_schedule[0]);

    // 모든 모드 기준으로 LED OFF 여부 판단 (0: 켬, 1: 예약 시간만 끔, 2: 항상 끔)
    // 모드 1에서만 prev를 갱신하면 0/2를 거쳐 1로 돌아올 때 LED가 이전 상태로 남음
    bool led_off = (app_config->sleep_mode == 2) || (app_config->sleep_mode == 1 && is_sleep);

    if ((int)led_off != prev_sleep_state) {
        prev_sleep_state = (int)led_off;
        ESP_LOGI(TAG, "수면 상태 전환 (mode %d) -> %s", app_config->sleep_mode, led_off ? "LED OFF" : "LED ON");
    }
    // 매초 재적용: delta/get에서 직접 바꾼 LED가 타이머 판단과 어긋나도 1초 안에 복구 (변수 2개 대입이라 부담 없음)
    Night_Mode(led_off);
}
// [단계 2] NTP 서버로부터 시간이 실제로 동기화되었을 때 호출되는 콜백 함수
void time_sync_notification_cb(struct timeval *tv) {
    ESP_LOGI(TAG, "NTP 시간 동기화 완료!");
    if (s_ntp_retry_timer != NULL) {
        esp_timer_stop(s_ntp_retry_timer);
        esp_timer_delete(s_ntp_retry_timer);
        s_ntp_retry_timer = NULL;
    }
    // 한국 표준시(KST) 세팅 (UTC + 9시간)
    setenv("TZ", "KST-9", 1);
    tzset();

    // 현재 시간 예쁘게 출력해보기
    time_t now;
    struct tm timeinfo;
    time(&now);
    localtime_r(&now, &timeinfo);
    
    char strftime_buf[64];
    strftime(strftime_buf, sizeof(strftime_buf), "%Y-%m-%d %H:%M:%S", &timeinfo);
    ESP_LOGI(TAG, "현재 한국 시간: %s", strftime_buf);

// 연, 월, 일을 10진수 숫자로 변환
    uint32_t year  = timeinfo.tm_year + 1900; // 예: 2026
    uint32_t month = timeinfo.tm_mon + 1;     // 예: 11
    uint32_t day   = timeinfo.tm_mday;        // 예: 17

    // 각 자릿수를 16진수(BCD) 형태로 변환하여 0x20261117 만들기
    uint32_t bcd_date = (((year / 1000) % 10) << 28) |
                        (((year / 100)  % 10) << 24) |
                        (((year / 10)   % 10) << 20) |
                        ((year          % 10) << 16) |
                        (((month / 10)  % 10) << 12) |
                        ((month         % 10) << 8)  |
                        (((day / 10)    % 10) << 4)  |
                        (day            % 10);

    ESP_LOGI(TAG, "저장된 BCD 날짜: 0x%08lX", bcd_date); // 출력: 0x20261117
    rtc_init_nvs_save_set(bcd_date);
    time_sync_flag = true;

    // 1. 아직 타이머가 생성되지 않았다면 최초 1회 생성
    if (schedule_check_timer == NULL) {
        const esp_timer_create_args_t timer_args = {
            .callback = &schedule_timer_callback,
            .name = "sched_chk_tmr"
        };
        ESP_ERROR_CHECK(esp_timer_create(&timer_args, &schedule_check_timer));
    }

    // 2. SNTP는 주기적 재동기화 시에도 콜백이 다시 불리므로, 이미 돌고 있으면 중복 시작 방지!
    if (!esp_timer_is_active(schedule_check_timer)) {
        // 10초(10,000,000 us) 또는 1분(60,000,000 us) 주기로 시작
        ESP_ERROR_CHECK(esp_timer_start_periodic(schedule_check_timer, 1 * 1000 * 1000));
        ESP_LOGI(TAG, "스케줄 감시 타이머 시작됨");
    }

    // 3. 타이머 주기를 기다리지 않고 동기화 직후 즉시 1회 스케줄 체크 실행
    //schedule_timer_callback(NULL);
}

// [단계 1] 와이파이 연결 성공 시 호출할 SNTP 초기화 함수
void sntp_init_and_sync(void) {
    if (esp_sntp_enabled()) {
        ESP_LOGI(TAG, "SNTP가 이미 실행 중입니다. 중복 초기화를 스킵합니다.");
        return;
    }
    ESP_LOGI(TAG, "SNTP 초기화 및 시간 요청 시작...");
    
    esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
    
    // 전 세계 공용 또는 한국 공용 NTP 서버 설정
    esp_sntp_setservername(0, "pool.ntp.org");
    esp_sntp_setservername(1, "time.windows.com"); // 백업용
    
    // 콜백 등록 (시간이 정상 수신되면 알림을 받음)
    esp_sntp_set_time_sync_notification_cb(time_sync_notification_cb);
    
    esp_sntp_init();
    start_ntp_retry_timer();
}



static void wifi_retry_timer_callback(void *arg)
{
    ESP_LOGI(TAG, "3분 경과, WiFi 재연결 시작");

    s_retry_num = 0;

    if (s_allow_reconnect) {
        esp_wifi_connect();
    }
}

static void wifi_event_handler(void* arg, esp_event_base_t event_base,
                                int32_t event_id, void* event_data)
{
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        // 💡 중요: 여기서 esp_wifi_connect()를 절대 호출하지 않습니다!
        // 드라이버가 준비 완료(Start) 되었다는 로그만 남깁니다.

        ESP_LOGI(TAG, "Wi-Fi 드라이버가 준비되었습니다 (STA_START).");
    } 
    else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {

                xEventGroupClearBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
            if (s_allow_reconnect) {
                if (s_retry_num < MAXIMUM_RETRY) {
                    esp_wifi_connect();
                    s_retry_num++;
                    ESP_LOGI(TAG, "연결 실패, 재시도 중... (%d/%d)", s_retry_num, MAXIMUM_RETRY);
                } else {
                    xEventGroupSetBits(s_wifi_event_group, WIFI_FAIL_BIT);
                    ESP_LOGE(TAG, "최종 연결 실패 (재시도 횟수 초과)");
                                // 이미 타이머가 실행 중이 아니라면 시작
                    if (!esp_timer_is_active(s_wifi_retry_timer)) {
                        ESP_ERROR_CHECK(
                            esp_timer_start_once(
                                s_wifi_retry_timer,
                                WIFI_RECONNECT_DELAY_US
                            )
                        );
                    }
                }
            }
    } 
    else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t* event = (ip_event_got_ip_t*) event_data;
        ESP_LOGI(TAG, "IP 할당 완료: " IPSTR, IP2STR(&event->ip_info.ip));
        s_retry_num = 0;

        wifi_connect_success();
        xEventGroupSetBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
        sntp_init_and_sync();
    }
}



// 타이머 콜백 함수 (매 60초마다 실행)
static void ntp_retry_timer_callback(void *arg) {
    sntp_sync_status_t status = esp_sntp_get_sync_status();

    if (status == SNTP_SYNC_STATUS_COMPLETED) {
        ESP_LOGI(TAG, "NTP 시간 동기화 성공! 재시도 타이머를 중단합니다.");
        
        // 동기화 완료 시 타이머 중지 및 핸들 정리
        esp_timer_stop(s_ntp_retry_timer);
        esp_timer_delete(s_ntp_retry_timer);
        s_ntp_retry_timer = NULL;
    } else {
        ESP_LOGW(TAG, "NTP 동기화 미완료 상태. SNTP 재요청을 전송합니다...");
        // 강제로 SNTP 재시작하여 즉각 패킷 재요청
        esp_sntp_restart();
    }
}

// 타이머 시작 함수
void start_ntp_retry_timer(void) {
    if (s_ntp_retry_timer != NULL) {
        ESP_LOGW(TAG, "이미 재시도 타이머가 실행 중입니다.");
        return;
    }

    const esp_timer_create_args_t timer_args = {
        .callback = &ntp_retry_timer_callback,
        .name = "ntp_retry_timer"
    };

    ESP_ERROR_CHECK(esp_timer_create(&timer_args, &s_ntp_retry_timer));

    // 60초(60 * 1,000,000 마이크로초) 주기로 반복 실행
    ESP_ERROR_CHECK(esp_timer_start_periodic(s_ntp_retry_timer, 60ULL * 1000000ULL));
    ESP_LOGI(TAG, "NTP 재시도 타이머가 시작되었습니다. (주기: 60초)");
}

void wifi_init(void)
{
    s_wifi_event_group = xEventGroupCreate();

    // 1. TCP/IP 스택 및 기본 이벤트 루프 초기화
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    // 2. Wi-Fi 하드웨어 드라이버 초기화
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    // 3. 이벤트 핸들러 등록 (Wi-Fi 상태 변화 감지)
    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL, NULL));

    // 4. Wi-Fi 모드를 STA(단말기)로 설정하고 드라이버 켜기
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_MIN_MODEM));
    ESP_LOGI("WIFI", "Wi-Fi 초기화 완료! (대기 또는 자동 연결 진행 중)");

    app_wifi_config_t* wifi_config = get_wifi_config();
    const esp_timer_create_args_t timer_args = {
    .callback = &wifi_retry_timer_callback,
    .arg = NULL,
    .dispatch_method = ESP_TIMER_TASK,
    .name = "wifi_retry"
    };

    ESP_ERROR_CHECK(
        esp_timer_create(&timer_args, &s_wifi_retry_timer)
    );
    if ((wifi_config->conn_ssid[0] != '\0') &&  (wifi_config->conn_password[0] != '\0'))
        Wifi_Connect((char*)wifi_config->conn_ssid,(const char*)wifi_config->conn_password);


}