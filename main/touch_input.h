#pragma once
#include "touch_decode.h"
#include "esp_err.h"

typedef struct {
    touch_event_t event;
    int64_t read_done_us;
    uint32_t sequence;
} touch_input_event_t;
typedef struct {
    bool down;
    touch_raw_stats_t raw;
    uint16_t x,y;
    uint32_t reads,errors,irqs,coalesced_irqs,queue_overflows;
    uint32_t downs,ups,cancels,pairs;
    uint32_t max_read_us,max_poll_gap_us;
} touch_input_stats_t;
esp_err_t touch_input_start(void);
bool touch_input_pop(touch_input_event_t *out);
touch_input_stats_t touch_input_stats(void);
