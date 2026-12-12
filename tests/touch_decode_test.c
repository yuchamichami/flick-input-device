#include <assert.h>
#include <stdio.h>
#include "touch_decode.h"

static touch_event_t feed(touch_track_t *s,unsigned count,unsigned flag,unsigned id,unsigned x,unsigned y)
{
    uint8_t b[TOUCH_FRAME_BYTES]={count,(flag<<6)|((x>>8)&15),x,(id<<4)|((y>>8)&15),y};
    return touch_decode(s,b);
}
static touch_event_t pair(touch_track_t *s,unsigned first_id,unsigned first_y,
                          unsigned second_id,unsigned second_y)
{
    uint8_t b[TOUCH_FRAME_BYTES]={2,0x80,80,(first_id<<4)|(first_y>>8),first_y,
        19,0x60,0x80,80,(second_id<<4)|(second_y>>8),second_y};
    return touch_decode(s,b);
}
static void test_raw_observation(void)
{
    touch_raw_observer_t d={0};
    uint8_t r[TOUCH_SAMPLE_BYTES]={0x10,0x01,0x80,100,0x00,200,0xff,0xff,0xff,0xff,0xff,0xff};
    touch_observe_raw(&d,r,false);
    assert(d.stats.counts[1]==1 && !d.stats.p2_active_alone && !d.stats.p2_changes_alone);
    assert(d.stats.p2_id_mask==0x8000 && d.stats.p2_flag_mask==8);
    assert(d.stats.gesture_samples==1 && d.stats.gesture_last==0x10 && d.stats.gesture_mask==1);
    r[8]=0x80; r[9]=32; r[10]=0x10; r[11]=30; r[0]=0xff;
    touch_observe_raw(&d,r,false);
    assert(d.stats.p2_active_alone==1 && d.stats.p2_changes_alone==1);
    assert(d.stats.gesture_samples==1);
    r[0]=0x49; r[1]=2;
    touch_observe_raw(&d,r,true);
    assert(d.stats.counts[2]==1 && d.stats.pair_blocked==1);
    assert(!d.stats.pair_bad_flag && !d.stats.pair_bad_id && !d.stats.pair_bad_xy);
    r[8]=0xcf; r[10]=0x00;
    touch_observe_raw(&d,r,false);
    assert(d.stats.pair_bad_flag==1 && d.stats.pair_bad_id==1 && d.stats.pair_bad_xy==1);
    r[1]=0xf0; r[0]=0x18;
    touch_observe_raw(&d,r,false);
    assert(d.stats.counts[0]==1 && d.stats.status_max==0xf0 && d.stats.gesture_mask==0x21);
    r[1]=3; touch_observe_raw(&d,r,false); assert(d.stats.counts[3]==1);
}
int main(void)
{
    test_raw_observation();
    touch_track_t s={0};touch_event_t e;
    // Synthetic press/move/release sequence; this tests decoding, not hardware timing.
    assert(feed(&s,1,0,0,100,100).kind==TOUCH_DOWN);
    assert(feed(&s,1,2,0,110,100).kind==TOUCH_MOVE);
    e=feed(&s,1,1,0,140,100);assert(e.kind==TOUCH_UP && e.x==140 && !s.down);
    assert(feed(&s,0,3,15,4095,4095).kind==TOUCH_NONE);
    // No-contact report contains undefined coordinates: retain last valid sample, not 0/0.
    assert(feed(&s,1,0,1,719,719).kind==TOUCH_DOWN);
    assert(feed(&s,1,2,1,719,719).kind==TOUCH_NONE);
    e=feed(&s,0,3,15,4095,4095);assert(e.kind==TOUCH_UP && e.x==719 && e.y==719);
    // A transient bus error must not turn into an unintended character commit.
    assert(feed(&s,1,0,0,200,300).kind==TOUCH_DOWN);
    assert(touch_cancel(&s).kind==TOUCH_CANCEL);
    assert(feed(&s,1,2,0,210,300).kind==TOUCH_NONE);
    assert(feed(&s,0,0,0,0,0).kind==TOUCH_NONE);
    assert(feed(&s,1,0,0,220,300).kind==TOUCH_DOWN);
    // Reordering the same two IDs cannot move either finger or jump the centroid.
    e=pair(&s,1,400,0,300);
    assert(e.kind==TOUCH_PAIR_BEGIN && e.y==300 && e.y2==400);
    assert(pair(&s,0,300,1,400).kind==TOUCH_NONE);
    e=pair(&s,1,390,0,295);
    assert(e.kind==TOUCH_PAIR_MOVE && e.y==295 && e.y2==390);
    // While one finger remains there is no single gesture, but either a valid
    // same-ID pair or a fresh independent pair can re-enter without all-up.
    assert(feed(&s,1,2,0,230,300).kind==TOUCH_PAIR_PAUSE);
    assert(feed(&s,1,2,0,230,300).kind==TOUCH_NONE);
    assert(pair(&s,0,300,1,400).kind==TOUCH_PAIR_RESUME);
    feed(&s,0,0,0,0,0);
    assert(pair(&s,2,350,4,150).kind==TOUCH_PAIR_BEGIN);
    assert(pair(&s,4,150,5,350).kind==TOUCH_PAIR_BEGIN);
    feed(&s,0,0,0,0,0);
    assert(pair(&s,2,350,4,150).kind==TOUCH_PAIR_BEGIN);
    assert(feed(&s,0,0,0,0,0).kind==TOUCH_CANCEL);
    assert(pair(&s,1,350,5,150).kind==TOUCH_PAIR_BEGIN);
    uint8_t up2[TOUCH_FRAME_BYTES]={2,0x80,100,0x10,100,0,0,0x40,100,0x50,200};
    assert(touch_decode(&s,up2).kind==TOUCH_PAIR_PAUSE);
    assert(feed(&s,1,2,1,100,100).kind==TOUCH_NONE);
    feed(&s,0,0,0,0,0);feed(&s,1,0,4,100,100);
    assert(pair(&s,4,350,4,150).kind==TOUCH_CANCEL);
    feed(&s,0,0,0,0,0);feed(&s,1,0,2,100,100);
    assert(pair(&s,2,350,5,720).kind==TOUCH_CANCEL);
    feed(&s,0,0,0,0,0);feed(&s,1,0,0,100,100);
    assert(feed(&s,1,2,1,110,100).kind==TOUCH_PAIR_PAUSE);
    assert(feed(&s,1,2,1,120,100).kind==TOUCH_NONE);
    assert(pair(&s,1,120,2,240).kind==TOUCH_PAIR_BEGIN);
    feed(&s,0,0,0,0,0);feed(&s,1,0,0,100,100);
    assert(feed(&s,1,2,0,720,100).kind==TOUCH_CANCEL);
    feed(&s,0,0,0,0,0);feed(&s,1,0,0,100,100);
    assert(feed(&s,1,3,0,110,100).kind==TOUCH_CANCEL);
    // Many quick gestures, including no separate DOWN flag, always yield one start and one release.
    feed(&s,0,0,0,0,0);
    for(unsigned i=0;i<10000;i++) {
        assert(feed(&s,1,2,i%2,100,100).kind==TOUCH_DOWN);
        assert(feed(&s,1,2,i%2,150,100).kind==TOUCH_MOVE);
        assert(feed(&s,0,0,0,0,0).kind==TOUCH_UP);
        assert(feed(&s,0,0,0,0,0).kind==TOUCH_NONE);
    }
    puts("PASS: touch endpoints, paired contacts, swapped slots, lift suppression, bus-error/ID/range cancellation, 10000 synthetic gestures");
}
