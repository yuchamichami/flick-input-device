#include <assert.h>
#include <stdio.h>
#include "power_policy.h"
int main(void)
{
    battery_estimate_t gauge = {0};
    assert(battery_display_estimate(&gauge,0,false) == -1);
    assert(battery_display_estimate(&gauge,3500,false) == 0);
    for (int i=0; i<350; ++i) battery_display_estimate(&gauge,3820,false);
    assert(gauge.percent == 50);
    for (int i=0; i<350; ++i) battery_display_estimate(&gauge,4200,true);
    assert(gauge.percent == 95);
    assert(battery_display_estimate(&gauge,4200,false) == 100);
    assert(battery_display_estimate(&gauge,4400,false) == -1);
    assert(battery_display_estimate(&gauge,3740,false) == 25);
    // Default Rp / unconfigured USB must not raise the input limit, even with a full battery.
    assert(power_decide(true,false,false,false,4200)==POWER_WAIT);
    assert(power_decide(true,true,false,false,0)==POWER_USB_CONFIGURED);
    assert(power_decide(true,true,true,false,4200)==POWER_WAIT);
    assert(power_decide(true,false,false,true,0)==POWER_TYPEC);
    assert(power_decide(true,true,true,true,4200)==POWER_WAIT); // Host sleep overrides CC.
    assert(power_decide(true,false,true,true,4200)==POWER_TYPEC); // Idle D+/- on a charger.
    assert(!charge_source_granted(POWER_WAIT) && !charge_source_granted(POWER_BATTERY));
    assert(charge_source_granted(POWER_TYPEC) && charge_source_granted(POWER_USB_CONFIGURED));
    assert(!charge_voltage_plausible(0) && !charge_voltage_plausible(2499));
    assert(charge_voltage_plausible(3000) && charge_voltage_plausible(4230));
    assert(!charge_voltage_plausible(4300));
    assert(power_decide(false,false,false,false,3500)==POWER_BATTERY);
    assert(power_decide(false,false,false,false,3499)==POWER_WAIT);
    // Stale USB state cannot authorize power after unplugging.
    assert(power_decide(false,true,false,true,0)==POWER_WAIT);
    power_cc_filter_t cc={0};
    assert(!power_cc_update(&cc,true,true,2,0));
    assert(!power_cc_update(&cc,true,true,2,0));
    assert(power_cc_update(&cc,true,true,2,0));
    assert(!power_cc_update(&cc,true,true,1,0)); // Immediate downgrade, no debounce delay.
    for(int i=0;i<5;i++) assert(!power_cc_update(&cc,true,true,3,3)); // Ambiguous/debug accessory.
    for(int i=0;i<5;i++) assert(!power_cc_update(&cc,false,true,3,0)); // I2C failure/PD activity.
    assert(!power_cc_update(&cc,true,true,0,3));
    assert(!power_cc_update(&cc,true,true,0,3));
    assert(power_cc_update(&cc,true,true,0,3)); // Flipped Type-C cable.
    assert(!power_cc_update(&cc,true,false,0,3)); // Unplug resets immediately.
    charge_pin_filter_t pin = {0};
    assert(charge_pin_status(&pin,true,0) == CHARGE_UNKNOWN);
    assert(charge_pin_status(&pin,true,599999) == CHARGE_UNKNOWN);
    assert(charge_pin_status(&pin,true,600000) == CHARGE_ACTIVE);
    assert(charge_pin_status(&pin,false,1250000) == CHARGE_UNKNOWN);
    assert(charge_pin_status(&pin,false,2000000) == CHARGE_IDLE);
    for (int i=0; i<4; ++i) {
        assert(charge_pin_status(&pin,(i&1)==0,2250000+i*250000) == CHARGE_UNKNOWN);
    }
    assert(charge_pin_status(&pin,true,3250000) == CHARGE_FAULT);
    puts("PASS: charge source, plausible 1S pack, steady active/idle, and BQ safety-timer blink");
    puts("PASS: USB enumeration/suspend, battery threshold, CC debounce/downgrade/orientation/error");
}
