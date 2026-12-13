#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Ініціалізує та монтує файлову систему LittleFS для запису логів.
 */
esp_err_t flash_log_init(void);

/**
 * @brief Дописує один рядок вимірювань/стану у файл логу.
 */
esp_err_t flash_log_append(float temp_c, int light_adc, const char *mode, int relay_on, int pwm_pct);

#ifdef __cplusplus
}
#endif