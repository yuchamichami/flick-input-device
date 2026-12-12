#pragma once
#include "../../main/candidate_wire.h"

// Availability and invalidation are safe from the UI thread. The remaining
// operations share one serial queue. Tokens identify the displayed candidate page.
bool candidate_hid_available(void);
// Published only after a successful, nonce-matched text poll. A paired HID
// alone does not mean the keyboard is awake and accepting editor frames.
typedef enum { FLICK_WAITING, FLICK_USB, FLICK_BLE } flick_connection_t;
flick_connection_t candidate_hid_connection(void);
bool candidate_hid_open_failed(void);
void candidate_hid_disconnect(void); // serial HID queue
uint32_t candidate_hid_invalidate(void);
bool candidate_hid_send(const uint8_t bitmap[CANDIDATE_STRIP_BYTES], uint32_t token, bool has_choices, uint32_t generation);
typedef enum { FLICK_FEATURE_NONE, FLICK_FEATURE_TAP, FLICK_FEATURE_READING } flick_feature_t;
flick_feature_t candidate_hid_read_feature(unsigned *value, uint32_t *hash, uint16_t *sequence);
void candidate_hid_ack(uint32_t token, uint16_t sequence);
bool candidate_hid_keepalive(void);
void candidate_hid_clear(void);

bool device_hid_text(uint32_t field,bool previews,uint16_t seen_preview,bool *draft,uint16_t *seq,uint8_t text[DEVICE_TEXT_MAX+1]);
void device_hid_ack(uint32_t field,uint16_t seq);
bool device_hid_local_mode(void);
bool device_hid_inline_editor(void);
unsigned device_hid_view_page(uint32_t field);

void device_hid_conflict(uint32_t field,uint16_t seq);
void device_hid_browser_active(bool active);
bool candidate_hid_stream(const uint8_t *bitmap,uint32_t token,uint32_t generation);
