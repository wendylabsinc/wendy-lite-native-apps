#include <stdbool.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_log.h"

#include "wendy_core.h"

#include "sht40.h"

// SHT40 on the logger hat: XIAO D4 (SDA) and D5 (SCL).
#define SHT40_SDA_GPIO GPIO_NUM_5
#define SHT40_SCL_GPIO GPIO_NUM_6

// Onboard user LED (GPIO 21 on the XIAO ESP32S3), active low: LOW = on
#define USER_LED_GPIO GPIO_NUM_21

#define READ_PERIOD_MS 2000

static const char *TAG = "logger";

void app_main(void)
{
    ESP_ERROR_CHECK(wendy_core_init());

    // Keep running without the sensor so the device stays manageable.
    esp_err_t err = sht40_init(SHT40_SDA_GPIO, SHT40_SCL_GPIO);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "SHT40 unavailable (%s)", esp_err_to_name(err));
    }

    gpio_config_t led_config = {
        .pin_bit_mask = 1ULL << USER_LED_GPIO,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&led_config));

    bool on = false;
    while (true) {
        float temperature, humidity;
        err = sht40_read(&temperature, &humidity);
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "temperature %.2f C, humidity %.2f %%RH", temperature, humidity);
        } else {
            ESP_LOGW(TAG, "SHT40 read failed (%s)", esp_err_to_name(err));
        }

        // One LED toggle per reading.
        on = !on;
        gpio_set_level(USER_LED_GPIO, on ? 0 : 1);

        vTaskDelay(pdMS_TO_TICKS(READ_PERIOD_MS));
    }
}
