#include "candidate_strip.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static int64_t now;
int64_t esp_timer_get_time(void) { return now; }
static uint32_t seen, action_seen;
static bool visible, actionable;
static uint8_t shown[CANDIDATE_STRIP_BYTES], bitmap[CANDIDATE_STRIP_BYTES], packed[CANDIDATE_STRIP_BYTES];
static uint8_t begin[CANDIDATE_PAYLOAD];
static size_t packed_size;
static uint8_t *data;
static hid_route_t action_route;
static uint8_t action_report[CANDIDATE_ACTION_BYTES];
bool hid_candidate_publish(hid_route_t route, const uint8_t payload[CANDIDATE_ACTION_BYTES])
{
    action_route = route;
    memcpy(action_report, payload, CANDIDATE_ACTION_BYTES);
    return true;
}

static void start(hid_route_t route, bool compress, uint8_t id)
{
    data = compress ? packed : bitmap;
    packed_size = compress ? candidate_pack(bitmap, sizeof(bitmap), packed, sizeof(packed)) : sizeof(bitmap);
    assert(packed_size);
    uint16_t crc = candidate_crc16(bitmap, sizeof(bitmap));
    memset(begin, 0, sizeof(begin));
    begin[11] = CANDIDATE_HAS_CHOICES;
    begin[0] = CANDIDATE_BEGIN_EDITOR; begin[1] = id; begin[2] = compress;
    begin[3] = packed_size; begin[4] = packed_size >> 8;
    candidate_put32(begin+7, 0xb5240000u + id);
    begin[5] = crc; begin[6] = crc >> 8;
    candidate_receive(route, begin, sizeof(begin));
}

static void chunks(hid_route_t route, uint8_t id, int first)
{
    for (size_t i = first; i * CANDIDATE_CHUNK < packed_size; ++i) {
        size_t at = i * CANDIDATE_CHUNK;
        size_t count = packed_size - at;
        if (count > CANDIDATE_CHUNK) count = CANDIDATE_CHUNK;
        uint8_t p[CANDIDATE_PAYLOAD] = {(uint8_t)(i % CANDIDATE_CHUNK_MOD), id};
        memcpy(p+2, data+at, count);
        candidate_receive(route, p, sizeof(p));
    }
}

static void start_patch(uint16_t old_crc, hid_route_t route, uint8_t id)
{
    uint16_t crc = candidate_crc16(bitmap, sizeof(bitmap));
    memset(begin,0,sizeof(begin));
    begin[0]=CANDIDATE_BEGIN_EDITOR; begin[1]=id; begin[2]=CANDIDATE_PATCH;
    begin[3]=packed_size; begin[4]=packed_size>>8;
    begin[5]=crc; begin[6]=crc>>8;
    candidate_put32(begin+7,0xfb0000u+id);
    begin[12]=old_crc; begin[13]=old_crc>>8;
    data=packed;
    candidate_receive(route,begin,sizeof(begin));
}

static void test_patch(void)
{
    uint8_t work[CANDIDATE_STRIP_BYTES];
    memset(bitmap,0x32,sizeof(bitmap));
    start(HID_ROUTE_BLE,false,15);
    chunks(HID_ROUTE_BLE,15,0);
    assert(candidate_snapshot(&seen,&action_seen,&visible,&actionable,shown) && visible && actionable);
    uint16_t old_crc=candidate_crc16(shown,sizeof(shown));
    // Long span crosses 255 bytes; three-byte holes can share one record.
    memset(bitmap,0x07,256);
    bitmap[259]=0xff; bitmap[263]=0x16; bitmap[268]=0x98; bitmap[sizeof(bitmap)-1]=0xab;
    packed_size=candidate_pack_patch(shown,bitmap,sizeof(bitmap),packed,sizeof(packed));
    assert(packed_size && packed_size<300 && packed[2]==255);
    assert(!candidate_pack_patch(shown,bitmap,sizeof(bitmap),packed,packed_size-1));
    packed_size=candidate_pack_patch(shown,bitmap,sizeof(bitmap),packed,sizeof(packed));
    start_patch(old_crc^1,HID_ROUTE_BLE,16); chunks(HID_ROUTE_BLE,16,0);
    assert(!candidate_snapshot(&seen,&action_seen,&visible,&actionable,shown));
    start_patch(old_crc,HID_ROUTE_BLE,16); begin[5]^=1;
    candidate_receive(HID_ROUTE_BLE,begin,sizeof(begin)); chunks(HID_ROUTE_BLE,16,0);
    assert(!candidate_snapshot(&seen,&action_seen,&visible,&actionable,shown));
    start_patch(old_crc,HID_ROUTE_BLE,16); chunks(HID_ROUTE_BLE,16,1);
    assert(!candidate_snapshot(&seen,&action_seen,&visible,&actionable,shown));
    start_patch(old_crc,HID_ROUTE_BLE,16);
    uint8_t first_chunk[CANDIDATE_PAYLOAD]={0,16};
    memcpy(first_chunk+2,packed,CANDIDATE_CHUNK);
    now += 1000000;
    candidate_receive(HID_ROUTE_BLE,first_chunk,sizeof(first_chunk));
    uint8_t keep[CANDIDATE_PAYLOAD]={CANDIDATE_KEEP,15};
    candidate_receive(HID_ROUTE_BLE,keep,sizeof(keep));
    now += 1000000; // More than one lease since BEGIN; previous frame's keep renewed the base.
    chunks(HID_ROUTE_BLE,16,1);
    assert(candidate_snapshot(&seen,&action_seen,&visible,&actionable,shown) && visible && !actionable);
    assert(!memcmp(shown,bitmap,sizeof(bitmap)));
    // Replaying with the previous base cannot alter an already applied patch.
    start_patch(old_crc,HID_ROUTE_BLE,17); chunks(HID_ROUTE_BLE,17,0);
    assert(!candidate_snapshot(&seen,&action_seen,&visible,&actionable,shown));
    old_crc=candidate_crc16(shown,sizeof(shown));
    packed_size=candidate_pack_patch(shown,bitmap,sizeof(bitmap),packed,sizeof(packed));
    assert(packed_size==4);
    start_patch(old_crc,HID_ROUTE_BLE,18);
    begin[11]=CANDIDATE_HAS_CHOICES;
    candidate_receive(HID_ROUTE_BLE,begin,sizeof(begin)); chunks(HID_ROUTE_BLE,18,0);
    assert(candidate_snapshot(&seen,&action_seen,&visible,&actionable,shown) && actionable && !memcmp(shown,bitmap,sizeof(bitmap)));
    // A partial patch can't revive a hidden/expired scene, including on a new route.
    start_patch(old_crc,HID_ROUTE_BLE,19); now+=1800001; chunks(HID_ROUTE_BLE,19,0);
    assert(candidate_snapshot(&seen,&action_seen,&visible,&actionable,shown) && !visible && !actionable);
    candidate_set_route(HID_ROUTE_USB);
    start_patch(old_crc,HID_ROUTE_USB,20); chunks(HID_ROUTE_USB,20,0);
    assert(!candidate_snapshot(&seen,&action_seen,&visible,&actionable,shown));
    // Malformed literals: truncated header/data, zero length, range overflow, overlap.
    assert(!candidate_apply_patch((uint8_t[]){1,0},2,work,sizeof(work)));
    assert(!candidate_apply_patch((uint8_t[]){1,0,2,3},4,work,sizeof(work)));
    assert(!candidate_apply_patch((uint8_t[]){1,0,0},3,work,sizeof(work)));
    assert(!candidate_apply_patch((uint8_t[]){0xff,0xff,1,3},4,work,sizeof(work)));
    assert(!candidate_apply_patch((uint8_t[]){1,0,1,3,1,0,1,8},8,work,sizeof(work)));
    for (int i=0;i<100;++i) {
        memcpy(work,bitmap,sizeof(work));
        for (int j=0;j<i*2;++j) bitmap[(i*193+j*197u)%sizeof(bitmap)]^=(i+j)|1;
        size_t n=candidate_pack_patch(work,bitmap,sizeof(bitmap),packed,sizeof(packed));
        assert(n && candidate_apply_patch(packed,n,work,sizeof(work)) && !memcmp(work,bitmap,sizeof(work)));
    }
}

static void test_receiver_loss(hid_route_t route)
{
    device_link_enable(true);candidate_set_route(route);
    assert(device_link_status(0,false)==LINK_NO_RECEIVER && !device_link_field());
    uint8_t p[CANDIDATE_PAYLOAD]={DEVICE_POLL,0,0,0,0,0,0,DEVICE_META};
    p[12]=DEVICE_PREVIEW_QUERY;
    candidate_receive(route,p,sizeof p);
    assert(device_link_status(0,false)==LINK_NO_TARGET);
    device_link_preview(0,"持ち出し");
    p[1]=29;candidate_receive(route,p,sizeof p);
    assert(device_link_status(0,true)==LINK_MANUAL && action_report[7]==DEVICE_REPLY);
    assert(device_link_field()==29 && device_link_status(0,false)==LINK_READY);
    device_link_preview(29,"学校");candidate_receive(route,p,sizeof p);
    assert(action_report[7]==DEVICE_PREVIEW_REPLY);
    p[1]=30;candidate_receive(route,p,sizeof p);
    assert(device_link_status(29,true)==LINK_CHANGED && action_report[7]==DEVICE_REPLY);
    p[1]=29;candidate_receive(route,p,sizeof p);
    assert(device_link_enqueue(29,"学校"));
    now+=1200000;
    assert(!device_link_field() && device_link_status(0,false)==LINK_NO_RECEIVER);
    assert(device_link_can_restore());
    char text[DEVICE_TEXT_MAX+1];
    assert(device_link_recover(text) && !strcmp(text,"学校") && !device_link_queued());
    candidate_receive(route,p,sizeof p);
    assert(!action_report[0] && !action_report[1]);
    candidate_drop(route);
    assert(device_link_status(0,false)==LINK_NO_RECEIVER);
    candidate_set_route(HID_ROUTE_NONE);
    assert(device_link_status(0,false)==LINK_OFFLINE);
}
static void test_stale_commit(hid_route_t route)
{
    candidate_set_route(route);device_link_enable(true);
    uint8_t p[CANDIDATE_PAYLOAD]={DEVICE_POLL,31,0,0,0,0,0,DEVICE_META};
    p[12]=DEVICE_PREVIEW_QUERY;
    char text[DEVICE_TEXT_MAX+1];
    for (int i=0;i<4;i++) {
        p[0]=DEVICE_POLL; p[1]=31;
        candidate_receive(route,p,sizeof p);
        assert(device_link_enqueue(31,"前の文"));
        candidate_receive(route,p,sizeof p);
        assert(action_report[3]==strlen("前の文"));
        uint8_t ack[CANDIDATE_PAYLOAD]={DEVICE_ACK,31,0,0,0,action_report[0],action_report[1]};
        if (i==0) p[1]=32;
        if (i==1) {ack[0]=DEVICE_CONFLICT;candidate_receive(route,ack,sizeof ack);ack[0]=DEVICE_ACK;}
        if (i==2) now+=2100000;
        if (i==3) candidate_drop(route);
        candidate_receive(route,p,sizeof p);
        assert(!device_link_pending() && device_link_can_restore());
        assert(!action_report[0] && !action_report[1]);
        device_link_preview(p[1],"次");
        candidate_receive(route,p,sizeof p);
        assert(action_report[7]==DEVICE_PREVIEW_REPLY && action_report[3]==strlen("次"));
        assert(device_link_enqueue(p[1],"次"));
        candidate_receive(route,ack,sizeof ack); // Late ACK cannot consume the new text.
        candidate_receive(route,p,sizeof p);
        assert(action_report[7]==DEVICE_REPLY && action_report[3]==strlen("次"));
        ack[1]=p[1];ack[5]=action_report[0];ack[6]=action_report[1];
        candidate_receive(route,ack,sizeof ack);
        assert(!device_link_pending() && device_link_recover(text) && !strcmp(text,"前の文"));
        assert(!device_link_queued());
    }
}
static void test_web_owner(void)
{
    candidate_set_route(HID_ROUTE_USB); device_link_enable(true);
    uint8_t app[CANDIDATE_PAYLOAD]={DEVICE_POLL,1,0,0,0,0,0,DEVICE_META};
    uint8_t web[CANDIDATE_PAYLOAD]={DEVICE_POLL,2,0,0,0,0,0,DEVICE_META};
    web[14]=DEVICE_WEB_MARK;
    for(int i=0;i<2;i++) {
        candidate_receive(HID_ROUTE_USB,app,sizeof app);assert(device_link_field()==1);
        candidate_receive(HID_ROUTE_USB,web,sizeof web);assert(device_link_field()==2);
        candidate_receive(HID_ROUTE_USB,app,sizeof app);assert(device_link_field()==2);
        if (i) {web[1]=0; candidate_receive(HID_ROUTE_USB,web,sizeof web);}
        else now+=401000;
        candidate_receive(HID_ROUTE_USB,app,sizeof app);assert(device_link_field()==1);
    }
    web[1]=2;
    candidate_receive(HID_ROUTE_USB,web,sizeof web);assert(device_link_field()==2);
    app[13]=DEVICE_NATIVE_FOCUS;
    for(int i=0;i<12;++i) {
        candidate_receive(HID_ROUTE_USB,app,sizeof app);
        now+=50000;
        candidate_receive(HID_ROUTE_USB,web,sizeof web);
        assert(device_link_field()==1);
    }
    app[13]=DEVICE_BROWSER_FOCUS;
    candidate_receive(HID_ROUTE_USB,app,sizeof app);
    candidate_receive(HID_ROUTE_USB,web,sizeof web);assert(device_link_field()==2);
    app[13]=DEVICE_NATIVE_FOCUS;
    candidate_receive(HID_ROUTE_USB,app,sizeof app);assert(device_link_field()==1);
    now+=351000;
    candidate_receive(HID_ROUTE_USB,web,sizeof web);assert(device_link_field()==2);
    web[1]=0;candidate_receive(HID_ROUTE_USB,web,sizeof web);
}
static void test_text_chunks(hid_route_t route)
{
    device_link_enable(true);candidate_set_route(route);
    uint8_t poll[CANDIDATE_PAYLOAD]={DEVICE_POLL,73,0,0,0,0,0,DEVICE_META};
    candidate_receive(route,poll,sizeof(poll));
    device_link_view(73,12);
    candidate_receive(route,poll,sizeof(poll));
    assert(!action_report[0] && !action_report[1] && !action_report[3]); // Older helper.
    poll[11]=DEVICE_VIEW_QUERY;
    candidate_receive(route,poll,sizeof(poll));
    assert(!action_report[0] && !action_report[1] && action_report[3]==12);
    poll[1]=74;candidate_receive(route,poll,sizeof(poll));assert(!action_report[3]);
    poll[1]=73;candidate_receive(route,poll,sizeof(poll));
    device_link_preview(73,"がっこう");
    candidate_receive(route,poll,sizeof(poll));
    assert(action_report[7]==DEVICE_REPLY && !action_report[0] && !action_report[1]);
    poll[12]=DEVICE_PREVIEW_QUERY;
    candidate_receive(route,poll,sizeof(poll));
    assert(action_report[7]==DEVICE_PREVIEW_REPLY && action_report[3]==strlen("がっこう"));
    uint8_t req[CANDIDATE_PAYLOAD]={DEVICE_TEXT_REQUEST,73};
    req[5]=action_report[0];req[6]=action_report[1];req[8]=DEVICE_PREVIEW_QUERY;
    uint8_t part[DEVICE_TEXT_BYTES];
    candidate_receive(route,req,sizeof req);device_link_text_report(route,part);
    assert(part[7]==strlen("がっこう") && !memcmp(part+DEVICE_TEXT_HEADER,"がっこう",part[7]));
    poll[5]=req[5];poll[6]=req[6];poll[7]=1;
    candidate_receive(route,poll,sizeof poll);
    assert(action_report[7]==DEVICE_PREVIEW_REPLY && !memcmp(action_report+3,&"がっこう"[4],4));
    poll[7]=DEVICE_META;candidate_receive(route,poll,sizeof poll);
    assert(action_report[7]==DEVICE_REPLY && !action_report[0] && !action_report[1] && action_report[3]==12);
    device_link_preview(73,"学校");
    device_link_text_report(route,part);assert(!part[7]); // Never mix revisions.
    poll[1]=74;candidate_receive(route,poll,sizeof poll);
    assert(action_report[7]==DEVICE_REPLY && device_link_enqueue(74,"学校") && device_link_can_restore());
    candidate_receive(route,poll,sizeof poll);
    assert(!action_report[0] && !action_report[1]);
    char held[DEVICE_TEXT_MAX+1];
    assert(device_link_recover(held) && !strcmp(held,"学校"));
    device_link_preview(73,"学校");
    poll[1]=73;candidate_receive(route,poll,sizeof poll);
    device_link_preview(73,"");candidate_receive(route,poll,sizeof poll);
    assert(action_report[7]==DEVICE_PREVIEW_REPLY && !action_report[3]);
    char original[DEVICE_TEXT_MAX+1]="";
    for(int i=0;i<80;i++) strcat(original,"あ");
    assert(device_link_enqueue(73,original) && !device_link_can_restore());
    candidate_receive(route,poll,sizeof(poll));
    uint8_t ask[CANDIDATE_PAYLOAD]={DEVICE_TEXT_REQUEST,73};
    ask[5]=action_report[0];ask[6]=action_report[1];
    uint8_t report[DEVICE_TEXT_BYTES];
    for(unsigned offset=0;offset<DEVICE_TEXT_MAX;offset+=DEVICE_TEXT_CHUNK) {
        ask[7]=offset;
        candidate_receive(route,ask,sizeof(ask));
        device_link_text_report(route==HID_ROUTE_USB?HID_ROUTE_BLE:HID_ROUTE_USB,report);
        assert(!report[7]);
        device_link_text_report(route,report);
        unsigned left=DEVICE_TEXT_MAX-offset,n=left<DEVICE_TEXT_CHUNK?left:DEVICE_TEXT_CHUNK;
        assert(candidate_u32(report)==73 && report[4]==ask[5] && report[5]==ask[6]);
        assert(report[6]==offset && report[7]==n && !memcmp(report+DEVICE_TEXT_HEADER,original+offset,n));
    }
    ++ask[5];candidate_receive(route,ask,sizeof(ask));device_link_text_report(route,report);
    assert(!report[7]);--ask[5];
    poll[1]=74;candidate_receive(route,poll,sizeof(poll));
    assert(device_link_can_restore());
    candidate_receive(route,ask,sizeof(ask));device_link_text_report(route,report);
    assert(!report[7]);
    char recovered[DEVICE_TEXT_MAX+1];
    assert(device_link_recover(recovered) && !strcmp(original,recovered) && !device_link_queued());
}

int main(void)
{
    assert(candidate_crc16((const uint8_t *)"123456789", 9) == 0x29b1);
    candidate_set_route(HID_ROUTE_USB);
    assert(candidate_snapshot(&seen,&action_seen,&visible, &actionable, shown) && !visible);
    for (size_t i=0; i<sizeof(bitmap); ++i) bitmap[i] = (i%13 == 0) ? i : 0;
    start(HID_ROUTE_USB, true, 1);
    const uint8_t query[CANDIDATE_PAYLOAD] = {CANDIDATE_QUERY, 0x24,0x86,0xfa,0x3c};
    const uint8_t reply[CANDIDATE_ACTION_BYTES] = {0x24,0x86,0xfa,0x3c,CANDIDATE_CAP_PATCH | CANDIDATE_CAP_COLUMNS | CANDIDATE_CAP_READING | CANDIDATE_CAP_COMMIT_ACK | DEVICE_CAP_LOCAL | DEVICE_CAP_INLINE_EDITOR,0,0,CANDIDATE_CAPABILITY_MARK};
    candidate_receive(HID_ROUTE_BLE, query, sizeof(query));
    assert(action_route==HID_ROUTE_BLE && !memcmp(reply,action_report,sizeof(reply)));
    candidate_receive(HID_ROUTE_USB, query, sizeof(query));
    assert(action_route==HID_ROUTE_USB && !memcmp(reply,action_report,sizeof(reply)));
    assert(!candidate_snapshot(&seen,&action_seen,&visible,&actionable,shown)); // In-flight frame is preserved.
    chunks(HID_ROUTE_USB, 1, 0);
    assert(candidate_snapshot(&seen,&action_seen,&visible, &actionable, shown) && visible && actionable && !memcmp(shown,bitmap,sizeof(shown)));
    assert(!candidate_action(action_seen-1, 0) && !candidate_action(action_seen, CANDIDATE_NEWLINE+1));
    assert(candidate_action(action_seen, CANDIDATE_NEXT) && action_route == HID_ROUTE_USB);
    assert(candidate_u32(action_report) == 0xb5240001u && action_report[4] == CANDIDATE_NEXT);
    uint8_t keep[CANDIDATE_PAYLOAD] = {CANDIDATE_KEEP, 1};
    now = 1500000; candidate_receive(HID_ROUTE_USB, keep, sizeof(keep));
    now = 2500000; assert(!candidate_snapshot(&seen,&action_seen,&visible, &actionable, shown));
    keep[1] = 2;
    candidate_receive(HID_ROUTE_USB, keep, sizeof(keep));
    now = 3300000; assert(candidate_snapshot(&seen,&action_seen,&visible, &actionable, shown) && !visible);
    keep[1] = 1;
    candidate_receive(HID_ROUTE_USB, keep, sizeof(keep));
    assert(!candidate_snapshot(&seen,&action_seen,&visible, &actionable, shown));

    start(HID_ROUTE_USB, false, 3); chunks(HID_ROUTE_USB, 3, 1);
    assert(!candidate_snapshot(&seen,&action_seen,&visible, &actionable, shown));
    start(HID_ROUTE_USB, false, 4); begin[5] ^= 1;
    candidate_receive(HID_ROUTE_USB, begin, sizeof(begin)); chunks(HID_ROUTE_USB, 4, 0);
    assert(!candidate_snapshot(&seen,&action_seen,&visible, &actionable, shown));
    start(HID_ROUTE_USB, false, 5);
    candidate_drop(HID_ROUTE_USB); chunks(HID_ROUTE_USB, 5, 0);
    assert(!candidate_snapshot(&seen,&action_seen,&visible, &actionable, shown));
    start(HID_ROUTE_USB, false, 6); now += 2000000; chunks(HID_ROUTE_USB, 6, 0);
    assert(!candidate_snapshot(&seen,&action_seen,&visible, &actionable, shown));

    candidate_set_route(HID_ROUTE_BLE);
    start(HID_ROUTE_USB, false, 7); chunks(HID_ROUTE_USB, 7, 0);
    assert(!candidate_snapshot(&seen,&action_seen,&visible, &actionable, shown));
    start(HID_ROUTE_BLE, false, 8); chunks(HID_ROUTE_BLE, 8, 0);
    assert(candidate_snapshot(&seen,&action_seen,&visible, &actionable, shown) && visible && actionable && !memcmp(shown,bitmap,sizeof(shown)));
    uint8_t clear[CANDIDATE_PAYLOAD] = {CANDIDATE_CLEAR};
    candidate_receive(HID_ROUTE_USB, clear, sizeof(clear));
    assert(!candidate_snapshot(&seen,&action_seen,&visible, &actionable, shown));
    candidate_receive(HID_ROUTE_BLE, clear, sizeof(clear));
    assert(candidate_snapshot(&seen,&action_seen,&visible, &actionable, shown) && !visible);

    assert(!candidate_action(action_seen, 2));
    start(HID_ROUTE_BLE, true, 9);
    begin[11] = 0; // A context-only bitmap cannot enqueue a candidate action.
    candidate_receive(HID_ROUTE_BLE, begin, sizeof(begin)); chunks(HID_ROUTE_BLE, 9, 0);
    assert(candidate_snapshot(&seen,&action_seen,&visible, &actionable, shown) && visible && !actionable);
    assert(!candidate_action(action_seen, 0));
    start(HID_ROUTE_BLE, true, 9); chunks(HID_ROUTE_BLE, 9, 0);
    assert(candidate_snapshot(&seen,&action_seen,&visible, &actionable, shown) && actionable);
    // A legacy candidate bitmap must populate only the lower row. Exercise
    // both encodings and check that a previously displayed editor line clears.
    for (int codec=0; codec<=1; ++codec) {
        const size_t offset = sizeof(bitmap) - CANDIDATE_LEGACY_BYTES;
        data = codec ? packed : bitmap;
        packed_size = codec ? candidate_pack(bitmap,CANDIDATE_LEGACY_BYTES,packed,sizeof(packed))
                            : CANDIDATE_LEGACY_BYTES;
        uint16_t crc = candidate_crc16(bitmap,CANDIDATE_LEGACY_BYTES);
        uint8_t legacy[CANDIDATE_PAYLOAD]={CANDIDATE_BEGIN, 10, codec, packed_size, packed_size>>8, crc, crc>>8};
        candidate_put32(legacy+7,100u+codec);
        candidate_receive(HID_ROUTE_BLE,legacy,sizeof(legacy)); chunks(HID_ROUTE_BLE,10,0);
        assert(candidate_snapshot(&seen,&action_seen,&visible,&actionable,shown) && visible && actionable);
        for (size_t i=0;i<offset;++i) assert(shown[i]==0);
        assert(!memcmp(shown+offset,bitmap,CANDIDATE_LEGACY_BYTES));
    }
    uint8_t malformed[] = {128,0};
    assert(!candidate_unpack(malformed, sizeof(malformed), shown, sizeof(shown)));
    assert(!candidate_unpack((uint8_t[]){127,1}, 2, shown, sizeof(shown)));
    assert(!candidate_unpack((uint8_t[]){129}, 1, shown, sizeof(shown)));
    for(unsigned seed=1;seed<=100;++seed) {
        uint32_t random = seed;
        for(size_t i=0;i<sizeof(bitmap);++i) {
            random=random*1664525u+1013904223u;
            bitmap[i]= (random%10 < seed%10) ? (random>>24) : 0;
        }
        size_t n=candidate_pack(bitmap,sizeof(bitmap),packed,sizeof(packed));
        if(n) assert(candidate_unpack(packed,n,shown,sizeof(shown)) && !memcmp(bitmap,shown,sizeof(bitmap)));
    }
    for (int channel=HID_ROUTE_USB; channel<=HID_ROUTE_BLE; ++channel) {
        hid_route_t route=(hid_route_t)channel;
        candidate_set_route(route);
        start(route,false,42);
        begin[11]|=CANDIDATE_WAIT_COMMIT;
        candidate_receive(route,begin,sizeof(begin));
        chunks(route,42,0);
        assert(candidate_snapshot(&seen,&action_seen,&visible,&actionable,shown));
        uint32_t held = action_seen, old_image = seen;
        bitmap[0] ^= 1; // Only the editor above the three words changes.
        start(route,false,43);
        candidate_put32(begin+7,0xb5240000u+42);
        begin[11]|=CANDIDATE_WAIT_COMMIT;
        candidate_receive(route,begin,sizeof(begin));
        chunks(route,43,0);
        assert(candidate_snapshot(&seen,&action_seen,&visible,&actionable,shown));
        assert(seen!=old_image && action_seen==held);
        assert(candidate_action(action_seen,0) && candidate_commit_pending());
        uint8_t done[CANDIDATE_PAYLOAD]={CANDIDATE_DONE};
        candidate_put32(done+1,candidate_u32(action_report));
        done[5]=action_report[5]; done[6]=action_report[6];
        assert(!candidate_action(action_seen,0));
        candidate_receive(channel==HID_ROUTE_USB ? HID_ROUTE_BLE:HID_ROUTE_USB,done,sizeof(done));
        assert(candidate_commit_pending());
        done[5]^=1; candidate_receive(route,done,sizeof(done));
        assert(candidate_commit_pending());
        done[5]^=1; candidate_receive(route,done,sizeof(done));
        assert(!candidate_commit_pending());
        assert(candidate_action(action_seen,1));
        candidate_receive(route,done,sizeof(done)); // Delayed ACK from the previous tap.
        assert(candidate_commit_pending());
        now+=3500001;
        assert(!candidate_commit_pending());
    }
    candidate_set_route(HID_ROUTE_BLE);
    test_patch();
    // A stroke crossing rows must survive both complete and relative column encoding.
    uint8_t ref[sizeof(bitmap)] = {0}, work[sizeof(bitmap)];
    for (size_t row=2; row<31; ++row) ref[row*78+19] = (uint8_t)row;
    memcpy(bitmap,ref,sizeof(ref));
    bitmap[7*78+20] = 0x53;
    for (int delta=0; delta<=1; ++delta) {
        size_t n=candidate_pack_columns(bitmap,delta ? ref : NULL,packed,sizeof(packed));
        assert(n>=4 && n<100);
        memcpy(work,ref,sizeof(work));
        assert(candidate_unpack_columns(packed,n,work,delta) && !memcmp(work,bitmap,sizeof(work)));
        assert(!candidate_unpack_columns(packed,n-1,work,delta));
    }
    assert(!candidate_unpack_columns((uint8_t[]){255,255,1,0},4,work,false));
    test_text_chunks(HID_ROUTE_USB);test_text_chunks(HID_ROUTE_BLE);
    test_receiver_loss(HID_ROUTE_USB);test_receiver_loss(HID_ROUTE_BLE);
    test_stale_commit(HID_ROUTE_USB);test_stale_commit(HID_ROUTE_BLE);test_web_owner();
    puts("PASS: stale sends are isolated, later input proceeds, browser releases to Mac");
    puts("PASS: receiver absent, focus, offline draft isolation, timeout and recovery over USB/BLE");
    puts("PASS: 240-byte UTF-8 transfer in five chunks, same editor only, recover after focus change");
    puts("PASS: transactional editor/candidate strip, delta and full codecs, base CRC, timeout and route isolation");
}
