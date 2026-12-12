#include "candidate_strip.h"

#ifdef FLICK_CANDIDATE_HOST_TEST
extern int64_t esp_timer_get_time(void);
#define LOCK()
#define UNLOCK()
#else
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
static portMUX_TYPE mutex = portMUX_INITIALIZER_UNLOCKED;
#define LOCK() portENTER_CRITICAL(&mutex)
#define UNLOCK() portEXIT_CRITICAL(&mutex)
#endif

typedef struct {
    uint32_t epoch, token, base_version;
    int64_t progress_us;
    uint16_t size, used, crc, decoded_size;
    bool actionable, wait_commit;
    uint8_t frame, codec, chunk;
    uint8_t encoded[CANDIDATE_STRIP_BYTES], decoded[CANDIDATE_STRIP_BYTES];
} reception_t;

// USB and BLE each deliver packets serially on their own task. Decode and CRC
// outside the cross-core lock. A route epoch invalidates any in-flight frame.
// Candidate frames are decoded on task context and do not need DMA memory.
#ifdef ESP_PLATFORM
#include "esp_attr.h"
static EXT_RAM_BSS_ATTR reception_t usb_rx, ble_rx;
#else
static reception_t usb_rx, ble_rx;
#endif
static hid_route_t selected;
static uint32_t epoch, version = 1, action_version = 1;
static uint8_t published[CANDIDATE_STRIP_BYTES], published_id;
static bool shown, published_choices, published_editor;
static uint16_t published_crc;
static uint32_t published_token;
extern bool hid_candidate_publish(hid_route_t route, const uint8_t payload[CANDIDATE_ACTION_BYTES]);
static bool wait_commit;
static uint32_t pending_token;
static uint16_t pending_sequence;
static int64_t pending_until;
static int64_t expires_us;
static const int64_t lifetime_us = 1800000;

// The same numbered, read-only feature is polled on USB and BLE. The
// receiver supplies a fresh focus cookie per editor. Queued text never migrates.
typedef struct {
    uint32_t field;
    uint16_t seq;
    int64_t queued_at;
    hid_route_t route;
    char text[DEVICE_TEXT_MAX+1];
} device_commit_t;
static device_commit_t commits[4];
// An ambiguous commit belongs to the old field. Keep it available through
// Restore, separately from the stream delivered to the current field.
enum { RECOVERY_CAP=8 };
static char held[RECOVERY_CAP][DEVICE_TEXT_MAX+1];
static unsigned first_held,held_count;
static int64_t web_until,native_until;
static device_commit_t preview;
static bool preview_offered, requested_preview;
static unsigned head,count;
static void hold_commits(void)
{
    while (count) {
        strcpy(held[(first_held+held_count)%RECOVERY_CAP],commits[head].text);
        ++held_count;
        head=(head+1)%4;
        --count;
    }
}
static uint16_t next_seq;
static uint16_t allocate_seq(void)
{
    if (!++next_seq) ++next_seq;
    return next_seq;
}
void device_link_preview(uint32_t owner,const char *text)
{
    LOCK();
    if (preview.field!=owner || strcmp(preview.text,text)) {
        if (!owner || owner!=preview.field) preview_offered=false;
        preview.field=owner;preview.route=selected;
        preview.seq=allocate_seq();
        strcpy(preview.text,text);
    }
    UNLOCK();
}
static uint32_t field;
static int64_t field_seen;
static bool polled;
static bool receiver_fresh(int64_t now)
{
    return polled && now-field_seen<1200000;
}
static uint32_t view_field;
static unsigned view_page;

void device_link_view(uint32_t owner,unsigned page)
{
    LOCK();view_field=owner;view_page=page;UNLOCK();
}
static uint32_t requested_field;
static uint16_t requested_seq;
static uint8_t requested_offset;
static bool local_enabled;
void device_link_enable(bool enabled)
{
    LOCK();local_enabled=enabled;field=0;polled=false;UNLOCK();
}
uint32_t device_link_field(void)
{
    int64_t now=esp_timer_get_time();
    LOCK();uint32_t result=receiver_fresh(now) ? field : 0;UNLOCK();return result;
}
device_link_state_t device_link_status(uint32_t owner,bool draft)
{
    int64_t now=esp_timer_get_time();
    LOCK();
    device_link_state_t result=LINK_READY;
    if (!local_enabled || selected==HID_ROUTE_NONE) result=LINK_OFFLINE;
    else if (!receiver_fresh(now)) result=LINK_NO_RECEIVER;
    else if (!field) result=LINK_NO_TARGET;
    else if (draft && (owner!=field || preview.route!=selected))
        result=preview_offered ? LINK_CHANGED : LINK_MANUAL;
    UNLOCK();
    return result;
}
unsigned device_link_queued(void)
{
    LOCK();unsigned n=count+held_count;UNLOCK();return n;
}
bool device_link_pending(void)
{
    LOCK();bool pending=count!=0;UNLOCK();return pending;
}
bool device_link_enqueue(uint32_t expected,const char *text)
{
    size_t n=strlen(text);
    if (!n || n>DEVICE_TEXT_MAX) return false;
    int64_t now=esp_timer_get_time();
    LOCK();
    bool moved=preview_offered && (preview.field!=expected || preview.route!=selected);
    if (!expected || expected!=field || !receiver_fresh(now) || count==4 || held_count+count>=RECOVERY_CAP ||
        (count && (commits[head].field!=field || commits[head].route!=selected))) {UNLOCK();return false;}
    device_commit_t *c=&commits[(head+count)%4];
    memset(&preview,0,sizeof preview);
    preview_offered=false;
    // A displayed draft whose focus was lost can only be recovered by the
    // user. No receiver may insert that entire draft at the new caret.
    c->seq=allocate_seq();c->queued_at=now;c->field=moved ? 0 : field;c->route=selected;
    memcpy(c->text,text,n+1);++count;
    if (moved) hold_commits();
    UNLOCK();return true;
}
static bool can_restore(int64_t now)
{
    if (!count) return held_count!=0;
    return !receiver_fresh(now) || !field || commits[head].field!=field || commits[head].route!=selected;
}
bool device_link_delayed(void)
{
    int64_t now=esp_timer_get_time();
    LOCK();bool delayed=count && now-commits[head].queued_at>=650000;UNLOCK();return delayed;
}
bool device_link_can_restore(void)
{
    int64_t now=esp_timer_get_time();
    LOCK();bool ok=can_restore(now);UNLOCK();return ok;
}

void device_link_text_report(hid_route_t route,uint8_t out[DEVICE_TEXT_BYTES])
{
    memset(out,0,DEVICE_TEXT_BYTES);
    LOCK();
    const device_commit_t *c=requested_preview ? &preview : &commits[head];
    if((requested_preview ? preview_offered : count!=0) && field && local_enabled && selected==route && c->route==route && c->field==field &&
       field==requested_field && c->seq==requested_seq && requested_offset<strlen(c->text)) {
        size_t left=strlen(c->text)-requested_offset;
        unsigned n=left<DEVICE_TEXT_CHUNK ? left : DEVICE_TEXT_CHUNK;
        candidate_put32(out,field);
        out[4]=c->seq;out[5]=c->seq>>8;out[6]=requested_offset;out[7]=n;
        memcpy(out+DEVICE_TEXT_HEADER,c->text+requested_offset,n);
    }
    UNLOCK();
}
bool device_link_recover(char text[DEVICE_TEXT_MAX+1])
{
    int64_t now=esp_timer_get_time();
    LOCK();
    if (!can_restore(now)) {UNLOCK();return false;}
    hold_commits();
    strcpy(text,held[first_held]);
    held[first_held][0]=0;
    first_held=(first_held+1)%RECOVERY_CAP;
    --held_count;
    UNLOCK();return true;
}
static void hide(void)
{
    if (shown) {
        shown = false;
        action_version = ++version;
    }
}

void candidate_set_route(hid_route_t route)
{
    LOCK();
    if (selected != route) {
        selected = route;
        ++epoch;
        field=0;polled=false;
        web_until=native_until=0;
        hold_commits();
        pending_until = 0;
        hide();
    }
    UNLOCK();
}

void candidate_drop(hid_route_t route)
{
    LOCK();
    if (route == selected) {
        ++epoch;
        field=0;polled=false;
        web_until=native_until=0;
        hold_commits();
        pending_until = 0;
        hide();
    }
    UNLOCK();
}

void candidate_receive(hid_route_t route, const uint8_t *p, size_t size)
{
    if (!p || size != CANDIDATE_PAYLOAD || (route != HID_ROUTE_USB && route != HID_ROUTE_BLE)) return;
    bool web_chunk=route==HID_ROUTE_USB && p[0]==DEVICE_WEB_CHUNK;
    bool web=route==HID_ROUTE_USB && (web_chunk || (p[0]>=CANDIDATE_BEGIN && p[14]==DEVICE_WEB_MARK));
    // Identify extended frames even when the panel is asleep or showing the pad.
    if (p[0] == CANDIDATE_QUERY) {
        uint8_t reply[CANDIDATE_ACTION_BYTES] = {0};
        memcpy(reply, p+1, sizeof(uint32_t));
        if (web) reply[5]=DEVICE_WEB_MARK;
        reply[4] = CANDIDATE_CAP_PATCH | CANDIDATE_CAP_COLUMNS | CANDIDATE_CAP_READING | CANDIDATE_CAP_COMMIT_ACK | DEVICE_CAP_LOCAL | DEVICE_CAP_INLINE_EDITOR;
        reply[7] = CANDIDATE_CAPABILITY_MARK;
        hid_candidate_publish(route, reply);
        return;
    }
    int64_t now = esp_timer_get_time();
    LOCK();
    if (route != selected) { UNLOCK(); return; }
    // The browser may still report hasFocus() after the user switches apps.
    // Only the native receiver can tell which application the OS has activated.
    // Its veto expires automatically so a browser alone works without a helper.
    if (route==HID_ROUTE_USB) {
        if (!web && p[0]==DEVICE_POLL && p[7]==DEVICE_META) {
            if (p[13]==DEVICE_NATIVE_FOCUS) {
                native_until=now+350000;
                if (web_until) { web_until=0; field=0; polled=false; ++epoch; hide(); }
            } else if (p[13]==DEVICE_BROWSER_FOCUS) native_until=0;
        }
        if (web && now<native_until) { UNLOCK();return; }
        if (web_until && now>=web_until) {
            web_until=0; field=0; polled=false; ++epoch; hide();
        }
        if (web && p[0]==DEVICE_POLL && p[7]==DEVICE_META) {
            if (!candidate_u32(p+1)) {
                if (web_until) {
                    web_until=0; field=0; polled=false; ++epoch; hide();
                }
                UNLOCK();return;
            }
            if (!web_until) { ++epoch;hide(); }
            web_until=now+400000;
        }
        if (web!=(web_until!=0)) {UNLOCK();return;}
    }
    uint32_t current_epoch = epoch;
    if (p[0]==DEVICE_TEXT_REQUEST) {
        requested_preview=p[8]==DEVICE_PREVIEW_QUERY;
        requested_field=candidate_u32(p+1);requested_seq=p[5] | ((uint16_t)p[6]<<8);requested_offset=p[7];
        UNLOCK();return;
    }
    if (p[0]==DEVICE_POLL || p[0]==DEVICE_ACK || p[0]==DEVICE_CONFLICT) {
        uint32_t owner=candidate_u32(p+1);
        uint16_t seq=p[5] | (uint16_t)p[6]<<8;
        uint8_t index=p[7], reply[8]={0};
        if (!local_enabled) {UNLOCK();return;}
        if (p[0]==DEVICE_POLL) {
            field=owner;field_seen=now;polled=true;
            // Never replay an uncertain insertion into another field. A host
            // that cannot verify its edit must not starve future drafts either.
            if (count && index==DEVICE_META &&
                ((owner && owner!=commits[head].field) || now-commits[head].queued_at>=2000000))
                hold_commits();
        }
        device_commit_t *c=count ? &commits[head] : NULL;
        if (c && c->field==owner && c->route==route && owner) {
            if (p[0]==DEVICE_CONFLICT && seq==c->seq) hold_commits();
            else if (p[0]==DEVICE_ACK && seq==c->seq) {head=(head+1)%4;--count;}
            else if (p[0]==DEVICE_POLL) {
                size_t n=strlen(c->text);
                reply[0]=c->seq;reply[1]=c->seq>>8;
                if (index==DEVICE_META) reply[3]=n;
                else if (seq==c->seq && 4u*index<n) {
                    size_t left=n-4u*index;
                    memcpy(reply+3,c->text+4u*index,left<4 ? left : 4);
                } else reply[0]=reply[1]=0;
            }
        }
        bool draft=p[0]==DEVICE_POLL && p[12]==DEVICE_PREVIEW_QUERY && !count &&
                   owner && owner==preview.field && preview.route==route && preview.seq &&
                   (index!=DEVICE_META || seq!=preview.seq) && (preview.text[0] || preview_offered);
        if (draft) {
            preview_offered=true;
            size_t len=strlen(preview.text);
            if (index==DEVICE_META || (seq==preview.seq && 4u*index<len)) {
                reply[0]=preview.seq;reply[1]=preview.seq>>8;
                if (index==DEVICE_META) reply[3]=len;
                else {
                    size_t left=len-4u*index;
                    memcpy(reply+3,preview.text+4u*index,left<4 ? left : 4);
                }
            }
        }
        if (index==DEVICE_META) {
            memcpy(reply+4,p+8,3);
            if(!reply[0] && !reply[1] && owner && owner==view_field && p[11]==DEVICE_VIEW_QUERY)
                reply[3]=view_page;
        }
        reply[2]=index;reply[7]=draft ? DEVICE_PREVIEW_REPLY : DEVICE_REPLY;
        UNLOCK();
        if (p[0]==DEVICE_POLL) hid_candidate_publish(route,reply);
        return;
    }
    if (p[0] == CANDIDATE_DONE) {
        if (candidate_u32(p+1)==pending_token && (uint16_t)(p[5] | (p[6]<<8))==pending_sequence)
            pending_until=0;
        UNLOCK();
        return;
    }
    if (p[0] == CANDIDATE_STATUS) {
        uint8_t reply[CANDIDATE_ACTION_BYTES] = {0};
        candidate_put32(reply, published_token);
        reply[4] = published_crc; reply[5] = published_crc >> 8;
        reply[6] = shown && now < expires_us;
        reply[7] = 0xb2;
        UNLOCK();
        hid_candidate_publish(route, reply);
        return;
    }
    if (p[0] == CANDIDATE_CLEAR) {
        ++epoch;
        hide();
        UNLOCK();
        return;
    }
    if (p[0] == CANDIDATE_KEEP) {
        if (shown && now >= expires_us) hide();
        if (shown && published_id == p[1]) expires_us = now + lifetime_us;
        UNLOCK();
        return;
    }
    UNLOCK();

    reception_t *r = route == HID_ROUTE_USB ? &usb_rx : &ble_rx;
    if (p[0] == CANDIDATE_BEGIN || p[0] == CANDIDATE_BEGIN_EDITOR) {
        r->size = 0;
        uint16_t len = (uint16_t)p[3] | ((uint16_t)p[4] << 8);
        const bool legacy = p[0] == CANDIDATE_BEGIN;
        if (!legacy && (p[11] & ~(CANDIDATE_HAS_CHOICES | CANDIDATE_WAIT_COMMIT))) return;
        r->decoded_size = legacy ? CANDIDATE_LEGACY_BYTES : CANDIDATE_STRIP_BYTES;
        if (!len || len > r->decoded_size || p[2] > (legacy ? CANDIDATE_PACKBITS : CANDIDATE_COLUMNS_XOR)) return;
        if (p[2] == CANDIDATE_RAW && len != r->decoded_size) return;
        if (p[2] == CANDIDATE_PATCH || p[2] == CANDIDATE_COLUMNS_XOR) {
            uint16_t base_crc = (uint16_t)p[12] | ((uint16_t)p[13] << 8);
            LOCK();
            bool has_base = route == selected && epoch == current_epoch && shown &&
                            now < expires_us && published_editor && published_crc == base_crc;
            if (has_base) {
                r->base_version = version;
                memcpy(r->decoded, published, sizeof(published));
            }
            UNLOCK();
            if (!has_base) return;
        }
        r->wait_commit = !legacy && (p[11] & CANDIDATE_WAIT_COMMIT);
        r->actionable = legacy || (p[11] & CANDIDATE_HAS_CHOICES);
        r->epoch = current_epoch;
        r->progress_us = now;
        r->used = r->chunk = 0;
        r->size = len;
        r->token = candidate_u32(p+7);
        if (!r->token) { r->size = 0; return; }
        r->frame = p[1];
        r->codec = p[2];
        r->crc = (uint16_t)p[5] | ((uint16_t)p[6] << 8);
        return;
    }
    if (!r->size || r->epoch != current_epoch || (!web_chunk && p[1] != r->frame)) return;
    if (now - r->progress_us >= lifetime_us || (web_chunk ? p[1] : p[0]) != r->chunk) { r->size = 0; return; }
    size_t count = r->size - r->used;
    if (count > CANDIDATE_CHUNK) count = CANDIDATE_CHUNK;
    memcpy(r->encoded + r->used, p + 2, count);
    r->progress_us = now;
    r->used += count;
    r->chunk = (r->chunk + 1) % CANDIDATE_CHUNK_MOD;
    if (r->used != r->size) return;
    size_t encoded_len = r->size;
    r->size = 0;
    // Older helpers send the candidate row alone. Place it below an empty editor row.
    size_t offset = CANDIDATE_STRIP_BYTES - r->decoded_size;
    uint8_t *body = r->decoded + offset;
    if (r->codec == CANDIDATE_COLUMNS || r->codec == CANDIDATE_COLUMNS_XOR) {
        if (!candidate_unpack_columns(r->encoded, encoded_len, body, r->codec == CANDIDATE_COLUMNS_XOR)) return;
    } else if (r->codec == CANDIDATE_PATCH) {
        if (!candidate_apply_patch(r->encoded, encoded_len, body, r->decoded_size)) return;
    } else if (r->codec == CANDIDATE_PACKBITS) {
        if (!candidate_unpack(r->encoded, encoded_len, body, r->decoded_size)) return;
    } else {
        memcpy(body, r->encoded, r->decoded_size);
    }
    if (candidate_crc16(body, r->decoded_size) != r->crc) return;
    if (offset) memset(r->decoded, 0, offset);
    LOCK();
    if (selected == route && epoch == current_epoch &&
        ((r->codec != CANDIDATE_PATCH && r->codec != CANDIDATE_COLUMNS_XOR) || (shown && now < expires_us && version == r->base_version))) {
        // The host token identifies the words and their edit target. A repaint
        // of the editor above them must not invalidate a press in progress.
        bool target_changed = !shown || now >= expires_us || published_token != r->token ||
            published_choices != r->actionable || published_editor != (r->decoded_size == CANDIDATE_STRIP_BYTES);
        if (target_changed ||
            memcmp(published, r->decoded, sizeof(published)) != 0) {
            memcpy(published, r->decoded, sizeof(published));
            ++version;
            if (target_changed) action_version = version;
        }
        shown = true;
        published_id = r->frame;
        published_token = r->token;
        published_crc = r->crc;
        published_editor = r->decoded_size == CANDIDATE_STRIP_BYTES;
        published_choices = r->actionable;
        wait_commit = r->wait_commit;
        expires_us = now + lifetime_us;
    }
    UNLOCK();
}

bool candidate_commit_pending(void)
{
    int64_t now=esp_timer_get_time();
    LOCK();
    bool pending=now<pending_until;
    UNLOCK();
    return pending;
}

bool candidate_action(uint32_t seen, unsigned action)
{
    static uint16_t sequence;
    uint8_t packet[CANDIDATE_ACTION_BYTES] = {0};
    int64_t now = esp_timer_get_time();
    LOCK();
    if (now < pending_until || !shown || now >= expires_us || seen != action_version || action > CANDIDATE_NEWLINE ||
        (action == CANDIDATE_NEWLINE ? !published_editor : !published_choices)) {
        UNLOCK();
        return false;
    }
    hid_route_t route = selected;
    candidate_put32(packet, published_token);
    packet[4] = (uint8_t)action;
    ++sequence;
    packet[5] = (uint8_t)sequence;
    packet[6] = (uint8_t)(sequence >> 8);
    packet[7] = 0xa7;
    bool hold=wait_commit && action<CANDIDATE_PREVIOUS;
    if (hold) {
        pending_token=published_token;
        pending_sequence=sequence;
        pending_until=now+3500000; // Release input even if the helper exits mid-tap.
    }
    UNLOCK();
    if (hid_candidate_publish(route,packet)) return true;
    if (hold) {
        LOCK();
        if (pending_token==candidate_u32(packet) && pending_sequence==(uint16_t)(packet[5] | packet[6]<<8))
            pending_until=0;
        UNLOCK();
    }
    return false;
}

bool candidate_snapshot(uint32_t *seen, uint32_t *action_seen, bool *visible, bool *actionable, uint8_t out[CANDIDATE_STRIP_BYTES])
{
    int64_t now = esp_timer_get_time();
    LOCK();
    if (shown && now >= expires_us) hide();
    bool changed = *seen != version;
    if (changed) {
        *seen = version;
        *action_seen = action_version;
        *visible = shown;
        *actionable = shown && published_choices;
        if (shown) memcpy(out, published, sizeof(published));
    }
    UNLOCK();
    return changed;
}
