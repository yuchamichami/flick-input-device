#pragma once
#include <stdbool.h>
#include <stdint.h>

// TD_STATUS (0x02) through P2_YL (0x0C), captured in one I2C transaction.
enum { TOUCH_FRAME_BYTES = 11 };
// 0x01 (gesture/reserved on some firmware), then TD_STATUS through P2_YL.
enum { TOUCH_SAMPLE_BYTES = 1 + TOUCH_FRAME_BYTES };
typedef enum {
    TOUCH_NONE, TOUCH_DOWN, TOUCH_MOVE, TOUCH_UP, TOUCH_CANCEL,
    TOUCH_PAIR_BEGIN, TOUCH_PAIR_MOVE, TOUCH_PAIR_PAUSE, TOUCH_PAIR_RESUME
} touch_kind_t;
typedef struct { touch_kind_t kind; uint16_t x,y,x2,y2; uint8_t id; bool inferred; } touch_event_t;
typedef struct {
    bool down, paired, blocked, pair_only, resume_ids;
    uint8_t id, id2;
    uint16_t x,y,x2,y2;
} touch_track_t;

// Passive counts of the actual I2C response. These precede gesture filtering.
typedef struct {
    uint32_t counts[4]; // zero, one, two, or more than two reported contacts
    uint32_t p2_active_alone, p2_changes_alone;
    uint32_t pair_bad_id, pair_bad_flag, pair_bad_xy, pair_blocked;
    uint32_t gesture_samples;
    uint16_t p2_id_mask;
    uint8_t status_max, p2_flag_mask, gesture_last, gesture_mask;
} touch_raw_stats_t;
typedef struct {
    touch_raw_stats_t stats;
    bool single_before;
    uint32_t previous_p2;
} touch_raw_observer_t;
void touch_observe_raw(touch_raw_observer_t *o,const uint8_t raw[TOUCH_SAMPLE_BYTES],bool blocked);

// Cancel is never a release/commit. Require an observed empty panel before re-arming.
touch_event_t touch_cancel(touch_track_t *s);
// In a temporary 2→1 gap, suppress singles but allow a new valid pair.
touch_event_t touch_decode(touch_track_t *s,const uint8_t b[TOUCH_FRAME_BYTES]);
