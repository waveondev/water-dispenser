#include "tx_mqtt.h"

#include "topic_list.h"
#include "cJSON.h"
#include "esp_mac.h"
#include "mqtt_operations.h"
#include "aws_iot_task.h"
#include "app_config_flash.h"
#include "device_config.h"
#include "ble_tracker_id.h"
#include "ble_parse.h"
#include "ble_task.h"
#include "jobs_mqtt.h"
#include "esp_random.h"
#include "opmode_task.h"
#include "ble_tracker_id.h"
#include "esp_wifi.h"
#include "esp_sntp.h"  // v5.x 호환용
#include "clock.h"
#include "math.h"
#include <time.h>
static const char *TAG = __FILE__;

static uint16_t water_fault_code = 0;
static uint16_t water_fault_code_buf = 0;

void water_fault_enable(uint16_t status)
{
    water_fault_code |= status;
    if(water_fault_code != water_fault_code_buf)
    {
        water_fault_code_buf = water_fault_code;
        ESP_LOGI(TAG,"MESSEGE_DIAGNOSTICS = %04x", status);
        
        mqtt_queue_send(MESSEGE_DIAGNOSTICS,&status,sizeof(status));
    }
}

void water_fault_disable(uint16_t status)
{
    water_fault_code &= ~(status);
    if(water_fault_code != water_fault_code_buf)
    {
        water_fault_code_buf = water_fault_code;
        mqtt_queue_send(MESSEGE_DIAGNOSTICS,&status,sizeof(status));
    }
}

void generate_uuid_v4(char *buffer, size_t buffer_size)
{
    if (buffer == NULL || buffer_size < 37) {
        return;
    }

    uint8_t bytes[16];
    // ESP32 하드웨어 RNG로 16바이트(128비트) 완전 난수 생성
    esp_fill_random(bytes, sizeof(bytes));

    // RFC 4122 표준 UUID v4 필수 비트 마스킹
    bytes[6] = (bytes[6] & 0x0F) | 0x40; // Version 4 (0100xxxx)
    bytes[8] = (bytes[8] & 0x3F) | 0x80; // Variant 1 (10xxxxxx -> 8, 9, a, b)

    snprintf(buffer, buffer_size,
             "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
             bytes[0], bytes[1], bytes[2], bytes[3],
             bytes[4], bytes[5],
             bytes[6], bytes[7],
             bytes[8], bytes[9],
             bytes[10], bytes[11], bytes[12], bytes[13], bytes[14], bytes[15]);
}

#define G_UUID
static cJSON* Get_cJSON_Header(messege_tx_mqtt_cmd_e cmd,  tracker_mqtt_packet_t* tracker_mqtt_packet)
{
    time_t now;
    time(&now);
    uint32_t current_timestamp = (uint32_t)now;
    client_info_t* client = NULL;
    if(tracker_mqtt_packet != NULL)
        client = get_conn_client_by_mac(tracker_mqtt_packet->mac);
    cJSON *root = cJSON_CreateObject();
    if(root == NULL)
        return root;
    /* Root 레벨 필수 필드 추가 */
    char buffer[40];
    app_config_t* app_config = get_app_config();
    generate_uuid_v4(buffer,sizeof(buffer));
    cJSON_AddStringToObject(root, "id", buffer); /* 실제로는 uuid 생성 함수 사용 */
    if(TRACKER_MESSEGE_ACTIVITY <= cmd)
    {
        cJSON_AddStringToObject(root, "env", app_config->env_mode);
        cJSON_AddStringToObject(root, "device_type", "pallo"); 
    }
    else
    {
        cJSON_AddStringToObject(root, "env", app_config->env_mode);
        cJSON_AddStringToObject(root, "device_type", CONFIG_DEVICE_TYPE); 
    }
    
    switch(cmd)
    {
        case MESSEGE_REGISTRATION:
            cJSON_AddStringToObject(root, "event_type", "registration");
        break;
        case MESSEGE_BOOT:
            cJSON_AddStringToObject(root, "event_type", "boot");
        break;
        case MESSEGE_ACCESS:
            cJSON_AddStringToObject(root, "event_type", "access");
        break;
        case MESSEGE_DRINK:
            cJSON_AddStringToObject(root, "event_type", "drink");
        break;
        case MESSEGE_DIAGNOSTICS:
            cJSON_AddStringToObject(root, "event_type", "diagnostics");
        break;
        case MESSEGE_HEALTH:
            cJSON_AddStringToObject(root, "event_type", "health");
        break;

        case TRACKER_MESSEGE_ACTIVITY:
            cJSON_AddStringToObject(root, "event_type", "activity");
        break;
        case TRACKER_MESSEGE_DIAGNOSTICS:
            cJSON_AddStringToObject(root, "event_type", "diagnostics");
        break;        
        case TRACKER_MESSEGE_HEALTH:
            cJSON_AddStringToObject(root, "event_type", "health");
        break;
        case TRACKER_MESSEGE_BUTTON:
            cJSON_AddStringToObject(root, "event_type", "button");
        break;
        
        default:
        cJSON_Delete(root);
        return NULL;
    }
    char str[20];
    if(TRACKER_MESSEGE_ACTIVITY <= cmd)
    {
        if(client != NULL)
        {
                snprintf(str, sizeof(str), "v%d.%d.%d",client->health_res.health_data_res.major,
                                                client->health_res.health_data_res.minor,
                                                client->health_res.health_data_res.patch
                            );
        }
        else
        {
                snprintf(str, sizeof(str), "v%d.%d.%d",0,0,0                            );
        }

        cJSON_AddStringToObject(root, "firmware", str);
    }
    else
    {
        snprintf(str, sizeof(str), "v%d.%d.%d",WATER_MAJOR,
                                        WATER_MINOR,
                                        WATER_PATCH
                    );
        cJSON_AddStringToObject(root, "firmware", str);
    }

    cJSON_AddNumberToObject(root, "timestamp", current_timestamp); /* 현재 시간 unix epoch seconds */

    return root;
}

static cJSON* Get_cJSON_Data(mqtt_packet_t* mqtt_packet)
{
    cJSON *data_obj = cJSON_CreateObject();
    uint8_t mac_byte[6];
    char dynamicMacStr[13]; // 12자리 MAC 문자열 + 널 종료 문자(\0)
    cJSON *subsystems;
    uint32_t uptime = Clock_GetTimeMs() / 1000;
    wifi_ap_record_t ap_info;
    int8_t rssi = 0;
    float data_weight = 0;
    Tracker_Device_t* Tracker_Name = NULL;
    DRINK_Packet_t *DRINK_Packet = NULL;
    ACCESS_Packet_t *ACCESS_Packet = NULL;
    esp_reset_reason_t reason = esp_reset_reason();
    double weight = 0;
    int detect_type = 0;
    uint16_t water_fault_code_send = 0;
    JOBS_Update_Packet_t* JOBS_Update_Packet = NULL;
    // 2. state 객체 생성 ({})
    cJSON *state = NULL;
    // 3. reported 객체 생성 ({})
    cJSON *reported = NULL;
    char buffer[40];
    // 현재 연결된 AP 정보 가져오기 (성공 시 ESP_OK 반환)
    if (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK) 
    {
        ESP_LOGI(TAG, "SSID: %s", ap_info.ssid);
        ESP_LOGI(TAG, "RSSI: %d dBm", ap_info.rssi); // 예: -55 dBm
        rssi = ap_info.rssi;
    } 

    if(data_obj == NULL)
        return data_obj;

    switch(mqtt_packet->cmd)
    {
        case MESSEGE_REGISTRATION:
            // ESP32의 기본 Wi-Fi MAC 주소를 읽어옵니다.
            esp_read_mac(mac_byte, ESP_MAC_WIFI_STA);
            
            // 읽어온 MAC 주소를 콜론 없이 대문자 16진수 문자열로 포맷팅합니다 (예: "28372F9C283C")
            snprintf(dynamicMacStr, sizeof(dynamicMacStr), "%02X%02X%02X%02X%02X%02X",
                    mac_byte[0], mac_byte[1], mac_byte[2], mac_byte[3], mac_byte[4], mac_byte[5]);

            cJSON_AddStringToObject(data_obj, "mac", dynamicMacStr);
            cJSON_AddStringToObject(data_obj, "hw_rev", "r3.1");
            time_t now;
            time(&now); // 1970년 1월 1일 이후 경과된 초(sec)를 'now' 변수에 담음
            if (now < 1600000000) {
                // 아직 SNTP 시간 동기화가 안 된 경우
                // 백엔드 서버가 대신 처리하도록 0을 보내거나 기본값 설정
                cJSON_AddNumberToObject(data_obj, "paired_at", 0);
            } else {
                // 정상 동기화된 경우 현재 시간 전송
                cJSON_AddNumberToObject(data_obj, "paired_at", (double)now);
            }
        break;
        case MESSEGE_BOOT:
            cJSON_AddStringToObject(data_obj, "boot_reason", "power_on");
            cJSON_AddNumberToObject(data_obj, "uptime_sec", uptime);
            
            cJSON_AddStringToObject(data_obj, "power_source", "ADAPTER");
            cJSON_AddNumberToObject(data_obj, "reset_reason", reason);
            cJSON_AddStringToObject(data_obj, "last_shutdown_reason", "unknown");               
        break;
        case MESSEGE_ACCESS:
            Tracker_Name = GetTracker_Id_Name();
            generate_uuid_v4(buffer,sizeof(buffer));
            cJSON_AddStringToObject(data_obj, "access_id", buffer);
            if(Tracker_Name != NULL)
            {
                cJSON_AddStringToObject(data_obj, "source", "tracker");
                cJSON_AddStringToObject(data_obj, "beacon_id", Tracker_Name->Device_ID);
                cJSON_AddNumberToObject(data_obj, "rssi_dbm", Tracker_Name->dev_info.rssi);
            }
            else
            {
                cJSON_AddStringToObject(data_obj, "source", "sensor");
                cJSON_AddStringToObject(data_obj, "beacon_id", "UNKNOWN");
                cJSON_AddNumberToObject(data_obj, "rssi_dbm", 0);
            }
            
// 🔧 수정: 문자열이 아닌 Float(숫자) 타입으로 전달해야 함
            if(mqtt_packet->data != NULL)
            {
                ACCESS_Packet = (ACCESS_Packet_t*)mqtt_packet->data;
                weight = round((double)ACCESS_Packet->start_weight * 100.0) / 100.0;
                detect_type = ACCESS_Packet->detect_flag;
            }   
            cJSON_AddNumberToObject(data_obj, "start_weight", weight);
            cJSON_AddNumberToObject(data_obj, "detect_type", detect_type);
            
        break;
        case MESSEGE_DRINK:
            generate_uuid_v4(buffer,sizeof(buffer));
            cJSON_AddStringToObject(data_obj, "drink_id", buffer);

            if(mqtt_packet->data != NULL)
            {
                DRINK_Packet = (DRINK_Packet_t*)mqtt_packet->data;
                cJSON *access_id_refs = cJSON_CreateArray();
                cJSON *participants = cJSON_CreateArray();
                
                if (DRINK_Packet->Tracker_count == 0)
                {
                    cJSON_AddStringToObject(data_obj, "session_type", "unknown");
                    cJSON_AddItemToObject(data_obj, "access_id_refs", access_id_refs);      
                    cJSON_AddItemToObject(data_obj, "participants", participants);         
                }
                else
                {
                    cJSON_AddStringToObject(data_obj, "session_type", "normal");
                    
                    for (int i = 0; i < DRINK_Packet->Tracker_count; i++)
                    {
                        // 1. access_id_refs 배열에 문자열 추가
                        cJSON_AddItemToArray(access_id_refs, cJSON_CreateString(DRINK_Packet->DRINK_Tracker[i].Device_ID));

                        // 2. 루프가 돌 때마다 새로운 pet 객체를 동적으로 생성 (핵심 수정)
                        cJSON *pet = cJSON_CreateObject();
                        if (pet != NULL)
                        {
                            cJSON_AddStringToObject(pet, "pet_id", DRINK_Packet->DRINK_Tracker[i].Device_ID);
                            cJSON_AddNumberToObject(pet, "duration_sec", DRINK_Packet->DRINK_Tracker[i].duration_sec);
                            cJSON_AddNumberToObject(pet, "rssi", DRINK_Packet->DRINK_Tracker[i].rssi);
                            cJSON_AddItemToArray(participants, pet);
                        }
                    }
                    
                    cJSON_AddItemToObject(data_obj, "access_id_refs", access_id_refs);
                    cJSON_AddItemToObject(data_obj, "participants", participants);
                }
                DRINK_Packet = (DRINK_Packet_t*)mqtt_packet->data;
                // 5. 나머지 숫자 및 선택 필드 추가
                weight = round((double)DRINK_Packet->start_weight * 100.0) / 100.0;
                cJSON_AddNumberToObject(data_obj, "start_weight", weight);
                weight = round((double)DRINK_Packet->end_weight * 100.0) / 100.0;
                cJSON_AddNumberToObject(data_obj, "end_weight", weight);     // Float
                weight = round((double)DRINK_Packet->total_intake_ml * 100.0) / 100.0;
                cJSON_AddNumberToObject(data_obj, "total_intake_ml", weight); // Float
                cJSON_AddNumberToObject(data_obj, "duration_sec", DRINK_Packet->duration_sec);     // Integer
            }
            else
            {
                cJSON *access_id_refs = cJSON_CreateArray();
                cJSON *participants = cJSON_CreateArray();
                
                cJSON_AddStringToObject(data_obj, "session_type", "unknown");
                cJSON_AddItemToObject(data_obj, "access_id_refs", access_id_refs);      
                cJSON_AddItemToObject(data_obj, "participants", participants);         

                cJSON_AddNumberToObject(data_obj, "start_weight", 0);   // Float
                cJSON_AddNumberToObject(data_obj, "end_weight", 0);     // Float
                cJSON_AddNumberToObject(data_obj, "total_intake_ml", 0); // Float
                cJSON_AddNumberToObject(data_obj, "duration_sec", 0);     // Integer                
            }
            
            // 선택 필드 (조건에 따라 추가 안 해도 됨)
            cJSON_AddStringToObject(data_obj, "alert_type", "NONE");
        break;
        case MESSEGE_DIAGNOSTICS:
            // 1. 공통 스칼라 필드 추가
            if(mqtt_packet->data != NULL)
                memcpy(&water_fault_code_send,mqtt_packet->data,sizeof(water_fault_code_send));
            cJSON_AddNumberToObject(data_obj, "uptime_sec", uptime);
            cJSON_AddNumberToObject(data_obj, "reset_reason", reason);
            cJSON_AddNumberToObject(data_obj, "rssi_dbm", rssi);

            // 2. subsystems 맵 생성 (W-100 규격 8종 키)
            subsystems = cJSON_CreateObject();

            // 각 서브시스템 상태 판정 (에러 발생 시 "fault", 정상 시 "ok")
            if(water_fault_code_buf & (WATER_LOW_FAULT | WATER_EMPTY_FAULT))
            {
                cJSON_AddStringToObject(subsystems, "water_supply","fault");           
            }
            else
            {
                cJSON_AddStringToObject(subsystems, "water_supply","ok");
            }
            if(water_fault_code_buf & (WATER_BOWL_DETACHED_FAULT | WATER_LOADCELL_ERR))
            {
                cJSON_AddStringToObject(subsystems, "loadcell","fault");
            }
            else
            {
                cJSON_AddStringToObject(subsystems, "loadcell","ok");
            }
            if(water_fault_code_buf & WATER_PUMP_ERR)
            {
                    cJSON_AddStringToObject(subsystems, "motor.pump","fault");
            }
            else
            {
                    cJSON_AddStringToObject(subsystems, "motor.pump","ok");
            }
            cJSON_AddStringToObject(subsystems, "ir", "ok");
            cJSON_AddStringToObject(subsystems, "ble", "ok");
            cJSON_AddStringToObject(subsystems, "uv", "ok");

            if(water_fault_code_buf & WATER_FILTER_WATER_EX)
            {
                    cJSON_AddStringToObject(subsystems, "filter.water","degraded");
            }
            else
            {
                cJSON_AddStringToObject(subsystems, "filter.water","ok");
            }
            if(water_fault_code_buf & WATER_FILTER_DEBRIS_EX)
            {
                cJSON_AddStringToObject(subsystems, "filter.debris","degraded");
            }
            else
            {
                cJSON_AddStringToObject(subsystems, "filter.debris","ok");
            }
            
            cJSON_AddItemToObject(data_obj, "subsystems", subsystems);

            // 3. fault_code 및 alert_level 매핑 (우선순위에 따라 분기)
            if (water_fault_code_send & WATER_EMPTY_FAULT) {
                cJSON_AddStringToObject(data_obj, "alert_level", "critical");
                cJSON_AddStringToObject(data_obj, "fault_code", "WATER_EMPTY");
                cJSON_AddStringToObject(data_obj, "affected_subsystem", "water_supply");
            } 
            else if (water_fault_code_send & WATER_BOWL_DETACHED_FAULT) {
                cJSON_AddStringToObject(data_obj, "alert_level", "critical");
                cJSON_AddStringToObject(data_obj, "fault_code", "BOWL_DETACHED");
                cJSON_AddStringToObject(data_obj, "affected_subsystem", "loadcell");
            }
            else if (water_fault_code_send & WATER_LOW_FAULT) {
                cJSON_AddStringToObject(data_obj, "alert_level", "normal");
                cJSON_AddStringToObject(data_obj, "fault_code", "WATER_LOW");
                cJSON_AddStringToObject(data_obj, "affected_subsystem", "water_supply");
            }
            else if (water_fault_code_send & WATER_PUMP_ERR) {
                cJSON_AddStringToObject(data_obj, "alert_level", "critical");
                cJSON_AddStringToObject(data_obj, "fault_code", "PUMP_ERR");
                cJSON_AddStringToObject(data_obj, "affected_subsystem", "motor.pump");
            }
            else if (water_fault_code_send & WATER_FILTER_WATER_EX) {
                cJSON_AddStringToObject(data_obj, "alert_level", "normal");
                cJSON_AddStringToObject(data_obj, "fault_code", "FILTER_WATER_EXPIRED");
                cJSON_AddStringToObject(data_obj, "affected_subsystem", "filter.water");
            }
            else if (water_fault_code_send & WATER_FILTER_DEBRIS_EX) {
                cJSON_AddStringToObject(data_obj, "alert_level", "normal");
                cJSON_AddStringToObject(data_obj, "fault_code", "FILTER_DEBRIS_EXPIRED");
                cJSON_AddStringToObject(data_obj, "affected_subsystem", "filter.debris");
            }

            // context 객체
            cJSON *context = cJSON_CreateObject();
            cJSON_AddItemToObject(data_obj, "context", context);
        break;
        case MESSEGE_HEALTH:


            cJSON_AddNumberToObject(data_obj, "uptime_sec", uptime);
            cJSON_AddNumberToObject(data_obj, "reset_reason", reason);
            cJSON_AddNumberToObject(data_obj, "rssi_dbm", rssi);
            subsystems = cJSON_CreateObject();
         // 각 서브시스템 상태 판정 (에러 발생 시 "fault", 정상 시 "ok")
            if(water_fault_code_buf & (WATER_LOW_FAULT | WATER_EMPTY_FAULT))
            {
                cJSON_AddStringToObject(subsystems, "water_supply","fault");           
            }
            else
            {
                cJSON_AddStringToObject(subsystems, "water_supply","ok");
            }
            if(water_fault_code_buf & (WATER_BOWL_DETACHED_FAULT | WATER_LOADCELL_ERR))
            {
                cJSON_AddStringToObject(subsystems, "loadcell","fault");
            }
            else
            {
                cJSON_AddStringToObject(subsystems, "loadcell","ok");
            }
            if(water_fault_code_buf & WATER_PUMP_ERR)
            {
                    cJSON_AddStringToObject(subsystems, "motor.pump","fault");
            }
            else
            {
                    cJSON_AddStringToObject(subsystems, "motor.pump","ok");
            }
            cJSON_AddStringToObject(subsystems, "ir", "ok");
            cJSON_AddStringToObject(subsystems, "ble", "ok");
            cJSON_AddStringToObject(subsystems, "uv", "ok");

            if(water_fault_code_buf & WATER_FILTER_WATER_EX)
            {
                    cJSON_AddStringToObject(subsystems, "filter.water","degraded");
            }
            else
            {
                cJSON_AddStringToObject(subsystems, "filter.water","ok");
            }
            if(water_fault_code_buf & WATER_FILTER_DEBRIS_EX)
            {
                cJSON_AddStringToObject(subsystems, "filter.debris","degraded");
            }
            else
            {
                cJSON_AddStringToObject(subsystems, "filter.debris","ok");
            }

            cJSON_AddItemToObject(data_obj, "subsystems", subsystems);

            // 🔧 필수 추가: W-100 헬스 측정 데이터 항목 (§2.6 참조)
            cJSON_AddStringToObject(data_obj, "power_source", "ADAPTER");
            uint8_t water_level = 0;
            if (water_fault_code_send & WATER_EMPTY_FAULT) {
                water_level = 2;
            } else if (water_fault_code_send & WATER_LOW_FAULT) {
                water_level = 1;
            }      
            app_config_t* app_config = get_app_config();      
            cJSON_AddNumberToObject(data_obj, "water_level", water_level);                // 0:충분, 1:부족, 2:없음
            cJSON_AddNumberToObject(data_obj, "pump_status", 0);                // 0:정상, 1:결착불량/이물질

            uint32_t* motor_time = get_motor_time();
            uint32_t* filter_time = get_filter_time();
            #define SECONDS_IN_DAYS    (24UL * 60UL * 60UL)

            // 총 수명 (초 단위)
            uint32_t total_life_sec = app_config->moter_life_days * SECONDS_IN_DAYS;
            uint32_t used_sec = *motor_time;

            uint8_t life_pct = 0;

            if (total_life_sec > 0)
            {
                if (used_sec >= total_life_sec)
                {
                    life_pct = 100; // 사용 시간이 수명을 넘어서면 0%
                }
                else
                {
                    // 잔여 비율 계산: ((총수명 - 사용시간) * 100) / 총수명
                    life_pct = (uint8_t)(((total_life_sec - used_sec) * 100UL) / total_life_sec);
                }
            }
            cJSON_AddNumberToObject(data_obj, "water_filter_life_pct", life_pct);     // 정수 필터 잔여수명 (%)

            used_sec = *filter_time;

            if (total_life_sec > 0)
            {
                if (used_sec >= total_life_sec)
                {
                    life_pct = 100; // 사용 시간이 수명을 넘어서면 0%
                }
                else
                {
                    // 잔여 비율 계산: ((총수명 - 사용시간) * 100) / 총수명
                    life_pct = (uint8_t)(((total_life_sec - used_sec) * 100UL) / total_life_sec);
                }
            }
            cJSON_AddNumberToObject(data_obj, "debris_filter_life_pct", life_pct);    // 이물질 필터 잔여수명 (%)
            cJSON_AddNumberToObject(data_obj, "uv_status", 0);                  // 0:미소독, 1:소독중, 2:일시중지
            cJSON_AddNumberToObject(data_obj, "current_mode", app_config->op_mode);               // 0:급수, 1:정지, 2:스마트

        break;
        case AWS_MESSEGE_SHADOW_UPDATE:
            cJSON_Delete(data_obj);
            if (mqtt_packet->data == NULL) {
                return NULL;
            }

            // 2. 문자열을 파싱해서 새로 할당
            data_obj = cJSON_Parse((const char *)mqtt_packet->data);
            if (data_obj == NULL) {
                ESP_LOGE(TAG, "JSON 파싱 실패");
                return NULL;
            }
        break;
        case AWS_MESSEGE_JOBS_UPDATE:
            // 1. 최상위 status 필드 추가 ("IN_PROGRESS", "SUCCEEDED", "FAILED" 등)
            if(mqtt_packet->data == NULL)
            {
                cJSON_Delete(data_obj);
                return NULL;
            }
                
            JOBS_Update_Packet = (JOBS_Update_Packet_t*)mqtt_packet->data;            
            cJSON_AddStringToObject(data_obj, "status", JOBS_Update_Packet->status);

            // 2. statusDetails 객체 생성 ({})
            cJSON *status_details = cJSON_CreateObject();
            if (status_details == NULL) {
                cJSON_Delete(data_obj);
                return NULL;
            }

            // 3. statusDetails 내부 필드 추가 (step, error)
            // step: "downloading", "verifying", "installing", "validating", "completed"
            if(JOBS_Update_Packet->step[0] != 0)
                cJSON_AddStringToObject(status_details, "step",JOBS_Update_Packet->step);

            // error: "LOW_RSSI", "DOWNLOAD_FAILED", "CHECKSUM_MISMATCH" 등 (실패 시에만 전달)
            if(JOBS_Update_Packet->error[0] != 0)
                cJSON_AddStringToObject(status_details, "error", JOBS_Update_Packet->error);

            // 4. 계층 구조 결합: statusDetails -> root(data_obj)
            cJSON_AddItemToObject(data_obj, "statusDetails", status_details);        
        break;

        case AWS_MESSEGE_SHADOW_GET:

 
        break;
        case AWS_MESSEGE_JOBS_GET:

 
        break;
        default:
        cJSON_Delete(data_obj);
        return NULL;
    }


    return data_obj;
}

// -------------------------------------------------------------
// T-100 전용 subsystems cJSON 객체 생성 함수
// -------------------------------------------------------------
cJSON* create_t100_subsystems_json(fault_code fault)
{
    cJSON *subsystems = cJSON_CreateObject();
    
    // fault_code 비트필드 상태에 따라 "ok" / "fault" 매핑
    cJSON_AddStringToObject(subsystems, "power",   (fault.bit.Bat_Status > 1) ? "fault" : "ok");
    cJSON_AddStringToObject(subsystems, "imu",     (fault.bit.IMU_Err)       ? "fault" : "ok");
    cJSON_AddStringToObject(subsystems, "ble",     (fault.bit.BLE_Err)       ? "fault" : "ok");
    cJSON_AddStringToObject(subsystems, "storage", (fault.bit.storage)       ? "fault" : "ok");

    return subsystems;
}
static cJSON* Get_cJSON_Data_for_Tracker(messege_tx_mqtt_cmd_e cmd, tracker_mqtt_packet_t* tracker_mqtt_packet)
{
    cJSON *data_obj = cJSON_CreateObject();
    Motion_Packet_t* packet = &tracker_mqtt_packet->packet;
    const uint8_t * points;
    char dynamicMacStr[30]; // 12자리 MAC 문자열 + 널 종료 문자(\0)
    cJSON *subsystems;
    client_info_t* client = NULL;
    if(tracker_mqtt_packet != NULL)
        client = get_conn_client_by_mac(tracker_mqtt_packet->mac);
    if(data_obj == NULL)
        return data_obj;
    char buffer[40];
    switch(cmd)
    {
        case TRACKER_MESSEGE_ACTIVITY:
            generate_uuid_v4(buffer,sizeof(buffer));
            snprintf(dynamicMacStr, sizeof(dynamicMacStr), "PALLO_%02X%02X%02X%02X%02X%02X",
            tracker_mqtt_packet->mac[0], tracker_mqtt_packet->mac[1], tracker_mqtt_packet->mac[2],
             tracker_mqtt_packet->mac[3], tracker_mqtt_packet->mac[4], tracker_mqtt_packet->mac[5]);
            cJSON_AddStringToObject(data_obj, "tracker_id", dynamicMacStr); // 예: "TRACKER_AABBCCDDEEFF"        
            cJSON_AddStringToObject(data_obj, "activity_id", buffer);
            cJSON_AddNumberToObject(data_obj, "seq_num", packet->motion_data.seq);
            cJSON_AddNumberToObject(data_obj, "total_points", tracker_mqtt_packet->total_points);            
            cJSON_AddNumberToObject(data_obj, "send_points", tracker_mqtt_packet->send_points);
            cJSON_AddNumberToObject(data_obj, "non_save_points", tracker_mqtt_packet->non_save_points);
            
            // 4. points 배열 추가 (uint16_t 그대로 추가, 비트 언패킹은 백엔드가 수행)
            cJSON *points_array = cJSON_CreateArray();

            points = (const uint8_t *)tracker_mqtt_packet->data;

            for (int i = 0; i < tracker_mqtt_packet->data_len; i++) {
                cJSON_AddItemToArray(points_array, cJSON_CreateNumber(points[i]));
            }
            cJSON_AddItemToObject(data_obj, "points", points_array);
            cJSON_AddNumberToObject(data_obj, "battery_pct", client->health_res.health_data_res.Bat_Level);

        break;
        case TRACKER_MESSEGE_DIAGNOSTICS:
        {
            // 1. 트래커 필수 확장 필드 (T-100 문서 §3)
            cJSON_AddNumberToObject(data_obj, "seq_num", 1);

            // 2. 공통 스칼라 필드 (04-diagnostics-and-health §2.2)
            cJSON_AddNumberToObject(data_obj, "uptime_sec", packet->health_data_res.uptime_sec);
            cJSON_AddNumberToObject(data_obj, "reset_reason", packet->health_data_res.fault_flag.bit.reset_reason);
            cJSON_AddNumberToObject(data_obj, "rssi_dbm", packet->health_data_res.target_rssi);

            // 3. T-100 서브시스템 상태 스냅샷 (§7 명세)
            subsystems = create_t100_subsystems_json(packet->health_data_res.fault_flag);

            cJSON_AddItemToObject(data_obj, "subsystems", subsystems);

            // 4. 진단 전용 정보 (§3.3 & §6 명세)
            cJSON_AddStringToObject(data_obj, "mode", "operational"); // operational / qc / obd
            
            // fault_flag 비트에 따른 fault_code & alert_level 매핑 예시
            if (packet->health_data_res.fault_flag.bit.IMU_Err) {
                cJSON_AddStringToObject(data_obj, "alert_level", "normal");
                cJSON_AddStringToObject(data_obj, "fault_code", "IMU_ERR");
                cJSON_AddStringToObject(data_obj, "affected_subsystem", "imu");
            } else if (packet->health_data_res.fault_flag.bit.BLE_Err) {
                cJSON_AddStringToObject(data_obj, "alert_level", "normal");
                cJSON_AddStringToObject(data_obj, "fault_code", "BLE_ERR");
                cJSON_AddStringToObject(data_obj, "affected_subsystem", "ble");
            } else if (packet->health_data_res.fault_flag.bit.storage) {
                cJSON_AddStringToObject(data_obj, "alert_level", "normal");
                cJSON_AddStringToObject(data_obj, "fault_code", "STORAGE_ERR");
                cJSON_AddStringToObject(data_obj, "affected_subsystem", "storage");
            } else if (packet->health_data_res.fault_flag.bit.Bat_Status == 2) {
                cJSON_AddStringToObject(data_obj, "alert_level", "normal");
                cJSON_AddStringToObject(data_obj, "fault_code", "BATTERY_LOW");
                cJSON_AddStringToObject(data_obj, "affected_subsystem", "power");
            } else if (packet) {
                cJSON_AddStringToObject(data_obj, "alert_level", "critical");
                cJSON_AddStringToObject(data_obj, "fault_code", "BATTERY_CRITICAL");
                cJSON_AddStringToObject(data_obj, "affected_subsystem", "power");
            }

            // 5. Context 객체 (필요 시 진단 보조 데이터)
            cJSON *context = cJSON_CreateObject();
            cJSON_AddNumberToObject(context, "raw_fault_byte", packet->health_data_res.fault_flag.byte);
            cJSON_AddItemToObject(data_obj, "context", context);
            break;
        }

        case TRACKER_MESSEGE_HEALTH:
        {
            // 1. 트래커 필수 확장 필드 (T-100 문서 §3)
            cJSON_AddNumberToObject(data_obj, "seq_num", 2);

            // 2. 공통 스칼라 필드 (04-diagnostics-and-health §1.2)
            cJSON_AddNumberToObject(data_obj, "uptime_sec", packet->health_data_res.uptime_sec);
            cJSON_AddNumberToObject(data_obj, "reset_reason", packet->health_data_res.fault_flag.bit.reset_reason);
            cJSON_AddNumberToObject(data_obj, "rssi_dbm", packet->health_data_res.target_rssi);

            // 3. T-100 서브시스템 상태 스냅샷 (§7 명세)
            // 3. T-100 서브시스템 상태 스냅샷 (§7 명세)
            subsystems = create_t100_subsystems_json(packet->health_data_res.fault_flag);
                
            cJSON_AddItemToObject(data_obj, "subsystems", subsystems);

            // 4. T-100 전용 헬스 필드 (T-100 §3.4 명세)
            cJSON_AddNumberToObject(data_obj, "battery_pct", packet->health_data_res.Bat_Level);
            cJSON_AddNumberToObject(data_obj, "led_color", packet->button_event_t.color);
            // fw_version 포맷팅 ("v1.0.4")
            char fw_str[16];
            snprintf(fw_str, sizeof(fw_str), "v%u.%u.%u", 
                     packet->health_data_res.major, 
                     packet->health_data_res.minor, 
                     packet->health_data_res.patch);
            cJSON_AddStringToObject(data_obj, "fw_version", fw_str);

            // 게이트웨이가 측정해 준 BLE RSSI (옵션 필드)
            cJSON_AddNumberToObject(data_obj, "gateway_rssi_dbm", packet->health_data_res.target_rssi);
            break;
        }
 
        case TRACKER_MESSEGE_BUTTON:
        {
            cJSON_AddNumberToObject(data_obj, "press_type", packet->button_event_t.press_type);
            cJSON_AddNumberToObject(data_obj, "led_color", packet->button_event_t.color);
            break;
        }

        default:
        cJSON_Delete(data_obj);
        return NULL;
    }


    return data_obj;
}

#include "jobs_mqtt.h"

void Send_cJSON_Messege(mqtt_packet_t* mqtt_packet)
{
    cJSON* root = NULL;

    uint8_t mac_byte[6];
    char dynamicMacStr[13]; // 12자리 MAC 문자열 + 널 종료 문자(\0)
    JOBS_Update_Packet_t* JOBS_Update_Packet = NULL;
    // ESP32의 기본 Wi-Fi MAC 주소를 읽어옵니다.
    esp_read_mac(mac_byte, ESP_MAC_WIFI_STA);

    // 읽어온 MAC 주소를 콜론 없이 대문자 16진수 문자열로 포맷팅합니다 (예: "28372F9C283C")
    snprintf(dynamicMacStr, sizeof(dynamicMacStr), "%02X%02X%02X%02X%02X%02X",
            mac_byte[0], mac_byte[1], mac_byte[2], mac_byte[3], mac_byte[4], mac_byte[5]);

// 1. AWS 예약 기능용 메시지 처리 (Header 감싸지 않음)
    if (mqtt_packet->cmd == AWS_MESSEGE_JOBS_UPDATE)
    {
        if(mqtt_packet->data == NULL)
            return;
        JOBS_Update_Packet = (JOBS_Update_Packet_t*)mqtt_packet->data;
        root = Get_cJSON_Data(mqtt_packet);
        if (root == NULL) 
        {
             ESP_LOGI(TAG,"Header = %d" , mqtt_packet->cmd);
             return;
        }
    }
    else if (mqtt_packet->cmd >= AWS_MESSEGE_SHADOW_UPDATE) 
    {
        // Get_cJSON_Data()가 반환하는 JSON 객체를 그대로 root로 사용!
        root = Get_cJSON_Data(mqtt_packet);
        if (root == NULL) 
        {
             ESP_LOGI(TAG,"Header = %d" , mqtt_packet->cmd);
             return;
        }
    } 
    else 
    {
        root = Get_cJSON_Header(mqtt_packet->cmd,NULL);
        if (root == NULL) 
        {
             ESP_LOGI(TAG,"Header = %d" , mqtt_packet->cmd);
             return;
        }
        

        cJSON* data = Get_cJSON_Data(mqtt_packet);
        if (data == NULL) {
            ESP_LOGI(TAG,"data = %d" , mqtt_packet->cmd);
            cJSON_Delete(root);
            return;
        }
        cJSON_AddItemToObject(root, "data", data);
    }

    /* 공백 없이 압축된 JSON 문자열 생성 */
    char *payloadBuf = cJSON_PrintUnformatted(root);
    
    if (payloadBuf != NULL) 
    {
                        // 💡 토픽도 registration에 맞게 수정하실 수 있도록 남겨두었습니다.
        char pub_topic[160];
        const char * pubTopic = pub_topic; 
        switch(mqtt_packet->cmd)
        {
            case MESSEGE_REGISTRATION:
                snprintf(pub_topic,sizeof(pub_topic),SERVER_TX_TOPIC_REGISTRATION,dynamicMacStr);
            break;
            case MESSEGE_BOOT:
                snprintf(pub_topic,sizeof(pub_topic),SERVER_TX_TOPIC_BOOT,dynamicMacStr);
            break;
            case MESSEGE_ACCESS:
                snprintf(pub_topic,sizeof(pub_topic),SERVER_TX_TOPIC_ACCESS,dynamicMacStr);
            break;
            case MESSEGE_DRINK:
                snprintf(pub_topic,sizeof(pub_topic),SERVER_TX_TOPIC_DRINK,dynamicMacStr);
            break;
            case MESSEGE_DIAGNOSTICS:
                snprintf(pub_topic,sizeof(pub_topic),SERVER_TX_TOPIC_DIAGNOSTICS,dynamicMacStr);
            break;
            case MESSEGE_HEALTH:
                snprintf(pub_topic,sizeof(pub_topic),SERVER_TX_TOPIC_HEALTH,dynamicMacStr);
            break;

            case AWS_MESSEGE_SHADOW_UPDATE:
                snprintf(pub_topic,sizeof(pub_topic),AWS_TX_TOPIC_SHADOW_UPDATE,dynamicMacStr);
            break;
            case AWS_MESSEGE_SHADOW_GET:
                snprintf(pub_topic,sizeof(pub_topic),AWS_TX_TOPIC_SHADOW_GET,dynamicMacStr);
            break;            
            case AWS_MESSEGE_JOBS_GET:
                snprintf(pub_topic,sizeof(pub_topic),AWS_TX_TOPIC_JOBS_GET,dynamicMacStr);
            break;
            case AWS_MESSEGE_JOBS_UPDATE:
                snprintf(pub_topic,sizeof(pub_topic),AWS_TX_TOPIC_JOBS_UPDATE,dynamicMacStr, JOBS_Update_Packet->jobId);
            break;            
            
            default:
                pubTopic = NULL;
                ESP_LOGW(TAG, "Unknown command input: %d", mqtt_packet->cmd);
            break;
        }                          
        if(pubTopic != NULL)
        {
            ESP_LOGI(TAG, "send topic %s", pubTopic);
            /* 데이터 송신 (Publish) */
            bool pubStatus = PublishToTopic( pubTopic, strlen( pubTopic ), payloadBuf, strlen( payloadBuf ) );
            
            if( pubStatus == true )
            {
                ESP_LOGI(TAG,"퍼블리시 성공! [전송 카운트: %d]", 1);
                ESP_LOGI(TAG,"보낸 페이로드: %s", payloadBuf );
            }
        }
        cJSON_free(payloadBuf);
    }
    else
    {
        ESP_LOGE(TAG, "Failed to print unformatted JSON");
    }
    cJSON_Delete(root);
}



void Send_cJSON_Messege_for_tracker(tracker_mqtt_packet_t* tracker_mqtt_packet)
{
    messege_tx_mqtt_cmd_e cmd = tracker_mqtt_packet->cmd;

    cJSON* root = Get_cJSON_Header(cmd, tracker_mqtt_packet);
    if(root == NULL)
        return;

    cJSON* data = Get_cJSON_Data_for_Tracker(cmd,tracker_mqtt_packet);
    if(data == NULL)
    {
        cJSON_Delete(root);
        return;
    }

    cJSON_AddItemToObject(root, "data", data);

    char dynamicMacStr[13]; // 12자리 MAC 문자열 + 널 종료 문자(\0)
    // 읽어온 MAC 주소를 콜론 없이 대문자 16진수 문자열로 포맷팅합니다 (예: "28372F9C283C")
    snprintf(dynamicMacStr, sizeof(dynamicMacStr), "%02X%02X%02X%02X%02X%02X",
            tracker_mqtt_packet->mac[0], tracker_mqtt_packet->mac[1], tracker_mqtt_packet->mac[2],
             tracker_mqtt_packet->mac[3], tracker_mqtt_packet->mac[4], tracker_mqtt_packet->mac[5]);


    /* 공백 없이 압축된 JSON 문자열 생성 */
    char *payloadBuf = cJSON_PrintUnformatted(root);
    
    if (payloadBuf != NULL) 
    {
                        // 💡 토픽도 registration에 맞게 수정하실 수 있도록 남겨두었습니다.
        char pub_topic[100];
        const char * pubTopic = pub_topic; 
        switch(cmd)
        {
            case TRACKER_MESSEGE_ACTIVITY:
                snprintf(pub_topic,sizeof(pub_topic),TRACKER_TX_TOPIC_ACTIVITY,dynamicMacStr);
            break;
            case TRACKER_MESSEGE_DIAGNOSTICS:
                snprintf(pub_topic,sizeof(pub_topic),TRACKER_TX_TOPIC_DIAGNOSTICS,dynamicMacStr);
            break;            
            case TRACKER_MESSEGE_HEALTH:
                snprintf(pub_topic,sizeof(pub_topic),TRACKER_TX_TOPIC_HEALTH,dynamicMacStr);
            break;
            case TRACKER_MESSEGE_BUTTON:
                snprintf(pub_topic,sizeof(pub_topic),TRACKER_TX_TOPIC_BUTTON,dynamicMacStr);
            break;
            default:
                pubTopic = NULL;
                ESP_LOGW(TAG, "Unknown command input: %d", cmd);
            break;
        }                          
        if(pubTopic != NULL)
        {
            /* 데이터 송신 (Publish) */
            bool pubStatus = PublishToTopic( pubTopic, strlen( pubTopic ), payloadBuf, strlen( payloadBuf ) );
            
            if( pubStatus == true )
            {
                ESP_LOGI(TAG,"퍼블리시 성공! [전송 카운트: %d]", 1);
                ESP_LOGI(TAG,"보낸 페이로드: %s", payloadBuf );
            }
        }
        cJSON_free(payloadBuf);
    }
    else
    {
        ESP_LOGE(TAG, "Failed to print unformatted JSON");
    }
    cJSON_Delete(root);
}



