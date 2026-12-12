#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#include "hid_route.h"
#include "hid_report.h"

// Every accepted batch is enqueued atomically and ends with all keys released.
bool hid_keys(hid_route_t route, const hid_stroke_t *strokes, size_t count);
bool hid_key(hid_route_t route, uint8_t modifiers, uint8_t usage);
bool hid_text(hid_route_t route, const char *ascii);
bool hid_mouse(hid_route_t route, uint8_t buttons, int8_t dx, int8_t dy, int8_t wheel);
void hid_release(hid_route_t route);

esp_err_t hid_usb_start(void);
bool hid_usb_configured(void);
bool hid_usb_suspended(void);
bool hid_usb_poll(void); // True while the main task has more reports to send.
esp_err_t hid_ble_start(void);
void hid_ble_pause(void);
void hid_ble_resume(void);
bool hid_ble_connected(void);
void hid_ble_pair_window(void);
bool hid_ble_pairing(void);

bool hid_candidate_publish(hid_route_t route, const uint8_t payload[8]);
