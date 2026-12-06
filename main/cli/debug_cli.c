#include "debug_cli.h"
#include "app_config_flash.h"
#include "ble_tracker_id.h"
#include "ble_task.h"
#include "app_led.h"
#include "esp_mac.h"

DBG_Resister_t DBG_Resister;

uint32_t readProductionDate(void);
DBG_Resister_t* Debug_Get(void)
{
	return &DBG_Resister;
}

void print_mac_address(void)
{
    uint8_t mac[6] = {0};

    // Wi-Fi Station 기준 기본 MAC 주소 읽기 (eFuse)
    esp_err_t ret = esp_read_mac(mac, ESP_MAC_WIFI_STA);
    if (ret != ESP_OK) {
        ESP_LOGE("MAC", "Failed to read MAC address: %s", esp_err_to_name(ret));
        return;
    }

    // 1. 일반적인 콜론(:) 형태 출력
    APP_String_printf("MAC: %02X:%02X:%02X:%02X:%02X:%02X\r\n",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    // 1. 일반적인 콜론(:) 형태 출력
    APP_String_printf("VERSION : v%d.%d.%d\r\n",
             WATER_MAJOR, WATER_MINOR, WATER_PATCH);

    char mac_str[13];
    snprintf(mac_str, sizeof(mac_str), "%02X%02X%02X%02X%02X%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);


	readProductionDate();
    ESP_LOGI("MAC", "String Format: %s", mac_str);
}

BaseType_t prvDebugformationCommand( char *pcWriteBuffer, size_t xWriteBufferLen, const char *pcCommandString )
{
    const char *pcParameter;
    BaseType_t xParameterStringLength, xReturn;
    static BaseType_t lParameterNumber = 0;
    char ag[6][40];
    char buf[64];
    int  offset=0;
    int j;
    int	val32 = 0;
	
	/* Remove compile time warnings about unused parameters, and check the
	write buffer is not NULL.  NOTE - for simplicity, this example assumes the
	write buffer length is adequate, so does not check for buffer overflows. */
	( void ) pcCommandString;
	( void ) xWriteBufferLen;
	configASSERT( pcWriteBuffer );
	
	if( lParameterNumber == 0 )
	{
		/* The first time the function is called after the command has been
		entered just a header string is returned. */
//		sprintf( pcWriteBuffer, "show/get/set parameters were:\r\n" );
		memset( &ag[0][0],0,sizeof(ag));
		memset( pcWriteBuffer, 0x00, xWriteBufferLen );
		/* Next time the function is called the first parameter will be echoed
		back. */
		lParameterNumber = 1L;

		/* There is more data to be returned as no parameters have been echoed
		back yet. */
		xReturn = pdPASS;
	}
	else
	{
		/* Obtain the parameter string. */
		pcParameter = FreeRTOS_CLIGetParameter
						(
							pcCommandString,		/* The command string itself. */
							lParameterNumber,		/* Return the next parameter. */
							&xParameterStringLength	/* Store the parameter string length. */
						);

		/* Sanity check something was returned. */
//		configASSERT( pcParameter );

		if (pcParameter != NULL)
		{
			memset( pcWriteBuffer, 0x00, xWriteBufferLen );
//			sprintf (pcWriteBuffer, "+=%d+=%s=+\r\n", lParameterNumber, pcParameter);
			/* Return the parameter string. */
			strcpy (ag[lParameterNumber], pcParameter);
			/* If this is the last of the three parameters then there are no more
			strings to return after this one. */
			ag[lParameterNumber][xParameterStringLength] = '\0';
			xReturn = pdTRUE;
			lParameterNumber++;
		}
		else
		{
			memset( pcWriteBuffer, 0x00, xWriteBufferLen );
			if (!strncmp(ag[1], "help", 4))
			{
				offset += sprintf (&pcWriteBuffer[offset], "\r\nset \r\n");
			}
			else if (!strncmp(ag[1], "debug", 5))
			{
                DBG_Resister.DBG_EN = atoi(ag[2]) ? 1 : 0;
            }
			else if (!strncmp(ag[1], "motor", 5))
			{
                DBG_Resister.motor = atoi(ag[2]) ? 1 : 0;
            }
			else if (!strncmp(ag[1], "tof", 3))
			{
                DBG_Resister.TOF = atoi(ag[2]) ? 1 : 0;
            }
			else if (!strncmp(ag[1], "hx711", 5))
			{
                DBG_Resister.HX711 = atoi(ag[2]) ? 1 : 0;
            }
			else if (!strncmp(ag[1], "adc", 3))
			{
                DBG_Resister.adc = atoi(ag[2]) ? 1 : 0;
            }
			else if (!strncmp(ag[1], "button", 6))
			{
                DBG_Resister.button = atoi(ag[2]) ? 1 : 0;
            }
			else if (!strncmp(ag[1], "ble", 3))
			{
                DBG_Resister.ble = atoi(ag[2]) ? 1 : 0;
            }
			else if (!strncmp(ag[1], "wifi", 4))
			{
                DBG_Resister.wifi = atoi(ag[2]) ? 1 : 0;
            }		
			else if (!strncmp(ag[1], "led", 3))
			{
                DBG_Resister.led = atoi(ag[2]) ? 1 : 0;
            }		
			else if (!strncmp(ag[1], "nvs", 3))
			{
				dump_all_configurations();
				print_all_nvs_keys();
            }			
			else if (!strncmp(ag[1], "tracker", 7))
			{
				dump_tracker_all_devices();

			}
			else if (!strncmp(ag[1], "conn", 4))
			{
				print_connected_clients();
			}
			else if (!strncmp(ag[1], "error", 5))
			{
				led_status_print();
			}	
			else if (!strncmp(ag[1], "ver", 3))
				print_mac_address();
			/* There are more parameters to return after this one. */
//			pcWriteBuffer[ 0 ] = 0x00;
			xReturn = pdFALSE;
			lParameterNumber = 0L;
		}
	}

	return xReturn;
}



