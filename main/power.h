#pragma once
#include <stdbool.h>
#include "esp_err.h"
#include "power_policy.h"
typedef struct {
    bool vbus, permitted, charge_allowed, source_error;
    bool charge_status_valid, charge_pin_low;
    charge_status_t charge_status;
    unsigned cc1, cc2, battery_mv;
    int battery_percent;
    unsigned backlight_percent;
} power_state_t;
void power_inhibit_charging(void);
void power_usb_grant_lost(bool mounted_suspend);
esp_err_t power_start(void);
power_state_t power_get(void);
