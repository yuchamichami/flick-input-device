idf_component_register(SRCS "main.c" "composer.c" "device_dict.c" "mobile_predictions.c" "phrase.c" "standby.c" "flick.c" "touch_input.c" "touch_decode.c" "board_io.c" "power.c" "display.c" "usb_hid.c" "ble_hid.c" "candidate_strip.c"
    EMBED_FILES "keyboard.rle" "homophones.z" INCLUDE_DIRS "."
    REQUIRES esp_partition esp_driver_gpio bt esp_hid mbedtls nvs_flash usb esp_lcd esp_driver_i2c esp_driver_ledc esp_adc esp_timer)
