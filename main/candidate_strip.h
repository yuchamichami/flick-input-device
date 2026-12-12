#pragma once

#include "candidate_wire.h"
#include "hid_route.h"

void candidate_set_route(hid_route_t route);
// Act on the same candidate targets that was touched; slots 0..2 or previous/next.
bool candidate_action(uint32_t seen, unsigned action);
bool candidate_commit_pending(void);
void candidate_drop(hid_route_t route);
void candidate_receive(hid_route_t route, const uint8_t *payload, size_t size);
// 'seen' is zero initially. New visible bitmaps are copied only on a change.
bool candidate_snapshot(uint32_t *seen, uint32_t *action_seen, bool *visible, bool *actionable, uint8_t out[CANDIDATE_STRIP_BYTES]);

void device_link_view(uint32_t owner,unsigned page);
void device_link_preview(uint32_t owner,const char *text);
void device_link_enable(bool enabled);
uint32_t device_link_field(void);
typedef enum {
    LINK_OFFLINE, LINK_NO_RECEIVER, LINK_NO_TARGET, LINK_READY, LINK_MANUAL, LINK_CHANGED
} device_link_state_t;
device_link_state_t device_link_status(uint32_t owner,bool draft);
bool device_link_enqueue(uint32_t field,const char *text);
bool device_link_delayed(void);
bool device_link_can_restore(void);
void device_link_text_report(hid_route_t route,uint8_t out[DEVICE_TEXT_BYTES]);
bool device_link_recover(char text[DEVICE_TEXT_MAX+1]);
unsigned device_link_queued(void);
bool device_link_pending(void);
