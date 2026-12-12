#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// A numbered feature report fits one USB control buffer including its report ID.
enum { DEVICE_TEXT_REQUEST=0xf9, DEVICE_TEXT_REPORT=6, DEVICE_TEXT_BYTES=63,
       DEVICE_TEXT_HEADER=8, DEVICE_TEXT_CHUNK=DEVICE_TEXT_BYTES-DEVICE_TEXT_HEADER };
enum { DEVICE_CONFLICT=0xfa, DEVICE_POLL=0xf7, DEVICE_ACK=0xf8, DEVICE_REPLY=0xb3, DEVICE_META=255,
       DEVICE_TEXT_MAX=240, DEVICE_CAP_LOCAL=16, DEVICE_CAP_INLINE_EDITOR=32 };
// USB web clients mark control byte 14. Their chunks use [0xfb,index,data...]
// within the current BEGIN frame. No changes to native or BLE descriptors.
enum { DEVICE_WEB_MARK=0x57, DEVICE_WEB_CHUNK=0xfb,
       DEVICE_NATIVE_FOCUS=0x4e, DEVICE_BROWSER_FOCUS=0x42 };
#define CANDIDATE_STRIP_WIDTH 624
#define CANDIDATE_CONTEXT_HEIGHT 40
#define CANDIDATE_CHOICES_HEIGHT 64
#define CANDIDATE_STRIP_HEIGHT (CANDIDATE_CONTEXT_HEIGHT + CANDIDATE_CHOICES_HEIGHT)
#define CANDIDATE_LEGACY_BYTES (CANDIDATE_STRIP_WIDTH / 8 * CANDIDATE_CHOICES_HEIGHT)
#define CANDIDATE_STRIP_BYTES (CANDIDATE_STRIP_WIDTH / 8 * CANDIDATE_STRIP_HEIGHT)
enum {
    CANDIDATE_BATCH_ID = 5, CANDIDATE_BATCH_COUNT = 10,
    CANDIDATE_REPORT_ID = 3, CANDIDATE_PAYLOAD = 15, CANDIDATE_CHUNK = 13,
    CANDIDATE_BATCH_BYTES = 1 + CANDIDATE_BATCH_COUNT * CANDIDATE_PAYLOAD,
    CANDIDATE_ACTION_ID = 4, CANDIDATE_ACTION_BYTES = 8,
    CANDIDATE_PREVIOUS = 3, CANDIDATE_NEXT = 4, CANDIDATE_NEWLINE = 5, CANDIDATE_CHUNK_MOD = 240,
    CANDIDATE_BEGIN = 0xf0, CANDIDATE_CLEAR = 0xf1, CANDIDATE_KEEP = 0xf2,
    CANDIDATE_BEGIN_EDITOR = 0xf3, CANDIDATE_QUERY = 0xf4, CANDIDATE_STATUS = 0xf5, CANDIDATE_DONE = 0xf6,
    CANDIDATE_READING_MARK = 0xa8, CANDIDATE_CAPABILITY_MARK = 0xb1, CANDIDATE_CAP_PATCH = 1, CANDIDATE_CAP_COLUMNS = 2, CANDIDATE_CAP_READING = 4, CANDIDATE_CAP_COMMIT_ACK = 8,
    CANDIDATE_HAS_CHOICES = 1, CANDIDATE_WAIT_COMMIT = 2,
    CANDIDATE_RAW = 0, CANDIDATE_PACKBITS = 1, CANDIDATE_PATCH = 2, CANDIDATE_COLUMNS = 3, CANDIDATE_COLUMNS_XOR = 4
};

// Local-mode frames carry insertion geometry in the unused end of the choices band.
enum { INLINE_TAG_OFFSET=CANDIDATE_STRIP_BYTES-12, INLINE_LINE_BYTES=CANDIDATE_STRIP_WIDTH/8*CANDIDATE_CONTEXT_HEIGHT };
// Layout: "FKL1", little-endian field cookie, caret X (u16), alternate-line flag, prior line count. Prior lines follow the active line planes
// (newest first, each prefixed by its little-endian PackBits length).
#define INLINE_TAG "FKL1"
#define INLINE_NAV "NAV2"
enum { INLINE_NAV_OFFSET=INLINE_TAG_OFFSET-8, DEVICE_VIEW_QUERY=0x71, DEVICE_PREVIEW_QUERY=0x72, DEVICE_PREVIEW_REPLY=0xb4 };

// The companion verifies a suffix in the current editor against device input.
// No document content or raw key stream travels in this feature report.
static inline uint32_t flick_reading_hash(const char *utf8)
{
    uint32_t value=2166136261u;
    for (const unsigned char *p=(const unsigned char *)utf8; *p; ++p)
        value=(value ^ *p)*16777619u;
    return value;
}

static inline uint32_t candidate_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void candidate_put32(uint8_t *p, uint32_t v)
{
    for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (i * 8));
}

// CRC-16/CCITT-FALSE over the uncompressed bitmap.
static inline uint16_t candidate_crc16(const uint8_t *data, size_t len)
{
    uint16_t crc = 0xffff;
    while (len--) {
        crc ^= (uint16_t)*data++ << 8;
        for (unsigned b = 0; b < 8; ++b)
            crc = (uint16_t)((crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0));
    }
    return crc;
}

// PackBits: 0..127 copy n+1 bytes, 129..255 repeat one byte 257-n times.
// Byte 128 is reserved. A full frame must decode to exactly the display area.
static inline bool candidate_unpack(const uint8_t *src, size_t n, uint8_t *out, size_t expected)
{
    size_t at = 0, written = 0;
    while (at < n) {
        unsigned control = src[at++];
        if (control == 128) return false;
        size_t count = control < 128 ? control + 1 : 257 - control;
        if (count > expected - written) return false;
        if (control < 128) {
            if (count > n - at) return false;
            memcpy(out + written, src + at, count);
            at += count;
        } else {
            if (at == n) return false;
            memset(out + written, src[at++], count);
        }
        written += count;
    }
    return written == expected;
}

// Traverse each vertical byte-column in order. A new glyph then occupies a
// few contiguous runs; unchanged columns in an XOR frame compress to zeros.
static inline bool candidate_unpack_columns(const uint8_t *data, size_t size, uint8_t *out, bool delta)
{
    const size_t stride = CANDIDATE_STRIP_WIDTH / 8;
    if (size < 4) return false;
    size_t used = data[0] | ((size_t)data[1] << 8);
    size_t end = used + (data[2] | ((size_t)data[3] << 8));
    if (end > CANDIDATE_STRIP_BYTES) return false;
    if (!delta) memset(out, 0, CANDIDATE_STRIP_BYTES);
    size_t at = 4;
    while (at < size) {
        unsigned tag = data[at++];
        bool literal = tag < 128;
        size_t length = literal ? tag + 1 : 257 - tag;
        if (tag == 128 || length > end - used ||
            (literal ? length : 1) > size - at) return false;
        for (size_t i = 0; i < length; ++i, ++used) {
            size_t pos = (used % CANDIDATE_STRIP_HEIGHT) * stride + used / CANDIDATE_STRIP_HEIGHT;
            uint8_t value = data[at + (literal ? i : 0)];
            if (delta) out[pos] ^= value;
            else out[pos] = value;
        }
        at += literal ? length : 1;
    }
    return used == end;
}

static inline size_t candidate_run(const uint8_t *src, size_t n)
{
    size_t run = 1;
    while (run < n && run < 128 && src[run] == src[0]) ++run;
    return run;
}

// Returns zero if the compressed form does not fit; the host then uses raw.
static inline size_t candidate_pack(const uint8_t *src, size_t n, uint8_t *out, size_t capacity)
{
    size_t at = 0, written = 0;
    while (at < n) {
        size_t run = candidate_run(src + at, n - at);
        if (run >= 3) {
            if (capacity - written < 2) return 0;
            out[written++] = (uint8_t)(257 - run);
            out[written++] = src[at];
            at += run;
        } else {
            size_t start = at;
            do {
                ++at;
            } while (at < n && at - start < 128 && candidate_run(src + at, n - at) < 3);
            size_t count = at - start;
            if (capacity - written < count + 1) return 0;
            out[written++] = (uint8_t)(count - 1);
            memcpy(out + written, src + start, count);
            written += count;
        }
    }
    return written;
}

// Host encoder. Drop blank columns outside the text change before packing.
static inline size_t candidate_pack_columns(const uint8_t *image, const uint8_t *base,
                                            uint8_t *out, size_t capacity)
{
    if (capacity < 4) return 0;
    uint8_t columns[CANDIDATE_STRIP_BYTES];
    const size_t stride = CANDIDATE_STRIP_WIDTH / 8;
    size_t first = sizeof(columns), end = 0;
    for (size_t i = 0; i < sizeof(columns); ++i) {
        size_t pos = (i % CANDIDATE_STRIP_HEIGHT) * stride + i / CANDIDATE_STRIP_HEIGHT;
        columns[i] = image[pos] ^ (base ? base[pos] : 0);
        if (columns[i]) {
            if (!end) first = i;
            end = i + 1;
        }
    }
    if (!end) first = 0;
    size_t span = end - first;
    out[0] = (uint8_t)first; out[1] = first >> 8;
    out[2] = (uint8_t)span; out[3] = span >> 8;
    size_t n = candidate_pack(columns + first, span, out + 4, capacity - 4);
    return (n || !span) ? n + 4 : 0;
}

// Absolute byte offset (little endian), count, and 1..255 replacement bytes.
// Including up to three unchanged bytes between changes costs at most a record
// header and avoids an extra HID fragment. Zero indicates insufficient capacity.
static inline size_t candidate_pack_patch(const uint8_t *old, const uint8_t *next,
                                          size_t n, uint8_t *encoded, size_t capacity)
{
    if (!n || n > UINT16_MAX) return 0;
    size_t i = 0, used = 0;
    while (i < n) {
        while (i < n && old[i] == next[i]) ++i;
        if (i == n) break;
        size_t start = i, end = ++i;
        while (i < n && i - start < UINT8_MAX) {
            if (old[i] != next[i]) end = i + 1;
            else if (i - end >= 3) break;
            ++i;
        }
        size_t count = end - start;
        if (capacity - used < 3 + count) return 0;
        encoded[used++] = (uint8_t)start;
        encoded[used++] = (uint8_t)(start >> 8);
        encoded[used++] = (uint8_t)count;
        memcpy(encoded + used, next + start, count);
        used += count;
    }
    // An unchanged bitmap may still carry a new candidate action token.
    if (!used && capacity >= 4) {
        encoded[0] = encoded[1] = 0;
        encoded[2] = 1;
        encoded[3] = next[0];
        return 4;
    }
    return used;
}

// Apply only to a private copy of the validated base. A malformed record can
// leave the scratch buffer partially written; the caller discards it on error.
static inline bool candidate_apply_patch(const uint8_t *encoded, size_t n,
                                         uint8_t *bitmap, size_t bitmap_size)
{
    size_t i = 0, previous_end = 0;
    if (!n) return false;
    while (i < n) {
        if (n - i < 3) return false;
        size_t offset = (size_t)encoded[i] | ((size_t)encoded[i+1] << 8);
        size_t count = encoded[i+2];
        i += 3;
        if (!count || offset < previous_end || offset > bitmap_size ||
            count > bitmap_size - offset || count > n - i) return false;
        memcpy(bitmap + offset, encoded + i, count);
        i += count;
        previous_end = offset + count;
    }
    return true;
}
