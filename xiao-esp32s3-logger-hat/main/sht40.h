#pragma once

#include "esp_err.h"
#include "driver/gpio.h"

// Sensirion SHT40 temperature and humidity sensor on I2C.

// Creates the I2C bus on the given pins, finds the sensor at 0x44 or 0x45,
// soft-resets it and logs its serial number.
esp_err_t sht40_init(gpio_num_t sda, gpio_num_t scl);

// One high-precision measurement. Returns ESP_ERR_INVALID_CRC when the sensor's
// checksum does not match.
esp_err_t sht40_read(float *temperature_c, float *humidity_rh);
