#include <stdio.h>
#include <unistd.h>
#include <sys/stat.h>
#include "esp_log.h"
#include "esp_littlefs.h"

#define LOG_FILE_PATH "/littlefs/logger.csv"
#define LOG_MAX_BYTES  (64 * 1024)

static const char *TAG = "FLASH_LOG";

esp_err_t flash_log_init(void)
{
    esp_vfs_littlefs_conf_t conf = {
        .base_path = "/littlefs",
        .partition_label = "storage",
        .format_if_mount_failed = true,
        .dont_mount = false,
    };

    esp_err_t ret = esp_vfs_littlefs_register(&conf);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "LittleFS mount failed: %s", esp_err_to_name(ret));
        return ret;
    }

    size_t total = 0, used = 0;
    if (esp_littlefs_info(conf.partition_label, &total, &used) == ESP_OK) {
        ESP_LOGI(TAG, "LittleFS mounted: total=%u, used=%u", (unsigned)total, (unsigned)used);
    }
    return ESP_OK;
}

esp_err_t flash_log_append(float temp_c, int light_adc, const char *mode, int relay_on, int pwm_pct)
{
    struct stat st;
    if (stat(LOG_FILE_PATH, &st) == 0 && st.st_size >= LOG_MAX_BYTES) {
        unlink(LOG_FILE_PATH);
        ESP_LOGW(TAG, "Log reached limit, rotated file");
    }

    FILE *f = fopen(LOG_FILE_PATH, "a");
    if (f == NULL) {
        ESP_LOGE(TAG, "Failed to open %s for append", LOG_FILE_PATH);
        return ESP_FAIL;
    }

    fprintf(f, "%.1f,%d,%s,%d,%d\n", temp_c, light_adc, mode, relay_on, pwm_pct);
    fclose(f);
    return ESP_OK;
}