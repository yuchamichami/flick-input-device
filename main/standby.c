#include "standby.h"
#include "candidate_strip.h"
#include "power.h"
#include "board_io.h"
#include "board_pins.h"
#include "display.h"
#include "hid.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static void sleep_until_input(bool usb_present)
{
    ESP_ERROR_CHECK(rtc_gpio_pullup_en(PIN_BTN1_N));
    ESP_ERROR_CHECK(rtc_gpio_pulldown_dis(PIN_BTN1_N));
    ESP_ERROR_CHECK(esp_sleep_enable_ext0_wakeup(PIN_BTN1_N,0));
    // If USB is attached, its removal wakes just long enough to arm for insertion.
    ESP_ERROR_CHECK(esp_sleep_enable_ext1_wakeup_io(1ULL<<PIN_VBUS_VALID,
        usb_present ? ESP_EXT1_WAKEUP_ANY_LOW : ESP_EXT1_WAKEUP_ANY_HIGH));
    esp_deep_sleep_start();
}
void standby_prepare_boot(void)
{
    esp_sleep_wakeup_cause_t cause=esp_sleep_get_wakeup_cause();
    if(cause==ESP_SLEEP_WAKEUP_EXT0 || cause==ESP_SLEEP_WAKEUP_EXT1) {
        rtc_gpio_deinit(PIN_BTN1_N);
        rtc_gpio_deinit(PIN_VBUS_VALID);
    }
    gpio_set_direction(PIN_VBUS_VALID,GPIO_MODE_INPUT);
    gpio_set_direction(PIN_BTN1_N,GPIO_MODE_INPUT);
    gpio_pullup_en(PIN_BTN1_N);
    if(cause==ESP_SLEEP_WAKEUP_EXT1 && !gpio_get_level(PIN_VBUS_VALID) && gpio_get_level(PIN_BTN1_N))
        sleep_until_input(false);
}
void standby_enter(void)
{
    power_inhibit_charging();
    candidate_set_route(HID_ROUTE_NONE);
    board_backlight_set(0);
    hid_release(HID_ROUTE_USB);
    hid_release(HID_ROUTE_BLE);
    // Give both transports a chance to deliver button-up before sleeping.
    for (int i = 0; i < 10; ++i) {
        hid_usb_poll();
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    hid_ble_pause();
    display_stop();
    board_tca_update(TCA_TP_RESET_N,0);
    // Let go before arming the active-low wake source.
    do {
        while(!gpio_get_level(PIN_BTN1_N)) vTaskDelay(pdMS_TO_TICKS(10));
        vTaskDelay(pdMS_TO_TICKS(40));
    } while(!gpio_get_level(PIN_BTN1_N));
    board_safe_outputs();
    sleep_until_input(gpio_get_level(PIN_VBUS_VALID));
}
void standby_poll_button(void)
{
    static bool armed;
    static int64_t pressed_at;
    if(gpio_get_level(PIN_BTN1_N)) { armed=true; pressed_at=0; return; }
    if(!armed) return;
    int64_t now=esp_timer_get_time();
    if(!pressed_at) pressed_at=now;
    if(now-pressed_at>=2000000) standby_enter();
}
