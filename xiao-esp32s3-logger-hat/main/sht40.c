#include "sht40.h"

#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_log.h"

#define SHT40_I2C_PORT        I2C_NUM_0
#define SHT40_I2C_HZ          100000
#define SHT40_TIMEOUT_MS      50

#define SHT40_CMD_MEASURE_HIGH 0xFD
#define SHT40_CMD_SERIAL       0x89
#define SHT40_CMD_SOFT_RESET   0x94

static const char *TAG = "sht40";
static i2c_master_bus_handle_t bus;
static i2c_master_dev_handle_t dev;

// Waits at least ms. pdMS_TO_TICKS rounds down (2 ms is 0 ticks at the default
// 100 Hz tick), and a one-tick delay can end right away, so add a tick.
static void wait_ms(uint32_t ms)
{
    vTaskDelay(pdMS_TO_TICKS(ms) + 1);
}

static uint8_t crc8(const uint8_t *data, size_t len)
{
    uint8_t crc = 0xFF;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x31) : (uint8_t)(crc << 1);
        }
    }
    return crc;
}

// Sends a command, waits for the sensor, reads two CRC-protected words.
static esp_err_t command_read(uint8_t cmd, uint32_t delay_ms, uint16_t *word0, uint16_t *word1)
{
    ESP_RETURN_ON_ERROR(i2c_master_transmit(dev, &cmd, 1, SHT40_TIMEOUT_MS), TAG, "command 0x%02X", cmd);
    wait_ms(delay_ms);

    uint8_t buf[6];
    ESP_RETURN_ON_ERROR(i2c_master_receive(dev, buf, sizeof(buf), SHT40_TIMEOUT_MS), TAG, "read 0x%02X", cmd);
    if (crc8(&buf[0], 2) != buf[2] || crc8(&buf[3], 2) != buf[5]) {
        return ESP_ERR_INVALID_CRC;
    }
    *word0 = (uint16_t)((buf[0] << 8) | buf[1]);
    *word1 = (uint16_t)((buf[3] << 8) | buf[4]);
    return ESP_OK;
}

esp_err_t sht40_init(gpio_num_t sda, gpio_num_t scl)
{
    i2c_master_bus_config_t bus_config = {
        .i2c_port = SHT40_I2C_PORT,
        .sda_io_num = sda,
        .scl_io_num = scl,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        // Weak fallback in case the hat has no pull-up resistors.
        .flags.enable_internal_pullup = true,
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bus_config, &bus), TAG, "I2C bus");

    uint16_t address = 0;
    if (i2c_master_probe(bus, 0x44, SHT40_TIMEOUT_MS) == ESP_OK) {
        address = 0x44;
    } else if (i2c_master_probe(bus, 0x45, SHT40_TIMEOUT_MS) == ESP_OK) {
        address = 0x45;
    } else {
        ESP_LOGE(TAG, "no SHT40 at 0x44 or 0x45 (SDA GPIO%d, SCL GPIO%d)", sda, scl);
        return ESP_ERR_NOT_FOUND;
    }

    i2c_device_config_t dev_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = address,
        .scl_speed_hz = SHT40_I2C_HZ,
    };
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &dev_config, &dev), TAG, "I2C device");

    uint8_t cmd = SHT40_CMD_SOFT_RESET;
    ESP_RETURN_ON_ERROR(i2c_master_transmit(dev, &cmd, 1, SHT40_TIMEOUT_MS), TAG, "soft reset");
    wait_ms(2);

    // Sensirion's reference driver waits 10 ms before reading the serial number.
    uint16_t serial_hi, serial_lo;
    ESP_RETURN_ON_ERROR(command_read(SHT40_CMD_SERIAL, 10, &serial_hi, &serial_lo), TAG, "serial number");
    ESP_LOGI(TAG, "SHT40 at 0x%02X, serial 0x%04X%04X", address, serial_hi, serial_lo);
    return ESP_OK;
}

esp_err_t sht40_read(float *temperature_c, float *humidity_rh)
{
    if (dev == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    uint16_t raw_t, raw_rh;
    // High-precision measurement takes up to 8.3 ms.
    ESP_RETURN_ON_ERROR(command_read(SHT40_CMD_MEASURE_HIGH, 10, &raw_t, &raw_rh), TAG, "measure");

    *temperature_c = -45.0f + 175.0f * (float)raw_t / 65535.0f;
    float rh = -6.0f + 125.0f * (float)raw_rh / 65535.0f;
    *humidity_rh = rh < 0.0f ? 0.0f : (rh > 100.0f ? 100.0f : rh);
    return ESP_OK;
}
