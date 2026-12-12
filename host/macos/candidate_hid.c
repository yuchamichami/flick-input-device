#include "candidate_hid.h"
#include "../../main/candidate_wire.h"
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/hid/IOHIDLib.h>
#include <time.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <stdio.h>
#include <unistd.h>

static IOHIDDeviceRef current;
static uint64_t registry_id;
static bool bluetooth, showing, editor_header, patch_supported, columns_supported, batch_supported, ack_supported;
static bool local_capable, inline_capable, text_capable;
static uint64_t next_handshake;
static uint64_t next_scan, next_poll;
static unsigned unanswered;
static _Atomic flick_connection_t connection;
static _Atomic bool open_failed;
static uint64_t retry_open;
bool candidate_hid_open_failed(void) { return atomic_load(&open_failed); }
flick_connection_t candidate_hid_connection(void) { return atomic_load(&connection); }
static unsigned view_page;
static uint32_t view_field;
unsigned device_hid_view_page(uint32_t field) { return field && field==view_field ? view_page : 0; }
bool device_hid_inline_editor(void) { return inline_capable && device_hid_local_mode(); }
static _Atomic bool local_active;
bool device_hid_local_mode(void) { return atomic_load(&local_active); }
static uint8_t frame;
static _Atomic uint32_t requested_generation;

uint32_t candidate_hid_invalidate(void)
{
    return atomic_fetch_add(&requested_generation, 1) + 1;
}
static uint8_t consumed[CANDIDATE_ACTION_BYTES];
static uint64_t last_full, last_write;
static uint32_t published_generation, published_token;
static bool published_choices;
static uint8_t previous_bitmap[CANDIDATE_STRIP_BYTES];
static uint16_t previous_crc;

// The serial transport owns one in-progress display frame. It must never
// monopolize the channel while an edit is waiting on the device.
static struct {
    uint8_t pixels[CANDIDATE_STRIP_BYTES],data[CANDIDATE_STRIP_BYTES];
    uint8_t header[CANDIDATE_PAYLOAD];
    uint32_t generation,token;
    size_t count,offset;
    bool started,delta,choices;
    uint16_t crc;
} tx;
static _Atomic uint8_t foreground;
void device_hid_browser_active(bool active)
{
    atomic_store(&foreground,active ? DEVICE_BROWSER_FOCUS : DEVICE_NATIVE_FOCUS);
}

static void forget_frame(void)
{
    tx.count=0;
    showing = false;
    last_full = last_write = 0;
    memset(previous_bitmap, 0, sizeof(previous_bitmap));
}

static void close_current(void)
{
    if (current) {
        IOHIDDeviceClose(current, kIOHIDOptionsTypeNone);
        CFRelease(current);
    }
    current = NULL;
    atomic_store(&connection,FLICK_WAITING);
    unanswered=0;
    next_poll=0;
    editor_header=false;
    view_field=view_page=0;
    text_capable=false;
    registry_id = 0;inline_capable=false;local_capable=false;atomic_store(&local_active,false);
    batch_supported = patch_supported = columns_supported = ack_supported = false;
    forget_frame();
}

static int number(IOHIDDeviceRef d, CFStringRef key)
{
    int value = 0;
    CFTypeRef n = IOHIDDeviceGetProperty(d, key);
    if (n && CFGetTypeID(n) == CFNumberGetTypeID())
        CFNumberGetValue(n, kCFNumberIntType, &value);
    return value;
}

static bool property_is(IOHIDDeviceRef d, CFStringRef key, CFStringRef value)
{
    CFTypeRef found = IOHIDDeviceGetProperty(d, key);
    return found && CFEqual(found, value);
}

static bool has_strip_output(IOHIDDeviceRef d)
{
    // Inspect the descriptor without installing an input callback or seizing
    // the keyboard. Recognize only our vendor page/application and output ID.
    const uint8_t signature[] = {0x06,0x00,0xff,0x09,0x01,0xa1,0x01,0x85,CANDIDATE_REPORT_ID,
        0x09,0x02,0x15,0x00,0x26,0xff,0x00,0x75,0x08,0x95,CANDIDATE_PAYLOAD,0x91,0x02,0x85,CANDIDATE_ACTION_ID,0x09,0x03,0x95,CANDIDATE_ACTION_BYTES,0xb1,0x02,0xc0};
    CFTypeRef data = IOHIDDeviceGetProperty(d, CFSTR(kIOHIDReportDescriptorKey));
    if (!data || CFGetTypeID(data) != CFDataGetTypeID()) return false;
    const uint8_t *bytes = CFDataGetBytePtr((CFDataRef)data);
    size_t len = (size_t)CFDataGetLength((CFDataRef)data);
    for (size_t i = 0; i + sizeof(signature) <= len; ++i)
        if (memcmp(bytes+i, signature, sizeof(signature)) == 0) return true;
    return false;
}

static bool write_packet(const uint8_t payload[CANDIDATE_PAYLOAD])
{
    if (!current) return false;
    // Apple requires the numbered report ID both here and as the first byte.
    uint8_t wire[1+CANDIDATE_PAYLOAD] = {CANDIDATE_REPORT_ID};
    memcpy(wire+1, payload, CANDIDATE_PAYLOAD);
    return IOHIDDeviceSetReport(current, kIOHIDReportTypeOutput, CANDIDATE_REPORT_ID,
                                wire, sizeof(wire)) == kIOReturnSuccess;
}

// Keep the existing CRC-checked records in wire order, including BEGIN.
typedef struct {
    uint8_t id, count;
    uint8_t records[CANDIDATE_BATCH_COUNT][CANDIDATE_PAYLOAD];
} batch_report_t;

static bool write_batch(batch_report_t *batch)
{
    if (!current || !batch->count) return false;
    batch->id = CANDIDATE_BATCH_ID;
    return IOHIDDeviceSetReport(current, kIOHIDReportTypeOutput, CANDIDATE_BATCH_ID,
                                (const uint8_t *)batch, sizeof(*batch)) == kIOReturnSuccess;
}

static bool read_feature(uint8_t out[CANDIDATE_ACTION_BYTES])
{
    uint8_t raw[1+CANDIDATE_ACTION_BYTES] = {CANDIDATE_ACTION_ID};
    CFIndex size = sizeof(raw);
    if (!current || IOHIDDeviceGetReport(current, kIOHIDReportTypeFeature, CANDIDATE_ACTION_ID,
                                         raw, &size) != kIOReturnSuccess) return false;
    if (size == sizeof(raw) && raw[0] == CANDIDATE_ACTION_ID) memcpy(out, raw+1, sizeof(raw)-1);
    else if (size == CANDIDATE_ACTION_BYTES) memcpy(out, raw, CANDIDATE_ACTION_BYTES);
    else return false;
    return true;
}

static bool supports_editor_header(bool batch)
{
    uint32_t nonce = arc4random();
    uint8_t ask[CANDIDATE_PAYLOAD] = {CANDIDATE_QUERY};
    candidate_put32(ask+1, nonce);
    if (batch) {
        batch_report_t request = {.count = 1};
        memcpy(request.records[0], ask, sizeof(ask));
        if (!write_batch(&request)) return false;
    } else if (!write_packet(ask)) return false;
    for (int i = 0; i < 4; ++i) {
        if (i) usleep(bluetooth ? 30000 : 8000);
        uint8_t reply[CANDIDATE_ACTION_BYTES];
        if (read_feature(reply) && reply[7] == CANDIDATE_CAPABILITY_MARK &&
            candidate_u32(reply) == nonce) {
            local_capable=(reply[4]&DEVICE_CAP_LOCAL)!=0;
            atomic_store(&local_active,local_capable);
            inline_capable=(reply[4]&DEVICE_CAP_INLINE_EDITOR)!=0;
            ack_supported = (reply[4] & CANDIDATE_CAP_COMMIT_ACK) != 0;
            columns_supported = (reply[4] & CANDIDATE_CAP_COLUMNS) != 0;
            patch_supported = (reply[4] & CANDIDATE_CAP_PATCH) != 0;
            return true;
        }
    }
    return false;
}

// A data cable takes priority over the BLE instance of the same board. Never
// pick arbitrarily between two matching prototypes on the preferred transport.
static IOHIDDeviceRef find_device(uint64_t *found_id, int *found_rank)
{
    CFMutableDictionaryRef match = IOServiceMatching(kIOHIDDeviceKey);
    if (!match) return NULL;
    int vendor = 0x303a;
    CFNumberRef vid = CFNumberCreate(NULL, kCFNumberIntType, &vendor);
    const void *keys[] = {CFSTR(kIOHIDVendorIDKey)}, *values[] = {vid};
    CFDictionaryRef properties = CFDictionaryCreate(NULL, keys, values, 1,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(match, CFSTR(kIOPropertyMatchKey), properties);
    CFRelease(properties);
    CFRelease(vid);
    io_iterator_t iter = IO_OBJECT_NULL;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, match, &iter) != KERN_SUCCESS) return NULL;
    IOHIDDeviceRef best = NULL;
    uint64_t best_id = 0;
    int rank = 0;
    unsigned matches = 0;
    io_service_t service;
    while ((service = IOIteratorNext(iter))) {
        IOHIDDeviceRef device = IOHIDDeviceCreate(NULL, service);
        uint64_t id = 0;
        IORegistryEntryGetRegistryEntryID(service, &id);
        IOObjectRelease(service);
        if (!device) continue;
        int pid = number(device, CFSTR(kIOHIDProductIDKey));
        int score = 0;
        if (pid == 0x4005 && property_is(device, CFSTR(kIOHIDProductKey), CFSTR("Flick Kana USB")) &&
            property_is(device, CFSTR(kIOHIDTransportKey), CFSTR("USB"))) score = 2;
        if (pid == 0x4004 && property_is(device, CFSTR(kIOHIDProductKey), CFSTR("Flick Kana")) &&
            property_is(device, CFSTR(kIOHIDTransportKey), CFSTR("Bluetooth Low Energy"))) score = 1;
        if (!id || !score || score < rank || !has_strip_output(device)) { CFRelease(device); continue; }
        if (score == rank) { ++matches; CFRelease(device); continue; }
        if (best) CFRelease(best);
        best = device;
        best_id = id;
        rank = score;
        matches = 1;
    }
    IOObjectRelease(iter);
    if (matches != 1) {
        if (best) CFRelease(best);
        return NULL;
    }
    *found_id = best_id;
    *found_rank = rank;
    return best;
}

bool candidate_hid_available(void)
{
    uint64_t id;
    int rank;
    IOHIDDeviceRef d = find_device(&id, &rank);
    if (!d) return false;
    CFRelease(d);
    return true;
}

static void negotiate_reports(void)
{
    batch_supported = bluetooth && number(current, CFSTR(kIOHIDMaxOutputReportSizeKey)) >= CANDIDATE_BATCH_BYTES &&
                      supports_editor_header(true);
    editor_header = batch_supported || supports_editor_header(false);
    next_handshake=clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW)+1000000000ULL;
    if (getenv("FLICK_CANDIDATE_DIAG"))
        fprintf(stderr,"editor-link route=%s header=%d batch=%d local=%d text=%d\n",
                bluetooth ? "BLE" : "USB",editor_header,batch_supported,local_capable,text_capable);
}

static bool select_device(void)
{
    if (clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW)<retry_open) return false;
    uint64_t best_id;
    int rank;
    IOHIDDeviceRef best = find_device(&best_id, &rank);
    if (!best) { close_current(); return false; }
    if (current && best_id == registry_id) {
        CFRelease(best);
        // macOS can expose the same BLE registry entry before encrypted HID
        // reports become usable. A missed first reply must not disable text forever.
        if (!editor_header && clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW)>=next_handshake)
            negotiate_reports();
        return true;
    }
    if (current && showing) {
        const uint8_t clear[CANDIDATE_PAYLOAD] = {CANDIDATE_CLEAR};
        write_packet(clear);
    }
    close_current();
    IOReturn rc=IOHIDDeviceOpen(best,kIOHIDOptionsTypeNone);
    atomic_store(&open_failed,rc!=kIOReturnSuccess);
    if (rc!=kIOReturnSuccess) {
        if (getenv("FLICK_CANDIDATE_DIAG")) fprintf(stderr,"editor-open failed %08x\n",(unsigned)rc);
        retry_open=clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW)+1500000000ULL;
        CFRelease(best); return false;
    }
    current = best;
    registry_id = best_id;
    bluetooth = rank == 1;
    text_capable=number(best,CFSTR(kIOHIDMaxFeatureReportSizeKey))>=DEVICE_TEXT_BYTES;
    negotiate_reports();
    return true;
}

static void clear_frame(void)
{
    const uint8_t packet[CANDIDATE_PAYLOAD] = {CANDIDATE_CLEAR};
    if (!write_packet(packet)) close_current();
    else forget_frame();
}

static bool renew_frame(uint64_t now)
{
    const uint8_t keep[CANDIDATE_PAYLOAD] = {CANDIDATE_KEEP, frame};
    if (!write_packet(keep)) { close_current(); return false; }
    last_write = now;
    return true;
}

static bool prepare_frame(const uint8_t bitmap[CANDIDATE_STRIP_BYTES], uint32_t token, bool has_choices, uint32_t generation)
{
    if (!bitmap || generation != atomic_load(&requested_generation) || !select_device()) return false;
    if (showing && published_generation != generation) {
        clear_frame();
        if (!current) return false;
    }
    // Previously flashed devices have one 64px row. While waiting for a cable,
    // show the editor there between conversions and keep their candidate taps.
    bool compact = !editor_header;
    size_t size = compact ? CANDIDATE_LEGACY_BYTES : CANDIDATE_STRIP_BYTES;
    uint8_t old_row[CANDIDATE_LEGACY_BYTES];
    if (compact) {
        if (has_choices) bitmap += CANDIDATE_STRIP_BYTES - CANDIDATE_LEGACY_BYTES;
        else {
            memset(old_row, 0, sizeof(old_row));
            size_t stride = CANDIDATE_STRIP_WIDTH / 8;
            memcpy(old_row + stride * ((CANDIDATE_CHOICES_HEIGHT-CANDIDATE_CONTEXT_HEIGHT)/2),
                   bitmap, stride*CANDIDATE_CONTEXT_HEIGHT);
            bitmap = old_row;
        }
    }
    uint8_t encoded[CANDIDATE_STRIP_BYTES], patch[CANDIDATE_STRIP_BYTES];
    size_t count = candidate_pack(bitmap, size, encoded, sizeof(encoded));
    uint8_t codec = CANDIDATE_RAW;
    const uint8_t *data = bitmap;
    if (count && count < size) {
        codec = CANDIDATE_PACKBITS;
        data = encoded;
    } else count = size;
    uint64_t now = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
    bool allow_delta = patch_supported && showing && last_full && now-last_full < 3000000000ULL &&
                       now-last_write < 1400000000ULL;
    if (allow_delta) {
        size_t delta = candidate_pack_patch(previous_bitmap, bitmap, size, patch, count-1);
        if (delta && delta < count) {
            codec = CANDIDATE_PATCH;
            data = patch;
            count = delta;
        }
    }
    uint8_t packed_columns[CANDIDATE_STRIP_BYTES];
    if (columns_supported && !compact) {
        size_t n = candidate_pack_columns(bitmap, allow_delta ? previous_bitmap : NULL, packed_columns, count-1);
        if (n) {
            data = packed_columns;
            count = n;
            codec = allow_delta ? CANDIDATE_COLUMNS_XOR : CANDIDATE_COLUMNS;
        }
    }
    bool is_delta = codec == CANDIDATE_PATCH || codec == CANDIDATE_COLUMNS_XOR;
    uint16_t crc = candidate_crc16(bitmap, size);
    uint8_t next = (uint8_t)(frame+1);
    uint8_t packet[CANDIDATE_PAYLOAD] = {compact ? CANDIDATE_BEGIN : CANDIDATE_BEGIN_EDITOR, next,
        codec, (uint8_t)count, (uint8_t)(count>>8), (uint8_t)crc, (uint8_t)(crc>>8)};
    packet[11] = has_choices ? CANDIDATE_HAS_CHOICES : 0;
    if (has_choices && ack_supported) packet[11] |= CANDIDATE_WAIT_COMMIT;
    if (is_delta) {
        packet[12] = (uint8_t)previous_crc;
        packet[13] = (uint8_t)(previous_crc>>8);
    }
    candidate_put32(packet+7, token);
    memcpy(tx.pixels,bitmap,size);
    memcpy(tx.data,data,count);
    memcpy(tx.header,packet,sizeof packet);
    tx.started=false; tx.offset=0; tx.count=count;
    tx.generation=generation; tx.token=token; tx.crc=crc;
    tx.delta=is_delta; tx.choices=has_choices;
    return true;
}

static bool pump_frame(uint64_t budget)
{
    const uint64_t start=clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
    if (!current || !tx.count) return false;
    do {
        if (tx.generation!=atomic_load(&requested_generation)) {
            tx.count=0;return false;
        }
        uint64_t now=clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
        if (showing && now-last_write>=500000000ULL && !renew_frame(now)) return false;
        batch_report_t batch={0};
        unsigned limit=batch_supported ? CANDIDATE_BATCH_COUNT : 1;
        if (!tx.started) {
            memcpy(batch.records[batch.count++],tx.header,CANDIDATE_PAYLOAD);
            tx.started=true;
        }
        while(batch.count<limit && tx.offset<tx.count) {
            uint8_t *packet=batch.records[batch.count++];
            packet[0]=(tx.offset/CANDIDATE_CHUNK)%CANDIDATE_CHUNK_MOD;
            packet[1]=tx.header[1];
            size_t n=tx.count-tx.offset;
            if(n>CANDIDATE_CHUNK)n=CANDIDATE_CHUNK;
            memcpy(packet+2,tx.data+tx.offset,n);
            tx.offset+=n;
        }
        if (!(batch_supported ? write_batch(&batch) : write_packet(batch.records[0]))) {
            close_current();return false;
        }
        if (tx.offset==tx.count) break;
        if (budget && (bluetooth || clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW)-start>=budget)) return false;
        if (bluetooth && !batch_supported) usleep(4000);
    } while (tx.offset<tx.count);
    if (tx.generation!=atomic_load(&requested_generation)) {clear_frame();return false;}
    frame=tx.header[1];
    showing=true;
    published_generation=tx.generation;
    published_token=tx.token;
    published_choices=tx.choices;
    last_write=clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
    if(!tx.delta) last_full=last_write;
    if(patch_supported){
        memcpy(previous_bitmap,tx.pixels,sizeof(previous_bitmap));
        previous_crc=tx.crc;
    }
    tx.count=0;
    return true;
}

bool candidate_hid_send(const uint8_t *bitmap,uint32_t token,bool choices,uint32_t generation)
{
    return prepare_frame(bitmap,token,choices,generation) && pump_frame(0);
}

bool candidate_hid_stream(const uint8_t *bitmap,uint32_t token,uint32_t generation)
{
    if (!bitmap || generation!=atomic_load(&requested_generation)) return false;
    if (!tx.count || tx.generation!=generation || tx.token!=token ||
        memcmp(bitmap,tx.pixels,CANDIDATE_STRIP_BYTES)) {
        tx.count=0;
        if (!prepare_frame(bitmap,token,false,generation)) return false;
    }
    return pump_frame(3500000ULL);
}

flick_feature_t candidate_hid_read_feature(unsigned *value,uint32_t *hash,uint16_t *sequence)
{
    uint8_t p[CANDIDATE_ACTION_BYTES];
    if (!current || !read_feature(p) || !memcmp(p,consumed,sizeof(consumed))) return FLICK_FEATURE_NONE;
    flick_feature_t kind;
    if (p[7]==CANDIDATE_READING_MARK && p[4]<=45) kind=FLICK_FEATURE_READING;
    else if (p[7]==0xa7 && p[4]<=CANDIDATE_NEWLINE) kind=FLICK_FEATURE_TAP;
    else return FLICK_FEATURE_NONE;
    memcpy(consumed,p,sizeof(consumed));
    *sequence=p[5] | (p[6]<<8);
    *value=p[4]; *hash=candidate_u32(p);
    return kind;
}

void candidate_hid_ack(uint32_t token,uint16_t sequence)
{
    if (!ack_supported) return;
    uint8_t packet[CANDIDATE_PAYLOAD]={CANDIDATE_DONE};
    candidate_put32(packet+1,token);
    packet[5]=sequence;
    packet[6]=sequence>>8;
    write_packet(packet);
}

bool candidate_hid_keepalive(void)
{
    if (!select_device() || !showing) return false;
    uint64_t now = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
    if (published_generation != atomic_load(&requested_generation) || now-last_write > 1400000000ULL) {
        last_full = 0;
        return false;
    }
    if (batch_supported && !published_choices) {
        // Check the displayed image on renewal. A successful HID write alone
        // does not prove that the board accepted this frame's delta base.
        // Only query on a text-only frame; the feature is shared with taps.
        batch_report_t check = {.count=2};
        check.records[0][0]=CANDIDATE_KEEP;
        check.records[0][1]=frame;
        check.records[1][0]=CANDIDATE_STATUS;
        uint8_t reply[CANDIDATE_ACTION_BYTES];
        if (!write_batch(&check) || !read_feature(reply) || reply[7]!=0xb2 || !reply[6] ||
            candidate_u32(reply)!=published_token || (reply[4] | (reply[5]<<8))!=previous_crc) {
            last_full=0;
            return false;
        }
        last_full=last_write=clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
        return true;
    }
    if (now-last_full > 5000000000ULL) {
        last_full=0;
        return false;
    }
    return renew_frame(now);
}

void candidate_hid_clear(void)
{
    // Clearing the screen does not change the connection. Reuse its negotiated
    // report size when the next focused field becomes readable.
    tx.count=0;
    if (current && showing) clear_frame();
}

void candidate_hid_disconnect(void)
{
    candidate_hid_clear();
    close_current();
    next_scan=0;
    retry_open=0;
    atomic_store(&open_failed,false);
    memset(consumed,0,sizeof consumed);
}

static bool read_text_chunks(uint32_t field,uint16_t seq,size_t len,uint8_t *text,bool draft)
{
    uint8_t ask[CANDIDATE_PAYLOAD]={DEVICE_TEXT_REQUEST};
    candidate_put32(ask+1,field);
    ask[5]=seq;ask[6]=seq>>8;ask[8]=draft ? DEVICE_PREVIEW_QUERY : 0;
    for(size_t at=0;at<len;at+=DEVICE_TEXT_CHUNK) {
        ask[7]=at;
        if(!write_packet(ask)) return false;
        size_t n=len-at<DEVICE_TEXT_CHUNK ? len-at : DEVICE_TEXT_CHUNK;
        for(unsigned i=0;;i++) {
            uint8_t raw[DEVICE_TEXT_BYTES+1]={DEVICE_TEXT_REPORT};
            CFIndex size=sizeof(raw);
            if(IOHIDDeviceGetReport(current,kIOHIDReportTypeFeature,DEVICE_TEXT_REPORT,raw,&size)!=kIOReturnSuccess)
                return false;
            const uint8_t *r=size==sizeof(raw) && raw[0]==DEVICE_TEXT_REPORT ? raw+1 :
                             size==DEVICE_TEXT_BYTES ? raw : NULL;
            if(r && candidate_u32(r)==field && r[4]==ask[5] && r[5]==ask[6] &&
               r[6]==at && r[7]==n) {memcpy(text+at,r+DEVICE_TEXT_HEADER,n);break;}
            if(i==3) return false;
            usleep(bluetooth?8000:1000);
        }
    }
    text[len]=0;
    return true;
}

bool device_hid_text(uint32_t field,bool previews,uint16_t seen_preview,bool *draft,uint16_t *seq,uint8_t text[DEVICE_TEXT_MAX+1])
{
    uint64_t now=clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
    if (now>=next_scan) {
        next_scan=now+500000000ULL;
        if (!select_device()) return false;
    }
    if (!current || !local_capable || now<next_poll) return false;
    uint8_t ask[CANDIDATE_PAYLOAD]={DEVICE_POLL},reply[8];
    candidate_put32(ask+1,field);
    ask[5]=seen_preview;ask[6]=seen_preview>>8;
    ask[7]=DEVICE_META;ask[11]=DEVICE_VIEW_QUERY;ask[12]=previews ? DEVICE_PREVIEW_QUERY : 0;
    if (!bluetooth) ask[13]=atomic_load(&foreground);
    arc4random_buf(ask+8,3);
    if (!write_packet(ask)) { close_current(); return false; }
    for (int i=0;;i++) {
        if (read_feature(reply) && (reply[7]==DEVICE_REPLY || (ask[12] && reply[7]==DEVICE_PREVIEW_REPLY)) && reply[2]==DEVICE_META &&
            !memcmp(reply+4,ask+8,3)) break;
        if (i==(bluetooth ? 9 : 2)) {
            // Pad mode and display sleep intentionally ignore text requests.
            // Keep the draft span but force an absolute redraw on wake.
            if (++unanswered>=3) {
                atomic_store(&connection,FLICK_WAITING);
                forget_frame();
                next_poll=clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW)+(bluetooth ? 130000000ULL : 48000000ULL);
            }
            return false;
        }
        usleep(bluetooth?9000:1500);
    }
    atomic_store(&local_active,true);
    unanswered=0;
    atomic_store(&connection,bluetooth ? FLICK_BLE : FLICK_USB);
    if (getenv("FLICK_CANDIDATE_DIAG")) {
        static uint64_t logged;
        if (now>=logged) {
            fprintf(stderr,"editor-poll route=%s target=%d preview=%d reply=%02x queued=%d\n",
                    bluetooth?"BLE":"USB",field!=0,previews,reply[7],(reply[0]|reply[1])!=0);
            logged=now+1000000000ULL;
        }
    }
    *seq=reply[0]|(uint16_t)reply[1]<<8;
    if(!*seq) {view_page=reply[3];view_field=field;return false;}
    *draft=reply[7]==DEVICE_PREVIEW_REPLY;
    size_t len=reply[3];
    if (*draft && seen_preview==*seq) return false;
    if (*draft && !len) {text[0]=0;return true;}
    if (!field || !*seq || !len || len>DEVICE_TEXT_MAX) return false;
    if(text_capable && read_text_chunks(field,*seq,len,text,*draft)) return true;
    if (!*draft) ask[12]=0;
    ask[5]=reply[0];ask[6]=reply[1];
    for (size_t at=0;at<len;at+=4) {
        ask[7]=at/4;
        if (!write_packet(ask)) return false;
        for (int i=0;;i++) {
            if (read_feature(reply) && reply[7]==(*draft ? DEVICE_PREVIEW_REPLY : DEVICE_REPLY) && reply[2]==ask[7] &&
                reply[0]==ask[5] && reply[1]==ask[6]) break;
            if (i==8) return false;
            usleep(bluetooth?9000:1500);
        }
        memcpy(text+at,reply+3,len-at<4?len-at:4);
    }
    text[len]=0;
    return true;
}
void device_hid_ack(uint32_t field,uint16_t seq)
{
    uint8_t p[CANDIDATE_PAYLOAD]={DEVICE_ACK};
    candidate_put32(p+1,field);p[5]=seq;p[6]=seq>>8;
    write_packet(p);
}

void device_hid_conflict(uint32_t field,uint16_t seq)
{
    uint8_t p[CANDIDATE_PAYLOAD]={DEVICE_CONFLICT};
    candidate_put32(p+1,field);p[5]=seq;p[6]=seq>>8;
    write_packet(p);
}
