#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "hid_report.h"

enum { HID_KEY_BATCH = 12, HID_QUEUE_SIZE = 64 };
typedef struct {
    uint8_t id;
    uint8_t data[8];
} flick_report_t;

// One-key HID reports describe the entire current state. A different plain
// letter releases the previous key in the same report that presses the next.
static inline size_t hid_key_reports(const hid_stroke_t *keys, size_t count,
                                     flick_report_t reports[2 * HID_KEY_BATCH])
{
    if (!keys || !count || count > HID_KEY_BATCH) return 0;
    size_t n = 0;
    for (size_t i = 0; i < count; ++i) {
        hid_stroke_t key = keys[i];
        if (!key.usage || key.usage > 0xa4) return 0;
        reports[n++] = (flick_report_t){.id=FLICK_KEYBOARD_ID,
                                        .data={key.modifiers,0,key.usage}};
        // Keep explicit up events at modifiers, IME controls, repeated keys
        // and transaction boundaries. Only compact romaji and its backspace.
        if (i+1 < count && !key.modifiers && !keys[i+1].modifiers &&
            (key.usage == 0x2a || (key.usage >= 4 && key.usage <= 29)) &&
            keys[i+1].usage >= 4 && keys[i+1].usage <= 29 && key.usage != keys[i+1].usage)
            continue;
        reports[n++] = (flick_report_t){.id=FLICK_KEYBOARD_ID};
    }
    return n;
}

typedef struct {
    flick_report_t items[HID_QUEUE_SIZE];
    size_t head, count;
} hid_queue_t;

static inline size_t hid_report_length(uint8_t id)
{
    return id == FLICK_MOUSE_ID ? 4 : 8;
}

static inline bool hid_merge_motion(flick_report_t *tail, const flick_report_t *next)
{
    if (tail->id != FLICK_MOUSE_ID || tail->data[0] != next->data[0]) return false;
    int sum[3];
    for (int i = 0; i < 3; ++i) {
        sum[i] = (int8_t)tail->data[i + 1] + (int8_t)next->data[i + 1];
        if (sum[i] < -127 || sum[i] > 127) return false;
    }
    for (int i = 0; i < 3; ++i) tail->data[i + 1] = (uint8_t)sum[i];
    return true;
}

static inline bool hid_queue_add(hid_queue_t *q, const flick_report_t *reports, size_t count)
{
    if (count == 1 && reports->id == FLICK_MOUSE_ID && q->count) {
        size_t last = (q->head + q->count - 1) % HID_QUEUE_SIZE;
        if (hid_merge_motion(&q->items[last], reports)) return true;
    }
    // Leave space for button-up even when typing or receiving a burst of motion.
    bool up = count == 1 && reports->id == FLICK_MOUSE_ID && reports->data[0] == 0;
    size_t limit = up ? HID_QUEUE_SIZE : HID_QUEUE_SIZE - 1;
    if (count > limit || q->count > limit - count) return false;
    for (size_t i = 0; i < count; ++i) {
        q->items[(q->head + q->count) % HID_QUEUE_SIZE] = reports[i];
        ++q->count;
    }
    return true;
}

static inline flick_report_t hid_queue_take(hid_queue_t *q)
{
    flick_report_t next = q->items[q->head];
    q->head = (q->head + 1) % HID_QUEUE_SIZE;
    --q->count;
    return next;
}

bool hid_ble_enqueue(const flick_report_t *reports, size_t count);
void hid_ble_release(void);
