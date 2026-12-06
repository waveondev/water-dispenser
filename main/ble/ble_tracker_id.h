
#ifndef __BLE_TRACKER_ID_H__
#define __BLE_TRACKER_ID_H__
#include "esp_log.h"
typedef struct {
    uint8_t addr[6];
    char name[32];
    int8_t rssi;
    uint8_t env_data[21];
} dev_info_t;
typedef struct{
    char Device_ID[32];
    uint32_t total_Device_Time;
    uint32_t Device_Time;
    uint32_t Disable_Time; 
    uint32_t diff_Time;           
    uint32_t Enable;
    uint32_t Water_intake;
    uint32_t detect_time;
    dev_info_t dev_info;
}Tracker_Device_t;
#define TRACKER_DEVICE_MAX 20

Tracker_Device_t* Get_Tracker_Device(uint8_t* addr);
Tracker_Device_t* GetTracker_Id_Name(void);
Tracker_Device_t* Tracker_Diff_get_device(int i);
Tracker_Device_t* Tracker_UNKNOWN_device(void);

bool GetTracker_Id_active(void);
void Tracker_In_ID(dev_info_t* dev_info, char* Tracker_ID);
void Create_Tracker_Capture_Task(void);
void dump_tracker_all_devices(void);
void Tracker_waterintake_end(uint32_t Weight);
void Tracker_session_reset(void);
#endif
