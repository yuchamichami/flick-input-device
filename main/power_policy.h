#pragma once
#include <stdbool.h>
#include <stdint.h>
typedef enum { POWER_WAIT, POWER_BATTERY, POWER_USB_CONFIGURED, POWER_TYPEC } power_source_t;
typedef struct { unsigned last_cc, stable; } power_cc_filter_t;
static inline bool power_cc_update(power_cc_filter_t *f,bool valid,bool vbus,unsigned cc1,unsigned cc2)
{
    unsigned active=0;
    if(valid && vbus) {
        if(cc1>=2 && cc1<=3 && cc2==0) active=0x10|cc1;
        if(cc2>=2 && cc2<=3 && cc1==0) active=0x20|cc2;
    }
    if(active && active==f->last_cc) {if(f->stable<3) ++f->stable;} else f->stable=0;
    f->last_cc=active;
    return f->stable>=2;
}
// A Type-C current advertisement must have survived the debounce in power.c.
// Default Rp alone NEVER authorizes USB500; SET_CONFIGURATION must succeed.
static inline power_source_t power_decide(bool vbus,bool configured,bool suspended,
                                        bool stable_typec,unsigned battery_mv)
{
    if(!vbus) return battery_mv>=3500?POWER_BATTERY:POWER_WAIT;
    if(configured && suspended) return POWER_WAIT;
    if(stable_typec) return POWER_TYPEC;
    if(configured && !suspended) return POWER_USB_CONFIGURED;
    return POWER_WAIT;
}

typedef enum { CHARGE_DISABLED, CHARGE_UNKNOWN, CHARGE_ACTIVE, CHARGE_IDLE, CHARGE_FAULT } charge_status_t;

static inline bool charge_source_granted(power_source_t source)
{
    return source == POWER_USB_CONFIGURED || source == POWER_TYPEC;
}

static inline bool charge_voltage_plausible(unsigned battery_mv)
{
    // The charger regulates its own 4.20 V CV. This ADC check rejects a missing
    // or implausible pack, including a deeply depleted cell, before enabling it.
    return battery_mv >= 2500 && battery_mv <= 4250;
}

// Display estimate for the prototype's 4.2 V, single-cell LiPo. The zero point
// is this device's operating cutoff. These are approximate terminal-voltage
// landmarks, not a measured discharge curve for the installed cell.
typedef struct { unsigned mv_q5; int percent; } battery_estimate_t;

static inline int battery_display_estimate(battery_estimate_t *f, unsigned mv, bool charging)
{
    static const struct { unsigned mv, percent; } curve[] = {
        {3500,0}, {3650,10}, {3740,25}, {3820,50}, {3950,75}, {4120,95}, {4200,100}
    };
    if (!charge_voltage_plausible(mv)) {
        f->mv_q5 = 0;
        f->percent = -1;
        return -1;
    }
    bool first = f->mv_q5 == 0;
    if (first) f->mv_q5 = mv * 32;
    else f->mv_q5 = f->mv_q5 - (f->mv_q5 + 16) / 32 + mv;
    unsigned filtered = (f->mv_q5 + 16) / 32;
    int estimate = 0;
    for (unsigned i = 1; i < sizeof(curve)/sizeof(curve[0]); ++i) {
        if (filtered <= curve[i-1].mv) break;
        unsigned span = curve[i].mv - curve[i-1].mv;
        unsigned delta = filtered >= curve[i].mv ? span : filtered - curve[i-1].mv;
        estimate = (int)(curve[i-1].percent + (delta * (curve[i].percent-curve[i-1].percent) + span/2) / span);
        if (delta < span) break;
    }
    // The cell reaches constant voltage before charge termination.
    if (charging && estimate > 95) estimate = 95;
    if (first || estimate >= f->percent + 4 || estimate <= f->percent - 4)
        f->percent = ((estimate + 2) / 5) * 5;
    return f->percent;
}

typedef struct {
    bool initialized, low;
    unsigned periodic_edges;
    int64_t last_change_us;
} charge_pin_filter_t;

// BQ24074 /CHG: steady low = first cycle indicated (also thermal suspension);
// steady high also covers recharge/absent. A safety timer fault blinks near 2 Hz.
static inline charge_status_t charge_pin_status(charge_pin_filter_t *f, bool low, int64_t now)
{
    if (!f->initialized) {
        *f = (charge_pin_filter_t){.initialized=true, .low=low, .last_change_us=now};
        return CHARGE_UNKNOWN;
    }
    int64_t age = now - f->last_change_us;
    if (low != f->low) {
        f->periodic_edges = age >= 100000 && age <= 450000 ? f->periodic_edges + 1 : 0;
        f->low = low;
        f->last_change_us = now;
        return f->periodic_edges >= 4 ? CHARGE_FAULT : CHARGE_UNKNOWN;
    }
    if (age < 600000) return CHARGE_UNKNOWN;
    f->periodic_edges = 0;
    return low ? CHARGE_ACTIVE : CHARGE_IDLE;
}
