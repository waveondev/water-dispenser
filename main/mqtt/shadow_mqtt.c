#include "shadow_mqtt.h"
#include "aws_iot_task.h"
#include "esp_wifi.h"
#include "esp_mac.h"

#include "cJSON.h"
#include "esp_log.h"
#include "app_config_flash.h"
#include "opmode_task.h"
#include "app_led.h"
#include "app_moter.h"
#include "ble_task.h"
#define TAG __FILE__
// 중복 실행 방지를 위한 직전 처리 UUID 캐시


typedef struct {
    char request_id[40]; // UUID (36자 + NULL 여유분)
    char pallo_id[32];   // "PALLO_CC72C7B1BEAC" 등 여유 크기
    uint32_t until;      // Unix timestamp (1796289184)
} pallo_release_t;
typedef struct {
    // 공통 메타 필드
    uint32_t version;
    uint32_t timestamp;

    // 기기 상태 및 모드 설정
    bool filter_alert_enabled;
    int sleep_mode;
    int current_mode;
    int access_rssi_threshold;
    // 명령 요청 식별용 UUID (36자 + '\0')
    char tare_request[40];
    char water_filter_reset_request[40];
    char debris_filter_reset_request[40];
    char reboot_request[40];
    sleep_schedule_slot_t sleep_schedule[MAX_SLEEP_SCHEDULES];
    uint8_t               sleep_schedule_count;
    pallo_release_t pallo_release;
} shadow_packet_info_t;
void print_shadow_packet_info(const shadow_packet_info_t *info);
static shadow_packet_info_t shadow_packet_info;

typedef struct {
    shadow_packet_info_t shadow_packet_info;

    struct {
        uint8_t has_filter_alert_enabled        : 1;
        uint8_t has_sleep_mode                  : 1;
        uint8_t has_current_mode                : 1;
        uint8_t has_tare_request                : 1;
        uint8_t has_water_filter_reset          : 1;
        uint8_t has_debris_filter_reset         : 1;
        uint8_t has_reboot_request              : 1;
        uint8_t has_sleep_schedule              : 1;
        uint8_t has_access_rssi_threshold       : 1;    
        uint8_t has_pallo_release               : 1;
    } valid;
} shadow_state_info_t;
bool Get_Accepted_Init = false;
#if 0
/* ========================================================== */
/* [ACK 전송 헬퍼] $aws/things/<thing>/shadow/update 로 발행    */
/* ========================================================== */
static void shadow_send_reported(const char *json_reported_body)
{
    uint8_t mac[6] = {0};
    if (esp_read_mac(mac, ESP_MAC_WIFI_STA) != ESP_OK) {
        ESP_LOGE(TAG, "MAC 주소 읽기 실패");
        return;
    }

    char topic[128];
    snprintf(topic, sizeof(topic), "$aws/things/%s_%02X%02X%02X%02X%02X%02X/shadow/update",
             CONFIG_DEVICE_PREFIX,
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    char payload[512];
    snprintf(payload, sizeof(payload), "{\"state\":{\"reported\":{%s}}}", json_reported_body);

    ESP_LOGI(TAG, "▶ [Shadow Reported 전송] %s", payload);
    mqtt_publish_to_server(topic, payload, strlen(payload), 1);
}
#endif

void Set_tare_request(void)
{
    shadow_mqtt_send(TARE_REQUEST,NULL,false);
}
bool Get_Accepted_Init_state(void)
{
    return Get_Accepted_Init;
}
void print_shadow_packet_info(const shadow_packet_info_t *info)
{
    if (info == NULL) {
        ESP_LOGE(TAG, "[Shadow Info] 포인터가 NULL입니다.");
        return;
    }

    ESP_LOGI(TAG, "┌─────────────── [Shadow Packet Info] ───────────────┐");
    ESP_LOGI(TAG, "│ Version              : %-35u│", info->version);
    ESP_LOGI(TAG, "│ Timestamp            : %-35u│", info->timestamp);
    ESP_LOGI(TAG, "├────────────────────────────────────────────────────┤");
    ESP_LOGI(TAG, "│ Filter Alert Enabled : %-35s│", info->filter_alert_enabled ? "true" : "false");
    ESP_LOGI(TAG, "│ rssi                 : %-35d│", info->access_rssi_threshold);
    ESP_LOGI(TAG, "│ Sleep Mode           : %-35d│", info->sleep_mode);
    ESP_LOGI(TAG, "│ Current Mode         : %-35d│", info->current_mode);
    ESP_LOGI(TAG, "├────────────────────────────────────────────────────┤");
    ESP_LOGI(TAG, "│ Tare Request UUID    : %-35s│", info->tare_request[0] ? info->tare_request : "(none)");
    ESP_LOGI(TAG, "│ Water Filter UUID    : %-35s│", info->water_filter_reset_request[0] ? info->water_filter_reset_request : "(none)");
    ESP_LOGI(TAG, "│ Debris Filter UUID   : %-35s│", info->debris_filter_reset_request[0] ? info->debris_filter_reset_request : "(none)");
    ESP_LOGI(TAG, "│ Reboot Request UUID  : %-35s│", info->reboot_request[0] ? info->reboot_request : "(none)");
    ESP_LOGI(TAG, "├────────────────────────────────────────────────────┤");
    ESP_LOGI(TAG, "│ Pallo Release Req ID : %-35s│", info->pallo_release.request_id[0] ? info->pallo_release.request_id : "(none)");
    ESP_LOGI(TAG, "│ Pallo Release ID     : %-35s│", info->pallo_release.pallo_id[0] ? info->pallo_release.pallo_id : "(none)");
    ESP_LOGI(TAG, "│ Pallo Release Until  : %-35u│", info->pallo_release.until);
    ESP_LOGI(TAG, "└────────────────────────────────────────────────────┘");
}

void shadow_mqtt_send(shadow_set_e state, void* data, bool server)
{
    //   mqtt_queue_send(AWS_MESSEGE_JOBS_UPDATE,&JOBS_Update_Packet,sizeof(JOBS_Update_Packet_t)); 
    #define PAYLOAD_BUFFER_SIZE  2048

    char *payload = calloc(1, PAYLOAD_BUFFER_SIZE);
    if (payload == NULL) {
        return;
    }
    app_config_t* app_config = get_app_config();
    uint8_t* data_u8;

    switch (state)
    {
        /* ------------------------------------------------------------------ */
        /* B1. 작동 방식 변경 (current_mode echo: 0 또는 3)                     */
        /* ------------------------------------------------------------------ */
        case CURRUNT_MODE:
            if(data != NULL)
            {
                data_u8 = (uint8_t*)data;
                if(server == true)
                {
                        snprintf(payload, PAYLOAD_BUFFER_SIZE,
                                "{\"state\":{\"desired\":{\"current_mode\":%d},\"reported\":{\"current_mode\":%d}},\"clientToken\":\"report-002\"}",
                                *data_u8, *data_u8);
                }
                else 
                {
                        snprintf(payload, PAYLOAD_BUFFER_SIZE, 
                        "{\"state\":{\"reported\":{\"current_mode\":%d}}}", 
                        *data_u8);
                }

                mqtt_queue_send(AWS_MESSEGE_SHADOW_UPDATE, payload, strlen(payload) + 1);
            }    
        break;

        /* ------------------------------------------------------------------ */
        /* 필터 알림 활성화 여부 (설정 echo)                                     */
        /* ------------------------------------------------------------------ */
        case ACCESS_RSSI_ENABLED:
            snprintf(payload, PAYLOAD_BUFFER_SIZE, 
                    "{\"state\":{\"reported\":{\"access_rssi_threshold\":%d}}}", 
                    shadow_packet_info.access_rssi_threshold);
            mqtt_queue_send(AWS_MESSEGE_SHADOW_UPDATE, payload, strlen(payload) + 1);
        break;

        /* ------------------------------------------------------------------ */
        /* B9. 수면 모드 (sleep_mode echo)                                    */
        /* ------------------------------------------------------------------ */
        case SLEEP_MODE:
            snprintf(payload, PAYLOAD_BUFFER_SIZE, 
                    "{\"state\":{\"reported\":{\"sleep_mode\":%d}}}", 
                    shadow_packet_info.sleep_mode);
            mqtt_queue_send(AWS_MESSEGE_SHADOW_UPDATE, payload, strlen(payload) + 1);
            break;
        case SLEEP_SCHEDULE:
        {
            int offset = 0;
            offset += snprintf(payload + offset, PAYLOAD_BUFFER_SIZE - offset,
                               "{\"state\":{\"reported\":{\"sleep_schedule\":[");

            for (int i = 0; i < shadow_packet_info.sleep_schedule_count; i++)
            {
                offset += snprintf(payload + offset, PAYLOAD_BUFFER_SIZE - offset,
                                   "%s{\"slot_id\":%d,\"enabled\":%s,\"start_hour\":%d,\"start_minute\":%d,\"end_hour\":%d,\"end_minute\":%d,\"days_of_week\":%d}",
                                   (i > 0) ? "," : "",
                                   shadow_packet_info.sleep_schedule[i].slot_id,
                                   shadow_packet_info.sleep_schedule[i].enabled ? "true" : "false",
                                   shadow_packet_info.sleep_schedule[i].start_hour,
                                   shadow_packet_info.sleep_schedule[i].start_minute,
                                   shadow_packet_info.sleep_schedule[i].end_hour,
                                   shadow_packet_info.sleep_schedule[i].end_minute,
                                   shadow_packet_info.sleep_schedule[i].days_of_week);
            }

            offset += snprintf(payload + offset, PAYLOAD_BUFFER_SIZE - offset, "]}}}");

            if (offset > 0 && offset < PAYLOAD_BUFFER_SIZE) {
                mqtt_queue_send(AWS_MESSEGE_SHADOW_UPDATE, payload, strlen(payload) + 1);
            }
            break;
        }
        /* ------------------------------------------------------------------ */
        /* B6. 영점 조절 (tare_ack echo + 갱신된 loadcell_tare)                */
        /* ------------------------------------------------------------------ */
        case TARE_REQUEST:
            snprintf(payload, PAYLOAD_BUFFER_SIZE, 
                    "{\"state\":{\"reported\":{\"tare_ack\":\"%s\",\"loadcell_tare\":%ld}}}", 
                    shadow_packet_info.tare_request, 
                    app_config->case_raw_data);
            mqtt_queue_send(AWS_MESSEGE_SHADOW_UPDATE, payload, strlen(payload) + 1);
        break;

        /* ------------------------------------------------------------------ */
        /* B4. 정수 필터 초기화 (water_filter_reset_ack + 수명 100%)            */
        /* ------------------------------------------------------------------ */
        case WATER_FILETER_RESET:
            snprintf(payload, PAYLOAD_BUFFER_SIZE, 
                    "{\"state\":{\"reported\":{\"water_filter_reset_ack\":\"%s\",\"water_filter_life_pct\":100}}}", 
                    shadow_packet_info.water_filter_reset_request);
            mqtt_queue_send(AWS_MESSEGE_SHADOW_UPDATE, payload, strlen(payload) + 1);
            break;

        /* ------------------------------------------------------------------ */
        /* B5. 이물질 필터 초기화 (debris_filter_reset_ack + 수명 100%)          */
        /* ------------------------------------------------------------------ */
        case DEBRIS_FILTER_RESET:
            snprintf(payload, PAYLOAD_BUFFER_SIZE, 
                    "{\"state\":{\"reported\":{\"debris_filter_reset_ack\":\"%s\",\"debris_filter_life_pct\":100}}}", 
                    shadow_packet_info.debris_filter_reset_request);
            mqtt_queue_send(AWS_MESSEGE_SHADOW_UPDATE, payload, strlen(payload) + 1);
            break;

        /* ------------------------------------------------------------------ */
        /* B3. 원격 재부팅 (reboot_ack echo 후 기기 재부팅)                      */
        /* ------------------------------------------------------------------ */
        case REBOOT_REQUEST:
            snprintf(payload, PAYLOAD_BUFFER_SIZE, 
                    "{\"state\":{\"reported\":{\"reboot_ack\":\"%s\"}}}", 
                    shadow_packet_info.reboot_request);
            mqtt_queue_send(AWS_MESSEGE_SHADOW_UPDATE, payload, strlen(payload) + 1);
            break;
/* ------------------------------------------------------------------ */
        /* Pallo Release 응답 (pallo_release echo -> delta 해소)               */
        /* ------------------------------------------------------------------ */
        case PALLO_RELEASE:
            snprintf(payload, PAYLOAD_BUFFER_SIZE, 
                    "{\"state\":{\"reported\":{\"pallo_release\":{\"request_id\":\"%s\",\"pallo_id\":\"%s\",\"until\":%lu}}}}", 
                    shadow_packet_info.pallo_release.request_id,
                    shadow_packet_info.pallo_release.pallo_id,
                    (unsigned long)shadow_packet_info.pallo_release.until);
            mqtt_queue_send(AWS_MESSEGE_SHADOW_UPDATE, payload, strlen(payload) + 1);
            break;
/* ------------------------------------------------------------------ */
        /* 필터 알림 활성화 여부 (filter_alert_enabled echo)                  */
        /* ------------------------------------------------------------------ */
    case FILTER_ALERT_ENABLE:
        snprintf(payload, PAYLOAD_BUFFER_SIZE, 
                "{\"state\":{\"reported\":{\"filter_alert_enabled\":%s}}}", 
                shadow_packet_info.filter_alert_enabled ? "true" : "false");
        mqtt_queue_send(AWS_MESSEGE_SHADOW_UPDATE, payload, strlen(payload) + 1);
        break;
        default:
            break;
    }
    free(payload);
}

bool parse_shadow_get_state(const char *payload, size_t len, shadow_state_info_t *out_info)
{
    if (payload == NULL || out_info == NULL) {
        return false;
    }

    memset(out_info, 0, sizeof(shadow_state_info_t));

    cJSON *root = cJSON_ParseWithLength(payload, len);
    if (root == NULL) {
        ESP_LOGE(TAG, "get/accepted JSON 파싱 실패");
        return false;
    }

    // 1. 공통 메타 필드 (version: 79, timestamp: 1793153431)
    cJSON *ver_item = cJSON_GetObjectItem(root, "version");
    if (cJSON_IsNumber(ver_item)) {
        shadow_packet_info.version = (uint32_t)ver_item->valuedouble;
        out_info->shadow_packet_info.version = shadow_packet_info.version;
    }

    cJSON *time_item = cJSON_GetObjectItem(root, "timestamp");
    if (cJSON_IsNumber(time_item)) {
        shadow_packet_info.timestamp = (uint32_t)time_item->valuedouble;
        out_info->shadow_packet_info.timestamp = shadow_packet_info.timestamp;
    }

    // 2. state 객체 진입
    cJSON *state = cJSON_GetObjectItem(root, "state");
    if (state == NULL || !cJSON_IsObject(state)) {
        cJSON_Delete(root);
        return false;
    }

    // 3. state 내부의 "desired" 타겟 객체 진입 (부팅 동기화는 desired 기준)
    cJSON *target = cJSON_GetObjectItem(state, "desired");
    if (target == NULL || !cJSON_IsObject(target)) {
        // desired가 없을 경우 delta 시도
        target = cJSON_GetObjectItem(state, "delta");
    }

    if (target == NULL || !cJSON_IsObject(target)) {
        ESP_LOGW(TAG, "state 내부에 desired/delta 객체가 없음");
        cJSON_Delete(root);
        return false;
    }

    // 4. 필드별 파싱 및 static 변수와 비교하여 변경된 항목만 valid 비트 세팅
// pallo_release (Object)
    cJSON *release_obj = cJSON_GetObjectItem(target, "pallo_release");
    if (cJSON_IsObject(release_obj)) {
        cJSON *f_req_id   = cJSON_GetObjectItem(release_obj, "request_id");
        cJSON *f_pallo_id = cJSON_GetObjectItem(release_obj, "pallo_id");
        cJSON *f_until    = cJSON_GetObjectItem(release_obj, "until");

        if (cJSON_IsString(f_req_id) && f_req_id->valuestring && strlen(f_req_id->valuestring) > 0) {
            pallo_release_t temp_rel = {0};

            snprintf(temp_rel.request_id, sizeof(temp_rel.request_id), "%s", f_req_id->valuestring);

            if (cJSON_IsString(f_pallo_id) && f_pallo_id->valuestring) {
                snprintf(temp_rel.pallo_id, sizeof(temp_rel.pallo_id), "%s", f_pallo_id->valuestring);
            }

            if (cJSON_IsNumber(f_until)) {
                temp_rel.until = (uint32_t)f_until->valuedouble;
            }

            memcpy(&out_info->shadow_packet_info.pallo_release, &temp_rel, sizeof(pallo_release_t));

            if (strncmp(shadow_packet_info.pallo_release.request_id, temp_rel.request_id, sizeof(temp_rel.request_id)) != 0) {
                memcpy(&shadow_packet_info.pallo_release, &temp_rel, sizeof(pallo_release_t));
                out_info->valid.has_pallo_release = 1;
            }
        }
    }
    // filter_alert_enabled (bool: true)
    cJSON *item = cJSON_GetObjectItem(target, "filter_alert_enabled");
    if (cJSON_IsBool(item)) {
        bool val = cJSON_IsTrue(item);
        shadow_packet_info.filter_alert_enabled = val;
        out_info->valid.has_filter_alert_enabled = 1;
        out_info->shadow_packet_info.filter_alert_enabled = val;
    }

    // access_rssi_threshold (int: 0)
    item = cJSON_GetObjectItem(target, "access_rssi_threshold");
    if (cJSON_IsNumber(item)) {
        int val = item->valueint;
        shadow_packet_info.access_rssi_threshold = val;
        out_info->valid.has_access_rssi_threshold = 1;
        out_info->shadow_packet_info.access_rssi_threshold = val;
    }

    // sleep_mode (int: 0)
    item = cJSON_GetObjectItem(target, "sleep_mode");
    if (cJSON_IsNumber(item)) {
        int val = item->valueint;
        shadow_packet_info.sleep_mode = val;
        out_info->valid.has_sleep_mode = 1;
        out_info->shadow_packet_info.sleep_mode = val;
    }

    // current_mode (int: 0) -> 현재 reported가 3이므로 0으로 변경 감지됨
    item = cJSON_GetObjectItem(target, "current_mode");
    if (cJSON_IsNumber(item)) {
        int val = item->valueint;
        shadow_packet_info.current_mode = val;
        out_info->valid.has_current_mode = 1;
        out_info->shadow_packet_info.current_mode = val;
    }

    // tare_request ("4f260ef6-f24d-4e9c-b41f-ab8a77e1af0b")
    item = cJSON_GetObjectItem(target, "tare_request");
    if (cJSON_IsString(item) && item->valuestring && strlen(item->valuestring) > 0) {
        if (strncmp(shadow_packet_info.tare_request, item->valuestring, sizeof(shadow_packet_info.tare_request)) != 0) {
            snprintf(shadow_packet_info.tare_request, sizeof(shadow_packet_info.tare_request), "%s", item->valuestring);
            out_info->valid.has_tare_request = 1;
        }
        snprintf(out_info->shadow_packet_info.tare_request, sizeof(out_info->shadow_packet_info.tare_request), "%s", item->valuestring);
    }

    // water_filter_reset_request ("58da8fb4-fcd1-401d-8cdb-b456d4f4a786")
    item = cJSON_GetObjectItem(target, "water_filter_reset_request");
    if (cJSON_IsString(item) && item->valuestring && strlen(item->valuestring) > 0) {
        if (strncmp(shadow_packet_info.water_filter_reset_request, item->valuestring, sizeof(shadow_packet_info.water_filter_reset_request)) != 0) {
            snprintf(shadow_packet_info.water_filter_reset_request, sizeof(shadow_packet_info.water_filter_reset_request), "%s", item->valuestring);
            out_info->valid.has_water_filter_reset = 1;
        }
        snprintf(out_info->shadow_packet_info.water_filter_reset_request, sizeof(out_info->shadow_packet_info.water_filter_reset_request), "%s", item->valuestring);
    }

    // debris_filter_reset_request ("850db5bb-8ed5-4205-b55e-04048975f9e5")
    item = cJSON_GetObjectItem(target, "debris_filter_reset_request");
    if (cJSON_IsString(item) && item->valuestring && strlen(item->valuestring) > 0) {
        if (strncmp(shadow_packet_info.debris_filter_reset_request, item->valuestring, sizeof(shadow_packet_info.debris_filter_reset_request)) != 0) {
            snprintf(shadow_packet_info.debris_filter_reset_request, sizeof(shadow_packet_info.debris_filter_reset_request), "%s", item->valuestring);
            out_info->valid.has_debris_filter_reset = 1;
        }
        snprintf(out_info->shadow_packet_info.debris_filter_reset_request, sizeof(out_info->shadow_packet_info.debris_filter_reset_request), "%s", item->valuestring);
    }

    // reboot_request ("c29ecda9-a78e-432e-9d94-918742c2e55e")
    item = cJSON_GetObjectItem(target, "reboot_request");
    if (cJSON_IsString(item) && item->valuestring && strlen(item->valuestring) > 0) {
        if (strncmp(shadow_packet_info.reboot_request, item->valuestring, sizeof(shadow_packet_info.reboot_request)) != 0) {
            snprintf(shadow_packet_info.reboot_request, sizeof(shadow_packet_info.reboot_request), "%s", item->valuestring);
            out_info->valid.has_reboot_request = 1;
        }
        snprintf(out_info->shadow_packet_info.reboot_request, sizeof(out_info->shadow_packet_info.reboot_request), "%s", item->valuestring);
    }
    // sleep_schedule (배열, 최대 10개 슬롯)
    item = cJSON_GetObjectItem(target, "sleep_schedule");
    if (cJSON_IsArray(item)) {
        int count = cJSON_GetArraySize(item);
        if (count > 10) {
            count = 10;
        }

        shadow_packet_info.sleep_schedule_count = count;
        out_info->shadow_packet_info.sleep_schedule_count = count;

        for (int i = 0; i < count; i++) {
            cJSON *slot = cJSON_GetArrayItem(item, i);
            if (!cJSON_IsObject(slot)) continue;

            cJSON *slot_id      = cJSON_GetObjectItem(slot, "slot_id");
            cJSON *enabled      = cJSON_GetObjectItem(slot, "enabled");
            cJSON *start_hour   = cJSON_GetObjectItem(slot, "start_hour");
            cJSON *start_minute = cJSON_GetObjectItem(slot, "start_minute");
            cJSON *end_hour     = cJSON_GetObjectItem(slot, "end_hour");
            cJSON *end_minute   = cJSON_GetObjectItem(slot, "end_minute");
            cJSON *days         = cJSON_GetObjectItem(slot, "days_of_week");

            if (cJSON_IsNumber(slot_id))      shadow_packet_info.sleep_schedule[i].slot_id      = (uint8_t)slot_id->valueint;
            if (cJSON_IsBool(enabled))        shadow_packet_info.sleep_schedule[i].enabled      = cJSON_IsTrue(enabled);
            if (cJSON_IsNumber(start_hour))   shadow_packet_info.sleep_schedule[i].start_hour   = (uint8_t)start_hour->valueint;
            if (cJSON_IsNumber(start_minute)) shadow_packet_info.sleep_schedule[i].start_minute = (uint8_t)start_minute->valueint;
            if (cJSON_IsNumber(end_hour))     shadow_packet_info.sleep_schedule[i].end_hour     = (uint8_t)end_hour->valueint;
            if (cJSON_IsNumber(end_minute))   shadow_packet_info.sleep_schedule[i].end_minute   = (uint8_t)end_minute->valueint;
            if (cJSON_IsNumber(days))         shadow_packet_info.sleep_schedule[i].days_of_week = (uint8_t)days->valueint;
        }

        memcpy(out_info->shadow_packet_info.sleep_schedule,
               shadow_packet_info.sleep_schedule,
               sizeof(shadow_packet_info.sleep_schedule));
        out_info->valid.has_sleep_schedule = 1;
    }
    cJSON_Delete(root);
    return true;
}

void shadow_mqtt_send_sync_reported(const shadow_state_info_t *shadow_data)
{
    #define SYNC_PAYLOAD_SIZE 2048

    char *payload = calloc(1, SYNC_PAYLOAD_SIZE);
    if (payload == NULL) {
        return;
    }

    int offset = 0;
    bool first = true;

    offset += snprintf(payload + offset, SYNC_PAYLOAD_SIZE - offset, "{\"state\":{\"reported\":{");

    if (shadow_data->valid.has_current_mode) {
        offset += snprintf(payload + offset, SYNC_PAYLOAD_SIZE - offset,
                           "%s\"current_mode\":%d", first ? "" : ",", shadow_packet_info.current_mode);
        first = false;
    }

    if (shadow_data->valid.has_sleep_mode) {
        offset += snprintf(payload + offset, SYNC_PAYLOAD_SIZE - offset,
                           "%s\"sleep_mode\":%d", first ? "" : ",", shadow_packet_info.sleep_mode);
        first = false;
    }

    if (shadow_data->valid.has_access_rssi_threshold) {
        offset += snprintf(payload + offset, SYNC_PAYLOAD_SIZE - offset,
                           "%s\"access_rssi_threshold\":%d", first ? "" : ",", shadow_packet_info.access_rssi_threshold);
        first = false;
    }

    if (shadow_data->valid.has_filter_alert_enabled) {
        offset += snprintf(payload + offset, SYNC_PAYLOAD_SIZE - offset,
                           "%s\"filter_alert_enabled\":%s", first ? "" : ",",
                           shadow_packet_info.filter_alert_enabled ? "true" : "false");
        first = false;
    }

    if (shadow_data->valid.has_pallo_release) {
        offset += snprintf(payload + offset, SYNC_PAYLOAD_SIZE - offset,
                           "%s\"pallo_release\":{\"request_id\":\"%s\",\"pallo_id\":\"%s\",\"until\":%lu}",
                           first ? "" : ",",
                           shadow_packet_info.pallo_release.request_id,
                           shadow_packet_info.pallo_release.pallo_id,
                           (unsigned long)shadow_packet_info.pallo_release.until);
        first = false;
    }

    if (shadow_data->valid.has_sleep_schedule) {
        offset += snprintf(payload + offset, SYNC_PAYLOAD_SIZE - offset,
                           "%s\"sleep_schedule\":[", first ? "" : ",");
        first = false;

        for (int i = 0; i < shadow_packet_info.sleep_schedule_count; i++) {
            offset += snprintf(payload + offset, SYNC_PAYLOAD_SIZE - offset,
                               "%s{\"slot_id\":%d,\"enabled\":%s,\"start_hour\":%d,\"start_minute\":%d,\"end_hour\":%d,\"end_minute\":%d,\"days_of_week\":%d}",
                               (i > 0) ? "," : "",
                               shadow_packet_info.sleep_schedule[i].slot_id,
                               shadow_packet_info.sleep_schedule[i].enabled ? "true" : "false",
                               shadow_packet_info.sleep_schedule[i].start_hour,
                               shadow_packet_info.sleep_schedule[i].start_minute,
                               shadow_packet_info.sleep_schedule[i].end_hour,
                               shadow_packet_info.sleep_schedule[i].end_minute,
                               shadow_packet_info.sleep_schedule[i].days_of_week);
        }
        offset += snprintf(payload + offset, SYNC_PAYLOAD_SIZE - offset, "]");
    }

    if (shadow_data->valid.has_water_filter_reset) {
        offset += snprintf(payload + offset, SYNC_PAYLOAD_SIZE - offset,
                           "%s\"water_filter_reset_ack\":\"%s\",\"water_filter_life_pct\":100",
                           first ? "" : ",", shadow_packet_info.water_filter_reset_request);
        first = false;
    }

    if (shadow_data->valid.has_debris_filter_reset) {
        offset += snprintf(payload + offset, SYNC_PAYLOAD_SIZE - offset,
                           "%s\"debris_filter_reset_ack\":\"%s\",\"debris_filter_life_pct\":100",
                           first ? "" : ",", shadow_packet_info.debris_filter_reset_request);
        first = false;
    }

    if (shadow_data->valid.has_reboot_request) {
        offset += snprintf(payload + offset, SYNC_PAYLOAD_SIZE - offset,
                           "%s\"reboot_ack\":\"%s\"",
                           first ? "" : ",", shadow_packet_info.reboot_request);
        first = false;
    }

    offset += snprintf(payload + offset, SYNC_PAYLOAD_SIZE - offset, "}}}");

    if (!first && offset > 0 && offset < SYNC_PAYLOAD_SIZE) {
        mqtt_queue_send(AWS_MESSEGE_SHADOW_UPDATE, payload, strlen(payload) + 1);
    }

    free(payload);
}

void shadow_mqtt_get_accepted_rx_messege(MQTTPublishInfo_t * pPublishInfo)
{
    char* Payload = calloc(1, pPublishInfo->payloadLength + 1);
    int payload_len = pPublishInfo->payloadLength;

    if (Payload == NULL)
        return;
    memcpy(Payload, pPublishInfo->pPayload, pPublishInfo->payloadLength);
    Payload[pPublishInfo->payloadLength] = 0;

    ESP_LOGI(TAG, "Payload Length: %d, Data: %.*s", 
            (int)payload_len, (int)payload_len, (const char *)Payload);

    shadow_state_info_t shadow_data;
    if (!parse_shadow_get_state((const char *)pPublishInfo->pPayload, pPublishInfo->payloadLength, &shadow_data)) {
        ESP_LOGE(TAG, "Shadow Get 응답 파싱 실패");
        free(Payload);       
        return;
    }

    Get_Accepted_Init = true;
    ESP_LOGI(TAG, "=== 부팅 시 Shadow 최신 동기화 시작 (v%u) ===", shadow_data.shadow_packet_info.version);

    app_config_t* app_config = get_app_config();
    bool need_nvs_save = false;

    // 1. 동작 모드 (current_mode) - 기존 모드와 다를 때만 적용 및 보고
    if (shadow_data.valid.has_current_mode) {
        if (app_config->op_mode != shadow_packet_info.current_mode) { // ← app_config 내 실제 필드명으로 맞추세요
            ESP_LOGI(TAG, "최신 동작 모드 적용: %d", shadow_packet_info.current_mode);
            uint32_t mode = (uint32_t)shadow_packet_info.current_mode; 
            Opmode_Set(&mode); 
        } 
    }

    // 2. RSSI 임계값 (access_rssi_threshold)
    if (shadow_data.valid.has_access_rssi_threshold) {
        if (app_config->gate_way_rssi_th != shadow_packet_info.access_rssi_threshold) {
            ESP_LOGI(TAG, "최신 rssi 적용: %d", shadow_packet_info.access_rssi_threshold);
            app_config->gate_way_rssi_th = shadow_packet_info.access_rssi_threshold;
            need_nvs_save = true;
        }
    }

    // 3. 수면 모드 (sleep_mode)
    if (shadow_data.valid.has_sleep_mode) {
        if (app_config->sleep_mode != shadow_packet_info.sleep_mode) {
            ESP_LOGI(TAG, "최신 수면 모드 적용: %d", shadow_packet_info.sleep_mode);
            app_config->sleep_mode = shadow_packet_info.sleep_mode;
            need_nvs_save = true;
            if (app_config->sleep_mode == 0 || app_config->sleep_mode == 2) {
                Night_Mode(app_config->sleep_mode == 2);
            }
        } 
    }

    // 4. 필터 알림 여부 (filter_alert_enabled)
    if (shadow_data.valid.has_filter_alert_enabled) {
        if (app_config->filter_alert_enabled != shadow_packet_info.filter_alert_enabled) { // ← 실제 getter/필드명 확인
            app_config->filter_alert_enabled = shadow_packet_info.filter_alert_enabled;
            need_nvs_save = true;
            ESP_LOGI(TAG, "필터 알림 옵션 적용: %s", shadow_packet_info.filter_alert_enabled ? "true" : "false");
        } 
    }

    if (shadow_data.valid.has_sleep_schedule) {
        uint8_t count = shadow_packet_info.sleep_schedule_count;
        if (count > MAX_SLEEP_SCHEDULES) {
            count = MAX_SLEEP_SCHEDULES;
        }
        sleep_schedule_slot_t temp_sched[MAX_SLEEP_SCHEDULES] = {0};
        memcpy(temp_sched, shadow_packet_info.sleep_schedule, sizeof(sleep_schedule_slot_t) * count);

        if (memcmp(app_config->sleep_schedule, temp_sched, sizeof(temp_sched)) != 0) {
            ESP_LOGI(TAG, "수면 스케줄 적용 (슬롯 %d개)", count);
            memcpy(app_config->sleep_schedule, temp_sched, sizeof(temp_sched));
            need_nvs_save = true;
        } 
    }

    // 변경된 항목이 1개라도 있을 때만 NVS에 한 번에 기록
    if (need_nvs_save) {
        app_nvs_save_set();
    }

    // valid가 1로 남은(실제 변경된) 항목만 모아서 reported 전송 (모두 0이면 전송 안 함)
    shadow_mqtt_send_sync_reported(&shadow_data);
    print_shadow_packet_info(&shadow_packet_info);
    free(Payload);
}
bool parse_shadow_state(const char *payload, size_t len, shadow_state_info_t *out_info)
{
    if (payload == NULL || len == 0 || out_info == NULL) {
        ESP_LOGE(TAG, "인자 오류: payload 또는 out_info가 NULL이거나 길이가 0");
        return false;
    }

    memset(out_info, 0, sizeof(shadow_state_info_t));

    cJSON *root = cJSON_ParseWithLength(payload, len);
    if (root == NULL) {
        ESP_LOGE(TAG, "JSON 파싱 실패! (len: %d)", (int)len);
        return false;
    }

    cJSON *ver_item = cJSON_GetObjectItem(root, "version");
    if (cJSON_IsNumber(ver_item)) {
        shadow_packet_info.version = (uint32_t)ver_item->valuedouble;
        out_info->shadow_packet_info.version = shadow_packet_info.version;
    }

    cJSON *time_item = cJSON_GetObjectItem(root, "timestamp");
    if (cJSON_IsNumber(time_item)) {
        shadow_packet_info.timestamp = (uint32_t)time_item->valuedouble;
        out_info->shadow_packet_info.timestamp = shadow_packet_info.timestamp;
    }

    cJSON *state = cJSON_GetObjectItem(root, "state");
    if (state == NULL || !cJSON_IsObject(state)) {
        ESP_LOGE(TAG, "state 오브젝트 누락");
        cJSON_Delete(root);
        return false;
    }

    // 1. filter_alert_enabled (키가 있으면 무조건 valid = 1)
    cJSON *item = cJSON_GetObjectItem(state, "filter_alert_enabled");
    if (cJSON_IsBool(item)) {
        bool val = cJSON_IsTrue(item);
        shadow_packet_info.filter_alert_enabled = val;
        out_info->shadow_packet_info.filter_alert_enabled = val;
        out_info->valid.has_filter_alert_enabled = 1;
    }

    // 2. pallo_release
    cJSON *release_obj = cJSON_GetObjectItem(state, "pallo_release");
    if (cJSON_IsObject(release_obj)) {
        cJSON *f_req_id   = cJSON_GetObjectItem(release_obj, "request_id");
        cJSON *f_pallo_id = cJSON_GetObjectItem(release_obj, "pallo_id");
        cJSON *f_until    = cJSON_GetObjectItem(release_obj, "until");

        if (cJSON_IsString(f_req_id) && f_req_id->valuestring && strlen(f_req_id->valuestring) > 0) {
            pallo_release_t temp_rel = {0};
            snprintf(temp_rel.request_id, sizeof(temp_rel.request_id), "%s", f_req_id->valuestring);

            if (cJSON_IsString(f_pallo_id) && f_pallo_id->valuestring) {
                snprintf(temp_rel.pallo_id, sizeof(temp_rel.pallo_id), "%s", f_pallo_id->valuestring);
            }
            if (cJSON_IsNumber(f_until)) {
                temp_rel.until = (uint32_t)f_until->valuedouble;
            }

            memcpy(&out_info->shadow_packet_info.pallo_release, &temp_rel, sizeof(pallo_release_t));
            memcpy(&shadow_packet_info.pallo_release, &temp_rel, sizeof(pallo_release_t));
            out_info->valid.has_pallo_release = 1;
        }
    }

    // 3. access_rssi_threshold
    item = cJSON_GetObjectItem(state, "access_rssi_threshold");
    if (cJSON_IsNumber(item)) {
        int val = item->valueint;
        shadow_packet_info.access_rssi_threshold = val;
        out_info->shadow_packet_info.access_rssi_threshold = val;
        out_info->valid.has_access_rssi_threshold = 1;
    }

    // 4. sleep_mode
    item = cJSON_GetObjectItem(state, "sleep_mode");
    if (cJSON_IsNumber(item)) {
        int val = item->valueint;
        shadow_packet_info.sleep_mode = val;
        out_info->shadow_packet_info.sleep_mode = val;
        out_info->valid.has_sleep_mode = 1;
    }

    // 5. current_mode
    item = cJSON_GetObjectItem(state, "current_mode");
    if (cJSON_IsNumber(item)) {
        int val = item->valueint;
        shadow_packet_info.current_mode = val;
        out_info->shadow_packet_info.current_mode = val;
        out_info->valid.has_current_mode = 1;
    }

    // 6. tare_request (키가 있으면 무조건 valid = 1)
    item = cJSON_GetObjectItem(state, "tare_request");
    if (cJSON_IsString(item) && item->valuestring && strlen(item->valuestring) > 0) {
        snprintf(shadow_packet_info.tare_request, sizeof(shadow_packet_info.tare_request), "%s", item->valuestring);
        snprintf(out_info->shadow_packet_info.tare_request, sizeof(out_info->shadow_packet_info.tare_request), "%s", item->valuestring);
        out_info->valid.has_tare_request = 1;
    }

    // 7. water_filter_reset_request
    item = cJSON_GetObjectItem(state, "water_filter_reset_request");
    if (cJSON_IsString(item) && item->valuestring && strlen(item->valuestring) > 0) {
        snprintf(shadow_packet_info.water_filter_reset_request, sizeof(shadow_packet_info.water_filter_reset_request), "%s", item->valuestring);
        snprintf(out_info->shadow_packet_info.water_filter_reset_request, sizeof(out_info->shadow_packet_info.water_filter_reset_request), "%s", item->valuestring);
        out_info->valid.has_water_filter_reset = 1;
    }

    // 8. debris_filter_reset_request
    item = cJSON_GetObjectItem(state, "debris_filter_reset_request");
    if (cJSON_IsString(item) && item->valuestring && strlen(item->valuestring) > 0) {
        snprintf(shadow_packet_info.debris_filter_reset_request, sizeof(shadow_packet_info.debris_filter_reset_request), "%s", item->valuestring);
        snprintf(out_info->shadow_packet_info.debris_filter_reset_request, sizeof(out_info->shadow_packet_info.debris_filter_reset_request), "%s", item->valuestring);
        out_info->valid.has_debris_filter_reset = 1;
    }

    // 9. reboot_request
    item = cJSON_GetObjectItem(state, "reboot_request");
    if (cJSON_IsString(item) && item->valuestring && strlen(item->valuestring) > 0) {
        snprintf(shadow_packet_info.reboot_request, sizeof(shadow_packet_info.reboot_request), "%s", item->valuestring);
        snprintf(out_info->shadow_packet_info.reboot_request, sizeof(out_info->shadow_packet_info.reboot_request), "%s", item->valuestring);
        out_info->valid.has_reboot_request = 1;
    }

    // 10. sleep_schedule
    cJSON *sched_arr = cJSON_GetObjectItem(state, "sleep_schedule");
    if (cJSON_IsArray(sched_arr)) {
        sleep_schedule_slot_t temp_sched[MAX_SLEEP_SCHEDULES] = {0};
        uint8_t count = 0;

        cJSON *elem = NULL;
        cJSON_ArrayForEach(elem, sched_arr) {
            if (count >= MAX_SLEEP_SCHEDULES) break;
            if (!cJSON_IsObject(elem)) continue;

            cJSON *f_slot_id   = cJSON_GetObjectItem(elem, "slot_id");
            cJSON *f_enabled   = cJSON_GetObjectItem(elem, "enabled");
            cJSON *f_st_hour   = cJSON_GetObjectItem(elem, "start_hour");
            cJSON *f_st_min    = cJSON_GetObjectItem(elem, "start_minute");
            cJSON *f_end_hour  = cJSON_GetObjectItem(elem, "end_hour");
            cJSON *f_end_min   = cJSON_GetObjectItem(elem, "end_minute");
            cJSON *f_days      = cJSON_GetObjectItem(elem, "days_of_week");

            if (cJSON_IsNumber(f_slot_id))  temp_sched[count].slot_id      = (uint8_t)f_slot_id->valueint;
            if (cJSON_IsBool(f_enabled))    temp_sched[count].enabled      = cJSON_IsTrue(f_enabled);
            if (cJSON_IsNumber(f_st_hour))  temp_sched[count].start_hour   = (uint8_t)f_st_hour->valueint;
            if (cJSON_IsNumber(f_st_min))   temp_sched[count].start_minute = (uint8_t)f_st_min->valueint;
            if (cJSON_IsNumber(f_end_hour)) temp_sched[count].end_hour     = (uint8_t)f_end_hour->valueint;
            if (cJSON_IsNumber(f_end_min))  temp_sched[count].end_minute   = (uint8_t)f_end_min->valueint;
            if (cJSON_IsNumber(f_days))     temp_sched[count].days_of_week = (uint8_t)f_days->valueint;

            count++;
        }

        memcpy(out_info->shadow_packet_info.sleep_schedule, temp_sched, sizeof(temp_sched));
        out_info->shadow_packet_info.sleep_schedule_count = count;
        memcpy(shadow_packet_info.sleep_schedule, temp_sched, sizeof(temp_sched));
        shadow_packet_info.sleep_schedule_count = count;
        out_info->valid.has_sleep_schedule = 1;
    }

    cJSON_Delete(root);
    return true;
}
/* ========================================================== */
/* 수신 메시지 처리 메인 함수                                  */
/* ========================================================== */
void set_reset_flag(void);
void HX711_cal_init(uint16_t cal);
void shadow_mqtt_update_delta_rx_messege(MQTTPublishInfo_t * pPublishInfo)
{
    shadow_state_info_t shadow_data;

    char* Payload = calloc(1, pPublishInfo->payloadLength + 1);
    int payload_len = pPublishInfo->payloadLength;

    if (Payload == NULL)
        return;

    memcpy(Payload, pPublishInfo->pPayload, pPublishInfo->payloadLength);
    Payload[pPublishInfo->payloadLength] = 0;

    ESP_LOGI(TAG, "Payload Length: %d, Data: %.*s",
            (int)payload_len, (int)payload_len, (const char *)Payload);

    if (!parse_shadow_state((const char *)Payload, payload_len, &shadow_data)) {
        ESP_LOGE(TAG, "Shadow Payload 파싱 실패");
        free(Payload);
        return;
    }

    bool need_nvs_save = false;
    app_config_t* app_config = get_app_config();

    if (shadow_data.valid.has_access_rssi_threshold) {
        if (app_config->gate_way_rssi_th != shadow_data.shadow_packet_info.access_rssi_threshold) {
            app_config->gate_way_rssi_th = shadow_data.shadow_packet_info.access_rssi_threshold;
            need_nvs_save = true;
        }
    }

    if (shadow_data.valid.has_filter_alert_enabled) {
        if (app_config->filter_alert_enabled != shadow_packet_info.filter_alert_enabled) {
            app_config->filter_alert_enabled = shadow_packet_info.filter_alert_enabled;
            need_nvs_save = true;
        }
    }

    if (shadow_data.valid.has_sleep_mode) {
        if (app_config->sleep_mode != shadow_packet_info.sleep_mode) {
            app_config->sleep_mode = shadow_packet_info.sleep_mode;
            need_nvs_save = true;
            if (app_config->sleep_mode == 0 || app_config->sleep_mode == 2) {
                Night_Mode(app_config->sleep_mode == 0 ? false : true);
            }
        }
    }

    if (shadow_data.valid.has_pallo_release) {
        uint8_t mac[6] = {0};
        const char *mac_str = shadow_data.shadow_packet_info.pallo_release.pallo_id;
        if (strncmp(mac_str, "PALLO_", 6) == 0) mac_str += 6;

        if (sscanf(mac_str, "%2hhx%2hhx%2hhx%2hhx%2hhx%2hhx",
                   &mac[0], &mac[1], &mac[2], &mac[3], &mac[4], &mac[5]) == 6) {
            black_list_init(mac, 60);
        } else {
            ESP_LOGE(TAG, "잘못된 pallo_id 형식: %s", shadow_data.shadow_packet_info.pallo_release.pallo_id);
            shadow_data.valid.has_pallo_release = 0; // 형식 오류 시 ACK 전송 제외
        }
    }

    if (shadow_data.valid.has_sleep_schedule) {
        uint8_t count = shadow_data.shadow_packet_info.sleep_schedule_count;
        memset(app_config->sleep_schedule, 0, sizeof(app_config->sleep_schedule));
        memcpy(app_config->sleep_schedule, shadow_data.shadow_packet_info.sleep_schedule, sizeof(sleep_schedule_slot_t) * count);
        need_nvs_save = true;
    }

    if (shadow_data.valid.has_current_mode) {
        uint32_t mode = (uint32_t)shadow_packet_info.current_mode;
        Opmode_Set(&mode);
        // 참고: Opmode_Set() 내부에서 이미 reported를 보낸다면 아래 줄을 추가해 중복 전송 방지
        // shadow_data.valid.has_current_mode = 0;
    }

    if (shadow_data.valid.has_debris_filter_reset) {
        motor_change();
    }

    if (shadow_data.valid.has_water_filter_reset) {
        filter_change();
    }

    if (shadow_data.valid.has_tare_request) {
        HX711_cal_init(1); // 영점 완료 후 Set_tare_request()에서 별도 전송
    }

    if (shadow_data.valid.has_reboot_request) {
        set_reset_flag();
    }

    if (need_nvs_save) {
        app_nvs_save_set();
    }

    // 내려온 항목들만 모아서 reported로 한 번에 전송
    shadow_mqtt_send_sync_reported(&shadow_data);

    free(Payload);
}

//펌웨어 파일 전송 




