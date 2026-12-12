#pragma once
#include "esp_err.h"
#include "flick.h"
#include "ui_layout.h"
#include "candidate_wire.h"
#include "candidate_strip.h"

esp_err_t display_start(void);
void display_stop(void);
void display_ui(const flick_view_t *view);
void display_local_state(bool enabled,bool draft,bool blocked,bool restore,bool delayed,device_link_state_t link);
void display_set_route(unsigned route); // 0 = disconnected, 1 = USB, 2 = BLE, 3 = pairing.
void display_set_charging(bool active); // Confirmed battery charging.
void display_set_battery_percent(int percent); // 0..100, or -1 when unavailable.
enum { DISPLAY_CANDIDATE_W=UI_CANDIDATE_W, DISPLAY_CANDIDATE_H=CANDIDATE_STRIP_HEIGHT,
       DISPLAY_CANDIDATE_BYTES=(DISPLAY_CANDIDATE_W/8)*DISPLAY_CANDIDATE_H };
// Main UI task only. 1 = foreground, MSB first. NULL clears.
void display_local_candidates(const uint8_t *high,const uint8_t *low,bool has_choices);
void display_set_candidates(const uint8_t *bitmap, bool has_choices);
unsigned display_frames(void);
