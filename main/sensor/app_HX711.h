#ifndef __APP_HX711_H__
#define __APP_HX711_H__

#include "esp_log.h"
void water_low_count_clear(void);
void HX711_cal_init(uint16_t cal);
bool HX711_task_init(bool qc_mode);
void HX711_Sensing(void);
float loadcell_data_get(void);
#endif

