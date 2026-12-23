#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "esp_log.h"

#define RELAY_CTRL_GPIO       GPIO_NUM_7
#define RELAY_SENSE_GPIO      GPIO_NUM_6

// Якщо модуль реле вмикається низьким рівнем — 1, якщо високим — 0
#define RELAY_ACTIVE_LOW      0

#define MEASUREMENTS_COUNT    12        // Не менше 10 циклів
#define DEBOUNCE_WINDOW_US    15000     // Вікно антибрязкоту після першого фронту (15 мс)
#define SETTLE_DELAY_MS       1000      // Пауза між станами для стабілізації

static const char *TAG = "relay_test";

typedef struct {
    int64_t edge_time_us;
    int level;
} edge_event_t;

static QueueHandle_t s_edge_queue = NULL;

static inline void relay_set_state(bool on)
{
    int level = on ? (RELAY_ACTIVE_LOW ? 0 : 1) : (RELAY_ACTIVE_LOW ? 1 : 0);
    gpio_set_level(RELAY_CTRL_GPIO, level);
}

static void IRAM_ATTR sense_isr_handler(void *arg)
{
    uint32_t gpio_num = (uint32_t)arg;
    edge_event_t ev = {
        .edge_time_us = esp_timer_get_time(),
        .level = gpio_get_level(gpio_num),
    };
    BaseType_t hp_task_woken = pdFALSE;
    if (s_edge_queue != NULL) {
        xQueueSendFromISR(s_edge_queue, &ev, &hp_task_woken);
    }
    if (hp_task_woken == pdTRUE) {
        portYIELD_FROM_ISR();
    }
}

static bool wait_for_contact_transition(int expected_level,
                                         int64_t cmd_time_us,
                                         uint32_t timeout_ms,
                                         int64_t *out_delay_us,
                                         int *out_bounce_count)
{
    edge_event_t ev;
    TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(timeout_ms);
    bool captured = false;
    int64_t first_edge_us = 0;
    int64_t last_edge_us = 0;
    int bounces = 0;

    while (xTaskGetTickCount() < deadline) {
        TickType_t remaining = deadline - xTaskGetTickCount();
        if (xQueueReceive(s_edge_queue, &ev, remaining) == pdTRUE) {
            if (!captured) {
                if (ev.level == expected_level && ev.edge_time_us >= cmd_time_us) {
                    first_edge_us = ev.edge_time_us;
                    last_edge_us = ev.edge_time_us;
                    captured = true;
                }
            } else {
                if ((ev.edge_time_us - last_edge_us) <= DEBOUNCE_WINDOW_US) {
                    bounces++;
                    last_edge_us = ev.edge_time_us;
                } else {
                    break;
                }
            }
        }
    }

    if (!captured) {
        return false;
    }

    *out_delay_us = first_edge_us - cmd_time_us;
    *out_bounce_count = bounces;
    return true;
}

void app_main(void)
{
    s_edge_queue = xQueueCreate(64, sizeof(edge_event_t));
    if (s_edge_queue == NULL) {
        ESP_LOGE(TAG, "Не вдалося створити чергу");
        return;
    }

    // Вихід керування реле
    gpio_config_t ctrl_conf = {
        .pin_bit_mask = (1ULL << RELAY_CTRL_GPIO),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&ctrl_conf));
    relay_set_state(false);

    // Вхід «сухого» контакту з підтяжкою до 3.3V і перериванням по обох фронтах
    gpio_config_t sense_conf = {
        .pin_bit_mask = (1ULL << RELAY_SENSE_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_ANYEDGE,
    };
    ESP_ERROR_CHECK(gpio_config(&sense_conf));

    ESP_ERROR_CHECK(gpio_install_isr_service(0));
    ESP_ERROR_CHECK(gpio_isr_handler_add(RELAY_SENSE_GPIO, sense_isr_handler, (void *)RELAY_SENSE_GPIO));

    vTaskDelay(pdMS_TO_TICKS(500));

    // Швидка діагностика: чи змінюється рівень контакту при перемиканні реле
    ESP_LOGI(TAG, "Start GPIO6 level = %d", gpio_get_level(RELAY_SENSE_GPIO));
    relay_set_state(true);
    vTaskDelay(pdMS_TO_TICKS(500));
    ESP_LOGI(TAG, "After ON  GPIO6 level = %d", gpio_get_level(RELAY_SENSE_GPIO));
    relay_set_state(false);
    vTaskDelay(pdMS_TO_TICKS(500));
    ESP_LOGI(TAG, "After OFF GPIO6 level = %d", gpio_get_level(RELAY_SENSE_GPIO));

    double sum_on_us = 0.0;
    double sum_off_us = 0.0;
    int valid_on = 0;
    int valid_off = 0;

    ESP_LOGI(TAG, "Початок серії з %d вимірювань...", MEASUREMENTS_COUNT);

    for (int i = 1; i <= MEASUREMENTS_COUNT; i++) {
        xQueueReset(s_edge_queue);

        // 1. Увімкнення реле (контакт замикається на GND -> очікуємо рівень 0)
        int64_t t_on_cmd = esp_timer_get_time();
        relay_set_state(true);

        int64_t delay_on_us = 0;
        int bounce_on = 0;
        bool ok_on = wait_for_contact_transition(0, t_on_cmd, 500, &delay_on_us, &bounce_on);

        vTaskDelay(pdMS_TO_TICKS(SETTLE_DELAY_MS));
        xQueueReset(s_edge_queue);

        // 2. Вимкнення реле (контакт розмикається -> підтяжка повертає рівень 1)
        int64_t t_off_cmd = esp_timer_get_time();
        relay_set_state(false);

        int64_t delay_off_us = 0;
        int bounce_off = 0;
        bool ok_off = wait_for_contact_transition(1, t_off_cmd, 500, &delay_off_us, &bounce_off);

        if (ok_on && ok_off) {
            sum_on_us += (double)delay_on_us;
            sum_off_us += (double)delay_off_us;
            valid_on++;
            valid_off++;
            ESP_LOGI(TAG, "#%02d | ON: %lld us (bounce: %d) | OFF: %lld us (bounce: %d)",
                     i, (long long)delay_on_us, bounce_on, (long long)delay_off_us, bounce_off);
        } else {
            ESP_LOGW(TAG, "#%02d | Таймаут (ok_on=%d, ok_off=%d)", i, ok_on, ok_off);
        }

        vTaskDelay(pdMS_TO_TICKS(SETTLE_DELAY_MS));
    }

    if (valid_on > 0 && valid_off > 0) {
        ESP_LOGI(TAG, "Середній час ON:  %.1f us (%.3f ms) за %d вимірами",
                 sum_on_us / valid_on, (sum_on_us / valid_on) / 1000.0, valid_on);
        ESP_LOGI(TAG, "Середній час OFF: %.1f us (%.3f ms) за %d вимірами",
                 sum_off_us / valid_off, (sum_off_us / valid_off) / 1000.0, valid_off);
    } else {
        ESP_LOGE(TAG, "Не вдалося зібрати валідні вимірювання. Перевірте підключення та RELAY_ACTIVE_LOW.");
    }

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}