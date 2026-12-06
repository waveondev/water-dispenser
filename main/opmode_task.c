#include "opmode_task.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "app_config_flash.h"

#include "app_moter.h"
#include "app_TOF.h"
#include "app_led.h"
#include "app_HX711.h"
#include "ble_tracker_id.h"
#include "debug_cli.h"
#include <math.h>
#include "aws_iot_task.h"
#include "shadow_mqtt.h"
static QueueHandle_t opModeQueue = NULL;
#include "esp_timer.h"  // 👈 이 줄을 추가해 주세요!
static const char* TAG = __FILE__;
#define OPMODE_TASK_STACK_SIZE (configMINIMAL_STACK_SIZE * 2)
static uint32_t current_opmode = OP_MODE_NORMAL;
static esp_timer_handle_t opmode_timer = NULL;
static int Motor_Speed = 100;
#ifndef max
#define max(a, b) (((a) > (b)) ? (a) : (b))
#endif
// 1초 뒤 타이머가 만료되면 실행될 콜백 함수
#define SEC_TO_US(sec) ((uint64_t)(sec) * 1000000ULL)
#define MIN_TO_US(min) ((uint64_t)(min) * 60ULL * 1000000ULL)
static void opmode_timer_callback(void* arg)
{
    //ESP_LOGI(TAG, "3초 동안 추가 입력이 없어 현재 모드로 확정합니다: %d", current_opmode);
    app_nvs_save_set();

     //   water_fault_enable(WATER_MODECHANGE);
    //water_fault_disable(WATER_MODECHANGE);
    // TODO: 여기에 모드가 최종 확정되었을 때 실행할 동작(예: 화면 갱신, 실제 하드웨어 제어 등)을 넣으세요.
}
void Night_Mode(bool state)
{
    if(state == true)
    {
        LED_Bright_Set(true,0);  
    }
    else 
    {
        LED_Bright_Set(false, 255);  
    }
}
void Opmode_test_mode(void)
{
    current_opmode = OP_MODE_TEST;
}
void set_motor_speed(int* speed)
{
    if(speed != NULL)
    {
        Motor_Speed = *speed;
        if(Motor_Speed > 100)
            Motor_Speed = 100;
        if(Motor_Speed < 0)
            Motor_Speed = 0;
    }
    else
    {
        switch(current_opmode)
        {
            // 타 모드는 기본 구조 유지
            case OP_MODE_NORMAL:
                Motor_Speed = 100;
            break;
            case OP_MODE_SLEEP:
                Motor_Speed = 0;
            break;
        }
    }


}
void Opmode_Set(uint32_t* mode)
{
    app_config_t* app_config = get_app_config();

    if(mode != NULL)
    {
        current_opmode = *mode?OP_MODE_SLEEP:OP_MODE_NORMAL;
    }
    else
    {
        if(current_opmode != OP_MODE_NORMAL)
            current_opmode = OP_MODE_NORMAL;
        else
            current_opmode = OP_MODE_SLEEP;
        shadow_mqtt_send(CURRUNT_MODE,&current_opmode,true);
    }
    water_empty_count_clear();
    water_low_count_clear();
    led_bit_disable(WATER_EMPTY_BIT);
    water_fault_disable(WATER_EMPTY_FAULT);
    led_bit_disable(WATER_LOW_BIT);
    water_fault_disable(WATER_LOW_FAULT);

    set_motor_speed(NULL);

    if(app_config->op_mode != current_opmode)
    {
        app_config->op_mode = current_opmode;

        // 2. 타이머가 처음 호출된 거라면 타이머를 생성
        if (opmode_timer == NULL) {
            const esp_timer_create_args_t timer_args = {
                .callback = &opmode_timer_callback,
                .name = "opmode_delay_timer"
            };
            esp_timer_create(&timer_args, &opmode_timer);
        }
        else {
            // 💡 이미 타이머가 존재한다는 뜻은, 이전에 버튼을 누른 적이 있다는 것!
            // 즉, 1초 이내에 다시 들어왔을 확률이 높으므로 기존 타이머를 멈춤.
            esp_timer_stop(opmode_timer);
        }
    // 4. 타이머를 1초(1,000,000 마이크로초)로 다시 시작
        esp_timer_start_once(opmode_timer, 5000000);

        ESP_LOGI(TAG, "모드 변경됨 -> %d (10초 타이머 시작/리셋)", current_opmode);
    }

}


static smart_state_t smart_state = SMART_IDLE;
smart_state_t Time_ratio_state(void)
{
    return smart_state;
}

#if 1

static esp_timer_handle_t tracker_access_timer = NULL;
static esp_timer_handle_t ir_access_timer = NULL;
static esp_timer_handle_t none_access_timer = NULL;
static esp_timer_handle_t Ontime_timer = NULL;
static int send_flag = 0;
static ACCESS_Packet_t ACCESS_Packet = {0};
static float start_weight = 0;
static void tracker_access_callback(void* arg)
{
    send_flag = true;
    ACCESS_Packet.detect_flag = TRACKER_ACCESS;
    ACCESS_Packet.start_weight = (int)start_weight;
    mqtt_queue_send(MESSEGE_ACCESS,&ACCESS_Packet,sizeof(ACCESS_Packet));
}
static void ir_access_callback(void* arg)
{
    send_flag = true;
    ACCESS_Packet.detect_flag = IR_ACCESS;
    ACCESS_Packet.start_weight = (int)start_weight;
    mqtt_queue_send(MESSEGE_ACCESS,&ACCESS_Packet,sizeof(ACCESS_Packet));
}
static void none_access_callback(void* arg)
{
    ACCESS_Packet.detect_flag = 0;
    ACCESS_Packet.start_weight = 0;
    mqtt_queue_send(MESSEGE_ACCESS,&ACCESS_Packet,sizeof(ACCESS_Packet));
}
static uint32_t Ontime_value = 0;
static void Ontime_callback(void* arg)
{   
        ontime_nvs_save_set();
}

void access_timer_Set(bool state, esp_timer_handle_t timer)
{
 
    if (esp_timer_is_active(timer)) {
        esp_timer_stop(timer);
    } 
    if(state)
    {
        esp_timer_start_once(timer, (SEC_TO_US(5)));
        ESP_LOGI(TAG, "access set"); 
    }
}

void Smart_Water(void)
{
    static uint32_t smart_timer_target = 0; // 각 상태별 마감 시한 틱 저장

    uint8_t splash_count = 0;
    static int sensor_detected_buf = 0;
    int sensor_detected = VL53L0X_Detect(false);
    uint32_t current_tick = xTaskGetTickCount();
    static uint32_t drink_start_tick = 0;          
    uint32_t drink_end_tick = 0;          
    app_config_t* app_config = get_app_config();
    DRINK_Packet_t DRINK_Packet = {0};
       // ESP_LOGI("TAG" ,"sensor_detected - %d\r\n", sensor_detected);
    // =========================================================================
    // 💡 1. 센서 상태 변경 감지
    // =========================================================================
    if(sensor_detected != sensor_detected_buf)
    {
        uint32_t changed_bits = sensor_detected ^ sensor_detected_buf;
        sensor_detected_buf = sensor_detected;

    // 1) TRACKER 상태 변화 처리 (상태가 실제로 변경되었을 때만 타이머 조작)
        if (changed_bits & TRACKER_ACCESS)
        {
            bool is_active = (sensor_detected & TRACKER_ACCESS) != 0;
            access_timer_Set(is_active, tracker_access_timer);
            if (is_active) ESP_LOGI(TAG, "access tracker");
        }
        // 2) IR 상태 변화 처리
        if (changed_bits & IR_ACCESS)
        {
            bool is_active = (sensor_detected & IR_ACCESS) != 0;
            access_timer_Set(is_active, ir_access_timer);
            if (is_active) ESP_LOGI(TAG, "access ir");
        }
        // 3) 센서 미감지(NONE) 타이머 제어
        if (sensor_detected == 0)
        {
            if (send_flag)
            {
                send_flag = false;
                access_timer_Set(false, tracker_access_timer);  
                access_timer_Set(false, ir_access_timer);  
                access_timer_Set(true, none_access_timer);
                ESP_LOGI(TAG, "access none");
            }
        }
        else 
        {
            access_timer_Set(false, none_access_timer);     
        }
    }


    // =========================================================================
    // 메인 음수 제어 상태 머신 (기존 동작 유지)
    // =========================================================================
    switch (smart_state)
    {
        case SMART_IDLE:
        if (sensor_detected & (1<<0)) 
        {
            splash_count = 0;
            water_fault_disable(WATER_SPLASHING_FAULT);
            Tracker_session_reset();  // 이전 세션의 트래커 시간이 이번 drink에 섞이지 않도록
            // 💡 1. 센서 감지 즉시 시작 무게 저장
            start_weight = loadcell_data_get();
            smart_timer_target = current_tick + ((app_config->EFFECTIVE_DWELL_TIME*1000) / portTICK_PERIOD_MS);
            smart_state = SMART_RUN_VERIFY;
            ESP_LOGI(TAG, "음수 시작 Verifying 5s... start_weight = %.2fg", start_weight);
        }
        break;

    case SMART_RUN_VERIFY:
        // 5초가 가기 전에 센서가 끊기면 칼같이 끄고 대기 상태로 복귀
        if (!(sensor_detected & IR_ACCESS))
        {
            smart_state = SMART_IDLE;
            ESP_LOGI(TAG, "SMART: Sensor lost before 5s. Motor STOPPED.");
            break;
        }

        // 💡 2. [실시간 튐 감지] 현재 로드셀 무게 읽기
        float current_w = loadcell_data_get();

        // 💡 시작 무게(또는 직전 데이터)와 비교해 급격하게 50g 이상 위아래로 튀었는지 검사
        if (current_w > 0 && fabsf(current_w - start_weight) >= app_config->splash_delta_g) 
        {
            splash_count++;

            ESP_LOGE(TAG, "SMART: Abnormal weight spike detected! (Start: %.2fg, Current: %.2fg). %d Motor SHUTDOWN.", start_weight, current_w, splash_count);
            start_weight = current_w;

            if(splash_count > 2)
            {
                smart_state = SMART_IDLE; // 즉시 대기 상태로 복귀
                water_fault_enable(WATER_SPLASHING_FAULT);
                break;
            }   

        }

        // 3. 5초 동안 센서가 짱짱하게 잘 버텼는지 확인
        if ((int32_t)(smart_timer_target - current_tick) <= 0) 
        {
            drink_start_tick = current_tick;
            
            // 기존의 즉시 전송 코드는 제거됨

            smart_state = SMART_RUN_STABLE;
            ESP_LOGI(TAG, "SMART: 5-second verification SUCCESS. Stable running...");
        }
        break;

        case SMART_RUN_STABLE:

            // 💡 2. 5초 이상 유지된 이후 센서 감지가 사라지면 "바로 끄기"
            if (!(sensor_detected & IR_ACCESS))
            {
                {
                    smart_timer_target = current_tick + (3000 / portTICK_PERIOD_MS);
                }

                smart_state = SMART_STOP_CHECK;
                ESP_LOGI(TAG, "SMART: Sensor lost. Motor STOPPED immediately. Checking 3s stable off...");
            }
            break;

        case SMART_STOP_CHECK:
            // ⚠️ 3초 버티는 도중에 센서가 다시 감지되었다면? -> 끄기 취소하고 다시 안정 구동으로!
            if (sensor_detected & IR_ACCESS) 
            {
                smart_state = SMART_RUN_STABLE;

                ESP_LOGI(TAG, "SMART: Sensor came back during 3s check! Motor ON again.");
                break;
            }

            // 💡 3초 동안 센서가 단 한 번도 들어오지 않고 완벽하게 꺼짐이 유지된 경우
            if ((int32_t)(smart_timer_target - current_tick) <= 0) 
            {
                drink_end_tick = (current_tick - drink_start_tick);
                smart_state = SMART_IDLE; // 완전히 끝내고 대기 상태로 복귀
                float diff_weight = start_weight - loadcell_data_get();
                #define duration_ceil(duration_ms) ((duration_ms + 999) / 1000)
                if(diff_weight > 1)
                {
                        Tracker_Device_t* Drink_Tracker = NULL;                        
                        int count = 0;
                        Tracker_waterintake_end((uint32_t)(diff_weight));
                        for (int i = 0; i < TRACKER_DEVICE_MAX; i++) {
  
                            Drink_Tracker = Tracker_Diff_get_device(i);
                            if (Drink_Tracker != NULL) {
                                memcpy(DRINK_Packet.DRINK_Tracker[count].Device_ID,Drink_Tracker->Device_ID,sizeof(DRINK_Packet.DRINK_Tracker[count].Device_ID));
                                DRINK_Packet.DRINK_Tracker[count].duration_sec = duration_ceil(Drink_Tracker->diff_Time);
                                DRINK_Packet.DRINK_Tracker[count].rssi = Drink_Tracker->dev_info.rssi;
                                DRINK_Packet.total_intake_ml = max(Drink_Tracker->Water_intake,0);
                                Drink_Tracker->diff_Time = 0;
                                Drink_Tracker->Water_intake = 0;
                                count++;
                            }
                            if(count >= 5)
                            break;
                        }                      
                        if(count == 0)
                        {
                            Drink_Tracker = Tracker_UNKNOWN_device();
                            DRINK_Packet.total_intake_ml = max(Drink_Tracker->Water_intake,0);
                            Drink_Tracker->Water_intake = 0;
                        }
                            
                        DRINK_Packet.Tracker_count = count;
                            
                        DRINK_Packet.start_weight = start_weight;
                        DRINK_Packet.end_weight = loadcell_data_get();
  
                        DRINK_Packet.duration_sec = duration_ceil(drink_end_tick);
                        mqtt_queue_send(MESSEGE_DRINK,&DRINK_Packet,sizeof(DRINK_Packet_t));
                }
                ESP_LOGI(TAG, "음수 종료 end_weight = %.2fg, diff_weight = %.2fg",loadcell_data_get() ,diff_weight );
            }
            break;
    }
}
static bool reset_flag = false;

void set_reset_flag(void)
{
    reset_flag = true;
}
static void Opmode_task(void *pvParameter)
{
    ESP_LOGI(TAG, "Starting Opmode_task");
    app_config_t* app_config = get_app_config();

    const esp_timer_create_args_t tracker_access_args = {
        .callback = &tracker_access_callback,
        .name = "tracker_access_timer"
    };
    esp_timer_create(&tracker_access_args, &tracker_access_timer);
    
    const esp_timer_create_args_t ir_access_args = {
        .callback = &ir_access_callback,
        .name = "ir_access_timer"
    };
    esp_timer_create(&ir_access_args, &ir_access_timer);

    const esp_timer_create_args_t none_access_args = {
        .callback = &none_access_callback,
        .name = "none_access_timer"
    };
    esp_timer_create(&none_access_args, &none_access_timer);    

    const esp_timer_create_args_t on_time_args = {
        .callback = &Ontime_callback,
        .name = "Ontime_timer"
    };
    esp_timer_create(&on_time_args, &Ontime_timer);    

    esp_timer_start_periodic(Ontime_timer,    MIN_TO_US(15));
    set_motor_speed(NULL);
    vTaskDelay(1000 / portTICK_PERIOD_MS);
    if(app_config->sleep_mode == 0 || app_config->sleep_mode == 2)
        Night_Mode(app_config->sleep_mode == 0 ? false : true);
    while (1) {
        DBG_Resister_t* DBG_Resister = Debug_Get();
        vTaskDelay(100 / portTICK_PERIOD_MS);
        if(reset_flag == true)
        {
            vTaskDelay(5000 / portTICK_PERIOD_MS);
            esp_restart();
        }
        if(DBG_Resister->motor)
        {

        }
        else
        {
            if(ota_enable())
            {
                start_motor_with_boost(0, 0);
            }
            else
            {
                switch(current_opmode)
                {
                    // 타 모드는 기본 구조 유지
                    case OP_MODE_NORMAL:
                        Smart_Water();
                        start_motor_with_boost(Motor_Speed, 0);
                        break;
                    case OP_MODE_SLEEP:
                        start_motor_with_boost(Motor_Speed, 0);
                    break;
                    default:
                    break;
                }
            }
        }


    }
}
#else

#endif





void opmode_task_init(void)
{
    static uint8_t ucParameterToPass;
    app_config_t* app_config = get_app_config();
    current_opmode = app_config->op_mode;
    if (xTaskCreate(
            Opmode_task,                  // 태스크 함수
            "opmode_task",                // 태스크 이름
            OPMODE_TASK_STACK_SIZE,       // 스택 크기
            &ucParameterToPass,        // 파라미터
            tskIDLE_PRIORITY + 1,      // 우선순위
            NULL
        ) != pdPASS) {                 // pdTRUE 대신 pdPASS를 쓰는 것이 FreeRTOS 관례입니다.
        
        ESP_LOGE(TAG, "Error creating Button_task on Core 1");
    }
}


