#ifndef __BLE_PARSE_H__
#define __BLE_PARSE_H__

#include <stddef.h>
#include <stdint.h>


#define MOTION_START_RESPONSE 0x10
#define MOTION_DATA           0x11
#define HEALTH_DATA_REQUEST   0x12
#define HEALTH_DATA_RESPONSE  0x13
#define OTA_MODE_REQUEST      0x14
#define OTA_MODE_RESPONSE     0x15
#define TIME_REQUEST          0x16
#define TIME_RESPONSE         0x17
#define LED_COLOR_REQUEST     0x18
#define LED_COLOR_RESPONSE    0x19
#define BUTTON_EVENT          0x1A

#define MOTION_START_REQUEST  0x20
#define MOTION_DATA_ACK       0x21

#define LSM6_DATA_REQUEST     0x30
#define LSM6_DATA_RESPONSE    0x31


#define MANUFACT1_REQUEST       0xF2
#define MANUFACT1_RESPONSE      0xF3
#define MANUFACT2_REQUEST       0xF4
#define MANUFACT2_RESPONSE      0xF5

#define FLASH_REQUEST         0xF8
#define FLASH_RESPONSE        0xF9
#define PING_REQUEST          0xFA
#define PING_RESPONSE         0xFB
#define SETTING_REQUEST       0xFC
#define SETTING_RESPONSE      0xFD
#define FACTORY_REQUEST       0xFE
#define FACTORY_RESPONSE      0xFF
typedef union {
      struct {
        uint8_t Bat_Status : 2;  
        uint8_t IMU_Err : 1;  
        uint8_t BLE_Err : 1;  
        uint8_t storage : 1;
        uint8_t reset_reason : 2;
        uint8_t reserved : 1;
    } bit;    
    uint8_t byte;
} fault_code;

#pragma pack(push, 1)
typedef struct {
  uint8_t event_code;
  union
  {
      struct
      {
        uint32_t total_points;
        uint16_t send_points;
        uint8_t non_save_points;
        uint16_t padding[6];
      } motion_start_res;

      struct
      {
        uint8_t seq;
        uint8_t MLC_data[18]; 
      } motion_data;

      struct
      {
        uint8_t req_type;
        uint16_t padding[9];
      } health_data_req;

      struct
      {
        uint32_t uptime_sec;
        uint8_t Bat_Level;
        uint8_t Bat_Voltage;
        uint8_t major;
        uint8_t minor;
        uint8_t patch;
        int8_t target_rssi;
        fault_code fault_flag; // sizeof(fault_code)가 1byte라고 가정
        uint8_t color;
        uint8_t padding[7];
      } health_data_res;

      struct
      {
        uint8_t read_write;
        uint8_t start_address;
        uint8_t data_len; 
        uint8_t data[16];
      } lsm6_data_req_res;

      struct
      {
        uint8_t req_type;
        uint16_t padding[9];
      } motion_start_req;

      struct
      {
        uint8_t ack_seq_no;
        uint16_t padding[9];
      } motion_ack;

      struct
      {
        uint8_t cmd_type;
        uint16_t padding[9];
      } ota_req;

      struct
      {
        uint8_t cmd_type;
        uint8_t status;
        uint8_t padding[17];
      } ota_res;

      struct
      {
        uint8_t cmd_type;
        union
        {
          struct
          {
            uint8_t status;
            uint16_t duration;
            uint8_t padding[15];
          } flash_req_duration;

          struct
          {
            uint8_t status;
            int16_t txpower;
            uint8_t padding[15];
          } flash_req_txpower;

          struct
          {
            uint8_t status;
            uint16_t interval;
            uint8_t padding[15];
          } flash_req_beacon_interval;

          struct
          {
            uint8_t status;
            uint8_t name[17];
          } flash_req_name;
        };
      } flash_packet;

      struct
      {
        uint8_t cmd_type;
        uint8_t padding[18];
      } time_req;

      struct
      {
        uint8_t cmd_type;
        uint32_t epoch_sec;
        uint8_t padding[14];
      } time_res;

      struct
      {
        uint8_t cmd_type;
        uint8_t color;
        uint8_t padding[17];
      } led_color_req;
      struct
      {
        uint8_t cmd_type;
        uint8_t status;
        uint8_t color;
        uint8_t padding[16];
      } led_color_res;
      struct
      {
        uint8_t press_type;
        uint8_t color;
        uint8_t padding[17];
      } button_event_t;

      struct
      {
        uint8_t seq;
        uint8_t padding[18];
      } ping_res;
      struct
      {
        uint8_t cmd_type;
        union
        {
          struct
          {
            uint8_t status;
            uint8_t padding[17];
          } hx711_case_cal;

          struct
          {
            uint16_t cal_weight;
            uint8_t padding[16];
          } hx711_weight_cal;

          struct
          {
            uint8_t index_bit;
            uint8_t red;
            uint8_t green;
            uint8_t blue;
            uint8_t white;
            uint8_t padding[13];
          } led_setvalue;

          struct
          {
            uint8_t slid_value;
            uint8_t feeder_value;            
            uint8_t acc_value;            
            uint8_t padding[15];
          } motor_set_value;   
          struct
          {
            uint8_t IR_Left;
            uint8_t IR_Right;
            uint8_t padding[16];
          } IR_set_value;      

          struct
          {
            int8_t beacon_rssi;
            uint8_t padding[17];
          } beacon_set_value; 

        };
      } setting_req;

      struct
      {
        uint8_t cmd_type;
        union
        {
          struct
          {
            uint32_t current_weight;
            uint8_t padding[14];
          } hx711_getvalue;

          struct
          {
            uint16_t Getmotor_adc;
            uint16_t current_ir_left;
            uint16_t current_ir_right;
            uint16_t center_ir_left;
            uint16_t center_ir_right;
            uint8_t padding[8]; // ⭕ uint8_t 8바이트로 수정 (기존 uint8_t padding[8]의 타입 확인 필요)
          } IR_getvalue;
          struct
          {
            int8_t beacon_rssi;
            uint8_t padding[17];
          } beacon_get_value; 
        };
      } setting_res;
      struct
      {
        uint32_t Manufacture_date;
        uint8_t mac[6];
        uint8_t major;
        uint8_t minor;
        uint8_t patch;
        uint32_t active_time; // on 타임 시간 // 최초 활성화 일시
        uint16_t battery_time; // 펌프 가동 시간 // 제품 사용 여부
      } manufact_res;
      struct
      {
        uint32_t Manufacture_date;
        uint8_t major;
        uint8_t minor;
        uint8_t patch;
        uint8_t reserved[12];
      } factory_req;
      struct
      {
        uint8_t ret;
        uint8_t reserved[18];
      } factory_res;
  };
} Motion_Packet_t;
#pragma pack(pop)


void BLE_Receive_data(uint8_t* mac, uint8_t* data, uint16_t len);
#endif

