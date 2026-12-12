#pragma once
#include "touch_decode.h"
#include <stddef.h>

typedef enum { FLICK_KANA, FLICK_ENGLISH, FLICK_NUMBERS, FLICK_PAD } flick_mode_t;
typedef struct { uint8_t modifiers, usage; } flick_key_t;
typedef struct {
    flick_mode_t mode;
    bool shift, drag, can_voice, can_small, us_layout, layout_menu, confirm_reading, send_pressed;
    int selected;             // Body cell 0..19; pad buttons 15..17; -1 if none.
    unsigned direction;       // Tap, left, up, right, down.
    const char *pending;      // Most recent editable UTF-8 kana, or "".
} flick_view_t;
typedef bool (*flick_keys_fn)(const flick_key_t *strokes, size_t count);
typedef bool (*flick_mouse_fn)(int8_t dx, int8_t dy, int8_t wheel, uint8_t buttons);
typedef bool (*flick_candidate_fn)(uint32_t display_version, unsigned action);

void flick_init(flick_keys_fn keys, flick_mouse_fn mouse);
void flick_enable_local(void);
bool flick_local(void);
void flick_set_candidate_handler(flick_candidate_fn handler);
void flick_set_candidate_frame(uint32_t display_version, bool visible);
void flick_input(touch_event_t event, int64_t now_us);
typedef void (*flick_reading_fn)(uint32_t hash, unsigned length);
void flick_set_reading_handler(flick_reading_fn handler);
void flick_tick(int64_t now_us);
void flick_cancel(void);      // Route/suspend barrier. Drop uncommitted input.
void flick_set_us_layout(bool us);
void flick_toggle_pad(void);  // Switch to pad, or return to the last text layout.
flick_view_t flick_view(void);
typedef struct {
    uint32_t starts, resumes;
    uint16_t separation_x, separation_y;
} flick_pad_stats_t;
flick_pad_stats_t flick_pad_stats(void);
const char *flick_choice(unsigned direction);
const char *flick_hint(void);
