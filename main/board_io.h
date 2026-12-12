#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "driver/i2c_master.h"
#include "touch_decode.h"

void board_safe_outputs(void);
esp_err_t board_bus_init(void);
esp_err_t board_add_device(uint8_t addr, i2c_master_dev_handle_t *dev);
esp_err_t board_write_reg(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t val);
esp_err_t board_read_reg(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t *out, size_t n);
esp_err_t board_tca_init(void);
esp_err_t board_charge_pin_read(bool *low);
esp_err_t board_tca_update(uint8_t mask, uint8_t value);
esp_err_t board_lcd_command(uint8_t command, uint8_t data);
esp_err_t board_touch_init(void);
esp_err_t board_touch_read_raw(uint8_t out[TOUCH_SAMPLE_BYTES]);
esp_err_t board_backlight_init(void);
void board_backlight_set(unsigned percent);
