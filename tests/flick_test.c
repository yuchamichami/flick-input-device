#include "flick.h"
#include "hid_queue.h"
#include "ui_layout.h"
#include "candidate_strip.h"
#include "composer.h"
#include "phrase.h"
#include "mobile_predictions.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int64_t clock_us;
int64_t esp_timer_get_time(void) { return clock_us; }
static uint8_t reply[8];
bool hid_candidate_publish(hid_route_t route,const uint8_t p[8]) { (void)route; memcpy(reply,p,8); return true; }
static flick_key_t keys[200];
static size_t key_count;
static bool reject_keys, reject_mouse_release, reject_motion;
typedef struct { int dx, dy, wheel, buttons; } mouse_t;
static mouse_t mouse_reports[512];
static size_t mouse_count;

static bool keyboard(const flick_key_t *strokes, size_t n)
{
    if (reject_keys) return false;
    assert(key_count+n < sizeof keys/sizeof keys[0]);
    memcpy(keys+key_count,strokes,n*sizeof *strokes);
    key_count += n;
    return true;
}
static bool mouse(int8_t dx,int8_t dy,int8_t wheel,uint8_t buttons)
{
    if (reject_motion && (dx || dy)) return false;
    if (reject_mouse_release && !buttons && !dx && !dy && !wheel) return false;
    assert(mouse_count < sizeof mouse_reports/sizeof mouse_reports[0]);
    mouse_reports[mouse_count++] = (mouse_t){dx,dy,wheel,buttons};
    return true;
}
static void ev(touch_kind_t kind,int x,int y)
{
    clock_us += 5000;
    flick_input((touch_event_t){.kind=kind,.x=(uint16_t)x,.y=(uint16_t)y},clock_us);
}
static void stroke(int x,int y,int dx,int dy)
{
    ev(TOUCH_DOWN,x,y);
    ev(TOUCH_UP,x+dx,y+dy);
}
static int cell_x(int i) { return (ui_col_edge(i%5) + ui_col_edge(i%5+1))/2; }
static int cell_y(int i) { return UI_KEY_TOP + (i/5)*UI_ROW_H + UI_ROW_H/2; }
static void cell(int i,int dx,int dy) { stroke(cell_x(i),cell_y(i),dx,dy); }
static void send_tap(void) { stroke((UI_SEND_LEFT+UI_SEND_RIGHT)/2,UI_CANDIDATE_Y+UI_CONTEXT_H/2,0,0); }
static int pick_center(unsigned index) {
    int left=index==compose_current_page().first ? 0 : composer.choice_end[index-1];
    return UI_CANDIDATE_X+(left+composer.choice_end[index])/2;
}
static void pad(void) { flick_toggle_pad(); }
static void init(void)
{
    clock_us = key_count = mouse_count = 0;
    reject_keys = reject_mouse_release = reject_motion = false;
    flick_init(keyboard,mouse);
}
static void expect_usage(size_t i,unsigned usage)
{
    assert(i < key_count && keys[i].usage == usage);
}
static void pending_is(const char *s) { assert(!strcmp(flick_view().pending,s)); }

static void test_kana(void)
{
    init();
    cell(2,0,0); pending_is("か");
    assert(key_count == 3 && flick_view().can_voice && !flick_view().can_small);
    expect_usage(0,0x90); expect_usage(1,4+'k'-'a'); expect_usage(2,4);
    cell(16,0,0); pending_is("が");
    assert(key_count == 6); expect_usage(3,0x2a); expect_usage(4,4+'g'-'a'); expect_usage(5,4);
    cell(8,0,0); pending_is("は");
    cell(16,0,0); cell(16,0,0); pending_is("ぱ");
    assert(key_count == 14); expect_usage(11,0x2a); expect_usage(12,4+'p'-'a');
    cell(19,0,0); expect_usage(14,0x28); pending_is("");
    cell(6,0,-50); pending_is("つ"); assert(flick_view().can_small && flick_view().can_voice);
    cell(16,0,0); pending_is("っ");
    cell(16,0,0); pending_is("づ");
    cell(4,0,0); pending_is(""); expect_usage(key_count-1,0x2a);
    size_t n = key_count;
    cell(16,0,0); assert(key_count == n);
    cell(12,0,-45); pending_is("ゆ");
    cell(16,0,0); pending_is("ゅ");
    cell(16,0,0); pending_is("ゆ");
    clock_us += 3100000; flick_tick(clock_us); pending_is("");
    n = key_count;
    cell(16,0,0); assert(key_count == n);
    cell(12,-50,0); pending_is("");
    cell(18,0,-44); pending_is("");
    assert(keys[n].modifiers == 2); expect_usage(n,0x38);
    // Same-host navigation, conversion, delete and unmodifiable inputs invalidate correction.
    const int barrier[] = {0,5,9,14,19,4,7};
    for (size_t i = 0; i < sizeof barrier/sizeof *barrier; ++i) {
        cell(2,0,0); cell(barrier[i],barrier[i]==5 ? 50 : 0,0); pending_is("");
        n = key_count; cell(16,0,0); assert(key_count == n);
    }
    cell(17,0,-35); pending_is(""); // Independent nn followed by a.
    expect_usage(key_count-2,4+'n'-'a'); expect_usage(key_count-1,4+'n'-'a');
    cell(1,0,0); expect_usage(key_count-1,4);
    cell(1,0,0); expect_usage(key_count-2,0x2a); expect_usage(key_count-1,12); pending_is("い");
    cell(1,0,0); pending_is("う");
    cell(1,0,0); pending_is("え");
    cell(1,0,0); pending_is("お");
    cell(1,0,0); pending_is("あ");
    clock_us += 700000;
    n = key_count; cell(1,0,0); assert(key_count == n+1); pending_is("あ");
    cell(12,0,0); cell(12,0,0); pending_is("ゆ");
    cell(12,0,0); pending_is("よ");
    cell(2,0,0); cell(2,0,0); cell(16,0,0); pending_is("ぎ");
    n=key_count; cell(2,0,0); assert(key_count==n+2); pending_is("か");
    n=key_count; cell(2,-50,0); assert(key_count==n+2); pending_is("き");
    n=key_count; cell(2,0,0); assert(key_count==n+2); pending_is("か");
    flick_cancel();
    ev(TOUCH_DOWN,350,cell_y(2));
    ev(TOUCH_MOVE,300,cell_y(2)); assert(!strcmp(flick_hint(),"き"));
    ev(TOUCH_CANCEL,300,cell_y(2)); ev(TOUCH_UP,300,cell_y(2)); pending_is("");
}
static void test_modifier_feedback_and_reports(void)
{
    init();
    cell(2,0,0);
    int x=cell_x(16), y=cell_y(16);
    size_t before=key_count;
    ev(TOUCH_DOWN,x,y);
    assert(!strcmp(flick_hint(),"が") && key_count==before);
    ev(TOUCH_MOVE,x+23,y);
    assert(!strcmp(flick_hint(),"が"));
    ev(TOUCH_UP,x+25,y);
    pending_is("が"); assert(key_count==before+3);
    ev(TOUCH_DOWN,x,y); assert(!strcmp(flick_hint(),"か"));
    ev(TOUCH_MOVE,cell_x(17),y); ev(TOUCH_UP,x,y);
    pending_is("が"); assert(key_count==before+3);

    hid_stroke_t strokes[3];
    for (int i=0;i<3;i++) strokes[i]=(hid_stroke_t){keys[before+i].modifiers,keys[before+i].usage};
    flick_report_t packets[2*HID_KEY_BATCH];
    size_t n=hid_key_reports(strokes,3,packets);
    const unsigned expected[]={0x2a,0x0a,0x04,0};
    assert(n==4);
    for (size_t i=0;i<n;i++)
        assert(packets[i].id==FLICK_KEYBOARD_ID && packets[i].data[2]==expected[i] && !packets[i].data[0]);
    hid_stroke_t repeated[]={{0,0x90},{0,17},{0,17},{2,4}};
    assert(hid_key_reports(repeated,4,packets)==8);
    for (int i=0;i<4;i++) {
        assert(packets[i*2].data[2]==repeated[i].usage && packets[i*2].data[0]==repeated[i].modifiers);
        assert(!packets[i*2+1].data[0] && !packets[i*2+1].data[2]);
    }
    strokes[1].usage=0;
    assert(!hid_key_reports(strokes,3,packets));
}
static void test_modes_and_busy(void)
{
    init();
    cell(1,0,0);
    reject_keys = true;
    cell(2,0,0); pending_is("");  // Never offer to replace a dropped character.
    cell(10,0,0); assert(flick_view().mode == FLICK_ENGLISH);
    reject_keys = false;
    cell(16,0,0); assert(flick_view().shift);
    cell(11,50,0); expect_usage(2,0x91); expect_usage(3,4+'s'-'a'); assert(keys[3].modifiers == 2);
    assert(!flick_view().shift);
    cell(2,-50,0); expect_usage(4,5);
    cell(5,0,45); expect_usage(5,0x51);
    cell(10,0,0); assert(flick_view().mode == FLICK_NUMBERS);
    cell(16,0,0); cell(17,0,0); cell(19,0,0);
    expect_usage(7,0x2d); expect_usage(8,0x27); expect_usage(9,0x38);
    flick_toggle_pad(); assert(flick_view().mode == FLICK_PAD);
    flick_toggle_pad(); assert(flick_view().mode == FLICK_NUMBERS);
    cell(15,0,0); cell(1,0,0);
    flick_cancel(); pending_is("");
    clock_us += 2000000; size_t n = key_count; flick_tick(clock_us); assert(key_count == n);
}
static void test_english_layout(void)
{
    init();
    cell(10,0,0);
    const int groups[] = {2,3,6,7,8,11,12,13};
    const char *names[] = {"abc","def","ghi","jkl","mno","pqrs","tuv","wxyz"};
    int dx[] = {0,-45,0,45,0}, dy[] = {0,0,-45,0,45};
    for (unsigned i=0;i<8;i++) {
        for (unsigned j=0;names[i][j];j++) {
            cell(groups[i],dx[j],dy[j]);
            expect_usage(key_count-1,4+names[i][j]-'a');
        }
    }
    const int symbols[] = {1,17,18};
    const unsigned char jis[][5] = {{0x2f,0x20,0x38,0x23,0x87},{0x24,0x1f,0x25,0x26},{0x37,0x36,0x38,0x1e}};
    const unsigned char us[][5] = {{0x1f,0x20,0x38,0x24,0x2d},{0x34,0x34,0x26,0x27},{0x37,0x36,0x38,0x1e}};
    for (int layout=0;layout<2;layout++) {
        flick_set_us_layout(layout);
        for (int i=0;i<3;i++) {
            for (int j=0;j<(i==0?5:4);j++) {
                cell(symbols[i],dx[j],dy[j]);
                expect_usage(key_count-1,layout ? us[i][j] : jis[i][j]);
                bool plain = (i==0 && (j==2 || (j==0 && !layout))) ||
                             (i==1 && j==0 && layout) || (i==2 && j<2);
                assert(keys[key_count-1].modifiers==(plain ? 0 : 2));
            }
        }
    }
    cell(2,0,0); cell(2,0,0);
    expect_usage(key_count-2,0x2a); expect_usage(key_count-1,5);
    cell(5,0,0); expect_usage(key_count-2,0x2a); expect_usage(key_count-1,4);
    size_t n = key_count;
    cell(0,0,0); cell(2,0,0); assert(key_count==n+1); expect_usage(n,4);
    n = key_count;
    cell(14,0,0); cell(19,0,0); assert(key_count==n+2);
    expect_usage(n,0x28); expect_usage(n+1,0x28);
    cell(15,0,0); assert(flick_view().mode==FLICK_KANA); expect_usage(key_count-1,0x90);
    cell(10,0,0);
    stroke(60,24,0,0); assert(flick_view().mode==FLICK_ENGLISH);
}
static void test_tracking(void)
{
    init();
    const int y=cell_y(2);
    // A short flick has its own entry, exit and axis hysteresis.
    ev(TOUCH_DOWN,360,y);
    ev(TOUCH_MOVE,343,y); assert(!strcmp(flick_hint(),"か"));
    ev(TOUCH_MOVE,342,y); assert(!strcmp(flick_hint(),"き"));
    ev(TOUCH_MOVE,345,y); assert(!strcmp(flick_hint(),"き"));
    ev(TOUCH_MOVE,345,y-16); assert(!strcmp(flick_hint(),"き"));
    ev(TOUCH_MOVE,345,y-24); assert(!strcmp(flick_hint(),"く"));
    ev(TOUCH_MOVE,360,y-8); assert(!strcmp(flick_hint(),"く"));
    ev(TOUCH_MOVE,360,y-7); assert(!strcmp(flick_hint(),"か"));
    ev(TOUCH_UP,360,y-7); pending_is("か");
    clock_us += 700000; // Start a new character after the multi-tap window.
    ev(TOUCH_DOWN,360,y);
    ev(TOUCH_MOVE,346,y+11); assert(!strcmp(flick_hint(),"か"));  // 17.8 px
    ev(TOUCH_MOVE,346,y+12); assert(!strcmp(flick_hint(),"き"));  // 18.4 px
    ev(TOUCH_UP,355,y+2); pending_is("き"); // No surprise tap at lift.
    ev(TOUCH_DOWN,360,y); ev(TOUCH_UP,360,y-28); pending_is("く");
    cell(0,0,-20); expect_usage(key_count-1,0x52); // Cursor key retains its shorter stroke.
    // One touch crossing into the next key keeps its original cell.
    ev(TOUCH_DOWN,360,y); ev(TOUCH_UP,535,y); pending_is("け");
    size_t n = key_count;
    ev(TOUCH_DOWN,710,500); ev(TOUCH_MOVE,720,500); ev(TOUCH_UP,710,500);
    assert(key_count == n);
}

static void test_key_seams(void)
{
    init();
    const int x=ui_col_edge(2), y=cell_y(2);
    stroke(x-1,y,0,0); stroke(x,y,0,0);
    stroke(cell_x(8),UI_KEY_TOP+UI_ROW_H,0,0);
    stroke(ui_col_edge(4),cell_y(4),0,0);
    assert(key_count==0);
    stroke(x+UI_KEY_INSET,y,0,0); pending_is("か");
    clock_us+=700000;
    ev(TOUCH_DOWN,x-1,y); ev(TOUCH_MOVE,x+8,y); ev(TOUCH_UP,x+8,y);
    pending_is("か");
    ev(TOUCH_DOWN,x+1,y); ev(TOUCH_MOVE,x+8,y); ev(TOUCH_UP,x+8,y);
    pending_is("き");
    size_t count=key_count;
    ev(TOUCH_DOWN,ui_col_edge(4),y); ev(TOUCH_MOVE,ui_col_edge(4)+9,y);
    ev(TOUCH_UP,ui_col_edge(4)+9,y); assert(key_count==count);
    // Once a real key is acquired a flick can freely cross a seam.
    cell(2,-95,0); pending_is("き");
    // The two rows of Return share one visible key.
    size_t before=key_count;
    stroke(cell_x(14),UI_KEY_TOP+3*UI_ROW_H,0,0);
    assert(key_count==before+1); expect_usage(before,0x28);
}

static void test_short_flick_and_lift(void)
{
    const int x=cell_x(2),y=cell_y(2);
    const int dir[][2]={{-1,0},{0,-1},{1,0},{0,1}};
    const char *expected[]={"き","く","け","こ"};
    for(unsigned i=0;i<4;++i) {
        init();
        int dx=dir[i][0],dy=dir[i][1];
        ev(TOUCH_DOWN,x,y); ev(TOUCH_MOVE,x+7*dx,y+7*dy);
        ev(TOUCH_MOVE,x+15*dx,y+15*dy);
        assert(!key_count && !strcmp(flick_hint(),expected[i]));
        ev(TOUCH_UP,x,y); pending_is(expected[i]);
        ev(TOUCH_DOWN,x,y); ev(TOUCH_MOVE,x-dx,y-dy);
        ev(TOUCH_UP,x+22*dx,y+22*dy); pending_is("か");
        ev(TOUCH_DOWN,x,y); ev(TOUCH_UP,x+35*dx,y+35*dy);
        pending_is(expected[i]);
    }
}

static void test_delete_target(void)
{
    init();
    const int x=cell_x(4), y=cell_y(4);
    ev(TOUCH_DOWN,x,y); ev(TOUCH_MOVE,x-27,y+15); ev(TOUCH_UP,x-26,y+12);
    assert(key_count==1); expect_usage(0,0x2a);
    stroke(x,y,28,-24);
    assert(key_count==2); expect_usage(1,0x2a);
    stroke(x,y,0,UI_ROW_H);
    ev(TOUCH_DOWN,x,y); ev(TOUCH_MOVE,cell_x(3),y); ev(TOUCH_UP,x,y);
    assert(key_count==2);
    cell(3,0,0); expect_usage(2,0x90); pending_is("さ");
}

static void test_symbols(void)
{
    init();
    cell(15,0,0);
    const int cells[] = {1,2,3,6,7,8,11,12,13,16,17,18,19};
    const char glyphs[] = "!@#$%&+*(_):?";
    const char *const hints[] = {"!","@","#","$","%","&","+","*","(","_",")",":","?"};
    const uint8_t jis[] = {0x1e,0x2f,0x20,0x21,0x22,0x23,0x33,0x34,0x25,0x87,0x26,0x34,0x38};
    const uint8_t us[]  = {0x1e,0x1f,0x20,0x21,0x22,0x24,0x2e,0x25,0x26,0x2d,0x27,0x33,0x38};
    for (int layout = 0; layout < 2; ++layout) {
        assert(flick_view().us_layout == (layout == 1));
        for (size_t i = 0; i < sizeof cells/sizeof *cells; ++i) {
            int x=cell_x(cells[i]), y=cell_y(cells[i]);
            ev(TOUCH_DOWN,x,y); ev(TOUCH_MOVE,x,y-50);
            assert(!strcmp(flick_hint(),hints[i])); ev(TOUCH_UP,x,y-50);
            expect_usage(key_count-1,layout ? us[i] : jis[i]);
            assert(keys[key_count-1].modifiers == (!layout && (glyphs[i]=='@' || glyphs[i]==':') ? 0 : 2));
        }
        cell(10,0,-50);
        assert(flick_view().layout_menu);
        stroke(layout ? 42 : 127,32,0,0);
        assert(!flick_view().layout_menu);
    }
    cell(10,0,-50);
    stroke(42,32,85,0);  // Sliding across the options leaves the setting alone.
    assert(flick_view().layout_menu && !flick_view().us_layout);
    cell(10,0,0); assert(flick_view().mode==FLICK_ENGLISH && !flick_view().layout_menu);
    cell(10,0,0); assert(flick_view().mode==FLICK_NUMBERS && !flick_view().us_layout);
    flick_set_us_layout(true);
    flick_cancel();
    assert(flick_view().us_layout);  // A display/route change preserves the user's layout.
}

static mouse_t sum_motion(size_t start)
{
    mouse_t sum = {0};
    for (size_t i=start; i<mouse_count; ++i) {
        sum.dx += mouse_reports[i].dx;
        sum.dy += mouse_reports[i].dy;
    }
    return sum;
}
// Emulate acquisition at the panel rate and the real tick between samples.
static void sweep(int x, int y, int dx, int dy, int samples, int period_us)
{
    assert(period_us % 4000 == 0);
    ev(TOUCH_DOWN,x,y);
    for (int i=1; i<=samples; ++i) {
        for (int t=4000; t<=period_us; t+=4000) {
            clock_us += 4000;
            if (t==period_us)
                flick_input((touch_event_t){.kind=TOUCH_MOVE,.x=x+dx*i/samples,
                                            .y=y+dy*i/samples},clock_us);
            flick_tick(clock_us);
        }
    }
    // On the real panel, normally the last MOVE precedes UP by a full sample.
    for (int i=0; i<3; ++i) { clock_us += 4000; flick_tick(clock_us); }
    ev(TOUCH_UP,x+dx,y+dy);
}

static void test_pointer(void)
{
    init(); pad();
    stroke(150,150,0,0); assert(mouse_count == 2);
    assert(mouse_reports[0].buttons == 1 && mouse_reports[1].buttons == 0);
    size_t n = mouse_count;
    sweep(150,150,44,0,2,16000);
    assert(sum_motion(n).dx == 399); // Fast: (44 - 3 px initial dead zone) * 9.75
    n = mouse_count;
    sweep(690,200,0,-80,4,16000); assert(sum_motion(n).dy == -750);
    for (; n<mouse_count; ++n) assert(mouse_reports[n].wheel == 0);
    n = mouse_count;
    stroke(660,640,0,0); assert(mouse_reports[n].buttons == 2);
    stroke(320,640,0,0); assert(flick_view().drag && mouse_reports[n+2].buttons == 1);
    n = mouse_count;
    sweep(150,150,54,0,3,12000); assert(sum_motion(n).dx == 497);
    for (; n<mouse_count; ++n) assert(mouse_reports[n].buttons == 1);
    ev(TOUCH_CANCEL,130,140); assert(!flick_view().drag && mouse_reports[n].buttons == 0);
    stroke(320,640,0,0); pad(); assert(!flick_view().drag && mouse_reports[n+2].buttons == 0);
    pad();
    n = mouse_count;
    reject_mouse_release = true;
    stroke(660,640,0,0);
    assert(mouse_reports[n].buttons == 2 && mouse_count == n+1);
    reject_mouse_release = false; flick_tick(clock_us); assert(mouse_reports[n+1].buttons == 0);
    n = mouse_count;
    ev(TOUCH_DOWN,150,150); clock_us += 400000; ev(TOUCH_UP,150,150);
    assert(n == mouse_count);
    stroke(230,650,35,0); assert(n == mouse_count);
    // A realistic fast diagonal keeps its distance and heading in signed-8-bit reports.
    sweep(120,250,330,-66,22,12000); mouse_t sum = sum_motion(n);
    assert(sum.dx == 3188 && sum.dy == -633);
    for (; n<mouse_count; ++n) {
        assert(mouse_reports[n].dx>0 && mouse_reports[n].dy<=0);
        assert(abs(mouse_reports[n].dx + 5*mouse_reports[n].dy) <= 12);
    }
    // Precision range: a slow 2mm stroke advances once per sensor pixel
    // after crossing the three-pixel tap tolerance.
    sweep(220,150,-20,0,20,12000);
    assert(sum_motion(n).dx == -17 && mouse_reports[n].dx == -1);
    n = mouse_count;
    sweep(220,150,20,0,20,80000);
    assert(sum_motion(n).dx==17);
    n = mouse_count;
    sweep(220,150,140,0,10,80000);  // Fractional gain, gaps exceed the retry window.
    assert(sum_motion(n).dx==154);
    n = mouse_count;
    sweep(220,150,60,0,10,12000);
    assert(sum_motion(n).dx > 215 && sum_motion(n).dx < 245); // mid-speed
    n = mouse_count;
    reject_motion = true;
    ev(TOUCH_DOWN,100,150); ev(TOUCH_MOVE,110,150); flick_tick(clock_us+5000);
    assert(mouse_count==n);
    reject_motion = false; flick_tick(clock_us+10000);
    assert(sum_motion(n).dx==68);
    clock_us+=10000; ev(TOUCH_UP,110,150);
    n=mouse_count;
    reject_motion=true;
    stroke(100,150,80,0);
    reject_motion=false; flick_tick(clock_us+5000); assert(mouse_count==n); // no tail after lift
    ev(TOUCH_DOWN,100,150); ev(TOUCH_MOVE,150,150); flick_cancel();
    flick_tick(clock_us+5000); assert(mouse_count==n);
    ev(TOUCH_DOWN,100,150); ev(TOUCH_MOVE,150,150);
    flick_tick(clock_us+101000); assert(mouse_count==n);
}

static void test_pointer_braking(void)
{
    init(); pad();
    int x=100;
    ev(TOUCH_DOWN,x,250);
    // Same contact throughout: approach at 150 mm/s and then correct slowly.
    for (int i=0; i<20; ++i) {
        int period=(i%2 && i>=8) ? 24000 : 16000;
        x += i < 8 ? 24 : 1;
        clock_us+=period-8000;
        flick_input((touch_event_t){.kind=TOUCH_MOVE,.x=x,.y=250},clock_us);
        size_t first=mouse_count;
        for (int t=0; t<=8000; t+=4000) {
            if(t) clock_us+=4000;
            flick_tick(clock_us);
        }
        if(i>=8) assert(sum_motion(first).dx==1);   // also the first correction after braking
        else if(i>0) assert(sum_motion(first).dx==234); // 24 * 9.75
    }
    ev(TOUCH_UP,x,250);
}

static void test_coarse_pointer_samples(void)
{
    init(); pad();
    ev(TOUCH_DOWN,100,250);
    int x=100;
    for (int i=0; i<16; ++i) {
        // Constant horizontal sweep, with ±1 sensor pixel of cross-axis noise.
        // A new sensor position arrives every 16ms; the HID task ticks at 4ms.
        x+=16;
        clock_us+=4000;
        size_t first=mouse_count;
        flick_input((touch_event_t){.kind=TOUCH_MOVE,.x=x,.y=250+(i%2 ? -1 : 1)},clock_us);
        for (int t=0;t<4;++t) {
            if (t) clock_us+=4000;
            size_t before=mouse_count;
            flick_tick(clock_us); flick_tick(clock_us);
            assert(mouse_count-before<=1); // no bursts even on duplicate timestamps
        }
        if (i) assert(mouse_count-first>=3);
        for (size_t j=first;j<mouse_count;++j) {
            assert(mouse_reports[j].dy==0 && mouse_reports[j].dx>0);
            if (i) assert(mouse_reports[j].dx<=53);
        }
    }
    ev(TOUCH_UP,x,250);
    size_t after=mouse_count; clock_us+=60000; flick_tick(clock_us);
    assert(mouse_count==after);
    // Delivering several historical MOVE snapshots together creates no new
    // output until real service time; crossing a pair/cancel clears residuals.
    ev(TOUCH_DOWN,100,250);
    for (int i=1;i<=8;++i) ev(TOUCH_MOVE,100+10*i,250);
    assert(mouse_count==after);
    flick_tick(clock_us);
    assert(mouse_count==after+1 && mouse_reports[after].dx<=127);
    ev(TOUCH_CANCEL,180,250); flick_tick(clock_us+10000); assert(mouse_count==after+1);
    // A short stationary tap may shift by several pixels only at lift.
    after=mouse_count;
    ev(TOUCH_DOWN,100,250); ev(TOUCH_MOVE,102,249); ev(TOUCH_UP,104,245);
    assert(mouse_count==after+2);
    assert(mouse_reports[after].buttons==1 && mouse_reports[after+1].buttons==0);
    assert(sum_motion(after).dx==0 && sum_motion(after).dy==0);
    // A lift-only jump across the pad supplies neither motion nor a valid tap.
    after=mouse_count;
    stroke(100,250,400,0); flick_tick(clock_us+5000); assert(mouse_count==after);
    // Established motion is finished identically with or without a lift outlier.
    ev(TOUCH_DOWN,100,250); ev(TOUCH_MOVE,110,250); ev(TOUCH_UP,110,250);
    mouse_t measured=sum_motion(after);
    assert(measured.dx>0 && measured.dy==0);
    after=mouse_count;
    ev(TOUCH_DOWN,100,250); ev(TOUCH_MOVE,110,250); ev(TOUCH_UP,560,420);
    assert(sum_motion(after).dx==measured.dx && sum_motion(after).dy==0);
    for (size_t i=after; i<mouse_count; ++i) assert(!mouse_reports[i].buttons);
    after=mouse_count; flick_tick(clock_us+5000); assert(mouse_count==after);
}
static void pair_ev(touch_kind_t kind,int x,int y,int x2,int y2)
{
    clock_us += 5000;
    flick_input((touch_event_t){.kind=kind,.x=x,.y=y,.x2=x2,.y2=y2},clock_us);
}
static void test_scroll(void)
{
    init(); pad();
    ev(TOUCH_DOWN,200,300);
    pair_ev(TOUCH_PAIR_BEGIN,200,300,340,330);
    pair_ev(TOUCH_PAIR_MOVE,250,307,290,323); // pinch, zero centroid motion
    assert(!mouse_count);
    pair_ev(TOUCH_PAIR_MOVE,250,230,290,264); // centroid moves up 68 px
    assert(mouse_count==1 && mouse_reports[0].wheel==4);
    assert(!mouse_reports[0].dx && !mouse_reports[0].dy && !mouse_reports[0].buttons);
    pair_ev(TOUCH_PAIR_MOVE,260,264,300,298); // back down 34 px
    // The unused 4 px from the first motion are still in the accumulator.
    assert(mouse_count==2 && mouse_reports[1].wheel==-1);
    ev(TOUCH_CANCEL,250,230); ev(TOUCH_UP,250,230);
    assert(mouse_count==2);
    // Starting on a soft button or a kana key with two fingers can't click or type.
    ev(TOUCH_DOWN,280,620);
    pair_ev(TOUCH_PAIR_BEGIN,280,620,340,330);
    pair_ev(TOUCH_PAIR_MOVE,280,500,340,210);
    ev(TOUCH_CANCEL,280,500); assert(mouse_count==2 && !flick_view().drag);
    pad();
    size_t n=key_count;
    ev(TOUCH_DOWN,350,210); pair_ev(TOUCH_PAIR_BEGIN,350,210,425,235);
    pair_ev(TOUCH_PAIR_MOVE,350,100,425,160);
    ev(TOUCH_CANCEL,350,100); ev(TOUCH_UP,350,100);
    assert(key_count==n && mouse_count==2);
}
static void pad_sample(touch_track_t *track, int count, int y, int y2)
{
    uint8_t raw[TOUCH_FRAME_BYTES]={count,0x80,100,(y>>8)&15,(uint8_t)y,0,0,
                                     0x80,200,0x10|((y2>>8)&15),(uint8_t)y2};
    clock_us += 5000;
    touch_event_t e=touch_decode(track,raw);
    if (e.kind!=TOUCH_NONE) flick_input(e,clock_us);
}
static void test_intermittent_two_finger_scroll(void)
{
    init(); pad();
    touch_track_t track={0};
    // One finger crosses the footer; the pair centroid stays on the pad. The
    // panel merges the pair for a frame every 5 pixels, well below one detent.
    pad_sample(&track,1,470,0);
    for (int offset=0; offset<=80; offset+=5) {
        pad_sample(&track,2,470-offset,580-offset);
        pad_sample(&track,1,470-offset,0);
    }
    int sum=0;
    for (size_t i=0;i<mouse_count;++i) {
        assert(!mouse_reports[i].dx && !mouse_reports[i].dy && !mouse_reports[i].buttons);
        sum+=mouse_reports[i].wheel;
    }
    assert(sum==5 && flick_pad_stats().resumes==16);
    assert(flick_pad_stats().separation_x==100 && flick_pad_stats().separation_y==110);
    size_t n=mouse_count;
    pad_sample(&track,1,140,0); // lone finger never causes cursor motion/click
    pad_sample(&track,2,150,510); // only one finger jumps: reset baseline
    pad_sample(&track,1,150,0);
    clock_us+=200000;
    pad_sample(&track,2,100,460); // both move, but gap exceeds grace
    pad_sample(&track,1,100,0);
    pad_sample(&track,0,0,0);
    assert(mouse_count==n);
    stroke(150,150,0,0); assert(mouse_count==n+2); // new real single tap
}

static void test_visible_hit_targets(void)
{
    init();
    stroke(360,UI_STATUS_H/2,0,0);
    stroke(90,39,0,0); stroke(380,96,0,0); stroke(9,140,0,0);
    assert(key_count == 0 && flick_view().mode == FLICK_KANA);
    // The blank margins outside the compact key block do not activate edge keys.
    stroke(UI_KEY_LEFT-1,cell_y(0),0,0); stroke(UI_KEY_RIGHT,cell_y(4),0,0);
    stroke(cell_x(19),UI_KEY_BOTTOM,0,0);
    assert(key_count==0 && flick_view().selected<0);
    ev(TOUCH_DOWN,644,620); assert(flick_view().selected==14);
    ev(TOUCH_UP,644,620); expect_usage(key_count-1,0x28);
    ev(TOUCH_DOWN,380,UI_KEY_TOP+1);
    assert(!strcmp(flick_choice(0),"か") && !strcmp(flick_choice(4),"こ"));
    assert(!strcmp(flick_choice(5),""));
    ev(TOUCH_CANCEL,380,UI_KEY_TOP+1);
    cell(10,0,0); assert(flick_view().mode==FLICK_ENGLISH);
    stroke(50,32,0,0);assert(flick_view().mode==FLICK_ENGLISH);
    cell(10,0,0); assert(flick_view().mode==FLICK_NUMBERS);
    stroke(50,32,0,0);assert(!flick_view().layout_menu);
    pad(); assert(flick_view().mode==FLICK_PAD);
    pad(); assert(flick_view().mode==FLICK_NUMBERS);
    cell(15,0,0); assert(flick_view().mode==FLICK_KANA);
}
static uint32_t used_version;
static unsigned used_action, actions;
static bool candidate(uint32_t version, unsigned action)
{
    used_version=version; used_action=action; ++actions;
    return true;
}

static void test_candidate_gestures(void)
{
    init();
    actions=0;
    flick_set_candidate_handler(candidate);
    cell(9,0,0); assert(key_count == 1); expect_usage(0,0x2c);
    size_t before_newline=key_count;
    cell(14,0,0);
    assert(key_count==before_newline && actions==1 && used_action==CANDIDATE_NEWLINE);
    actions=0;
    cell(19,0,0); assert(actions==1 && used_action==CANDIDATE_NEWLINE && key_count==before_newline);
    actions=0;
    send_tap(); expect_usage(key_count-1,0x28);
    assert(keys[key_count-1].modifiers==0);
    size_t keys_before = key_count;
    stroke(cell_x(19),cell_y(19),0,-20); assert(key_count==keys_before);
    stroke(330,UI_CHOICES_Y+16,0,0); assert(!actions);
    flick_set_candidate_frame(7,true);
    const int gap = (UI_CANDIDATE_HIT_BOTTOM + UI_KEY_TOP)/2;
    stroke(360,gap,0,0); stroke(UI_SEND_LEFT+2,gap,0,0);
    assert(actions==0 && key_count==keys_before);
    // Sliding from a candidate into Send, or from Send out and back, must never send.
    stroke(UI_SEND_LEFT-10,UI_CHOICES_Y+8,20,-24);
    ev(TOUCH_DOWN,UI_SEND_LEFT+3,UI_CHOICES_Y-16); ev(TOUCH_MOVE,UI_SEND_LEFT-2,UI_CHOICES_Y-16); ev(TOUCH_UP,UI_SEND_LEFT+3,UI_CHOICES_Y-16);
    assert(actions==0 && key_count==keys_before);
    stroke(350,UI_CHOICES_Y-1,0,0);
    stroke(360,UI_CHOICES_Y+16,0,-40);
    assert(actions==0); // Text row is inert, including a swipe into it.
    for (int i=0; i<3; ++i) {
        stroke(150+i*208,UI_CHOICES_Y+16,2,1);
        assert(actions==(unsigned)i+1 && used_version==7 && used_action==(unsigned)i);
    }
    stroke(350,UI_CHOICES_Y+16,29,17); assert(actions==3); // Neither a stable tap nor a swipe.
    stroke(350,UI_CHOICES_Y+16,8,5); assert(actions==4 && used_action==1);
    stroke(UI_CANDIDATE_X+208,UI_CHOICES_Y+16,0,0); stroke(UI_CANDIDATE_X-10,UI_CHOICES_Y+16,0,0); stroke(350,UI_CANDIDATE_HIT_BOTTOM+1,0,0);
    ev(TOUCH_DOWN,350,UI_CHOICES_Y+16); ev(TOUCH_MOVE,377,UI_CHOICES_Y+16); ev(TOUCH_UP,350,UI_CHOICES_Y+16);
    assert(actions==4);
    stroke(UI_CANDIDATE_X+203,UI_CHOICES_Y+16,12,0); assert(actions==4); // Do not choose a different slot at lift.
    actions=3;
    stroke(520,UI_CHOICES_Y+16,-140,3); assert(actions==4 && used_action==CANDIDATE_NEXT);
    stroke(120,UI_CHOICES_Y+16,150,-3); assert(actions==5 && used_action==CANDIDATE_PREVIOUS);
    stroke(350,UI_CHOICES_Y+16,4,48); assert(actions==5);
    ev(TOUCH_DOWN,350,UI_CHOICES_Y+16); flick_set_candidate_frame(8,true); ev(TOUCH_UP,350,UI_CHOICES_Y+16);
    ev(TOUCH_DOWN,350,UI_CHOICES_Y+16); flick_set_candidate_frame(9,false); ev(TOUCH_UP,350,UI_CHOICES_Y+16);
    assert(actions==5 && key_count==keys_before);
}
// Replay raw FT samples through the same decoder and gesture timer used by the board.
static void kana_frame(touch_track_t *track,int count,int flag,int id,int x,int y)
{
    uint8_t frame[TOUCH_FRAME_BYTES]={count,(flag<<6)|(x>>8),x,(id<<4)|(y>>8),y};
    clock_us+=5000;
    touch_event_t e=touch_decode(track,frame);
    flick_tick(clock_us);
    if(e.kind!=TOUCH_NONE) flick_input(e,clock_us);
}
static void test_kana_contact_gap(void)
{
    touch_track_t track={0};
    const int cells[]={1,2,3,6,7};
    const char *left[]={"い","き","し","ち","に"};
    for(unsigned i=0;i<sizeof(cells)/sizeof(cells[0]);++i) {
        int x=cell_x(cells[i]), y=cell_y(cells[i]);
        kana_frame(&track,1,0,1,x,y);
        clock_us+=400000;flick_tick(clock_us); // Holding alone cannot enter the centre kana.
        assert(!*composer.text && !key_count);
        kana_frame(&track,1,2,1,x-18,y);
        assert(!*composer.text && !strcmp(flick_hint(),left[i]));
        kana_frame(&track,0,0,0,0,0);
        clock_us+=25000;flick_tick(clock_us);
        assert(!strcmp(composer.text,left[i]) && !key_count && !device_link_queued());
        compose_clear();
    }
    const int x=cell_x(2), y=cell_y(2);
    kana_frame(&track,1,0,1,x,y);
    kana_frame(&track,0,0,0,0,0);
    assert(!*composer.text && !key_count);
    kana_frame(&track,1,2,1,x-19,y);
    assert(!*composer.text && !strcmp(flick_hint(),"き"));
    kana_frame(&track,1,2,1,x-11,y);
    kana_frame(&track,1,1,1,x-4,y);
    assert(!strcmp(composer.text,"き") && !key_count);
    compose_clear();
    // Two nearby kana keys may reuse an ID and the second DOWN flag may be missed.
    int seam=ui_col_edge(2);
    kana_frame(&track,1,0,1,seam-24,y);
    kana_frame(&track,0,0,0,0,0);
    kana_frame(&track,1,2,1,seam+26,y);
    kana_frame(&track,0,0,0,0,0);
    clock_us+=25000;flick_tick(clock_us);
    assert(!strcmp(composer.text,"あか"));
    compose_clear();flick_cancel();
    // New explicit presses remain separate even if the controller reuses its ID.
    kana_frame(&track,1,0,1,x,y);
    kana_frame(&track,0,0,0,0,0);
    kana_frame(&track,1,0,1,x,y);
    assert(!strcmp(composer.text,"か"));
    kana_frame(&track,0,0,0,0,0);
    clock_us+=25000;flick_tick(clock_us);
    assert(!strcmp(composer.text,"き")); // Two actual taps of the same key.
    compose_clear();flick_cancel();
    kana_frame(&track,1,0,1,x,y);
    kana_frame(&track,0,0,0,0,0);
    ev(TOUCH_CANCEL,x,y);
    clock_us+=30000;flick_tick(clock_us);
    assert(!*composer.text && !key_count);
}
static void test_local(const char *path,const char *pack_path,const char *mobile_path)
{
    FILE *file=fopen(path,"rb");
    assert(file && !fseek(file,0,SEEK_END));
    size_t size=ftell(file); rewind(file);
    static uint8_t *image; image=malloc(size);
    assert(image && fread(image,1,size,file)==size); fclose(file);
    assert(device_dict_open(image,size));
    file=fopen(pack_path,"rb");assert(file && !fseek(file,0,SEEK_END));
    size=ftell(file);rewind(file);static uint8_t *pack;pack=malloc(size);
    assert(pack && fread(pack,1,size,file)==size && phrase_open(pack,size));fclose(file);
    if (mobile_path) {
        file=fopen(mobile_path,"rb");assert(file && !fseek(file,0,SEEK_END));
        size=ftell(file);rewind(file);static uint8_t *index;index=malloc(size);
        assert(index && fread(index,1,size,file)==size && mobile_open(index,size));fclose(file);
    }
    init(); flick_enable_local(); compose_clear();
    cell(1,0,0);cell(1,0,0);assert(!strcmp(composer.text,"い"));
    cell(5,0,0);assert(!strcmp(composer.text,"あ"));
    cell(0,0,0);cell(1,0,0);assert(!strcmp(composer.text,"ああ"));
    compose_clear(); flick_cancel();
    test_kana_contact_gap();
    assert(compose_insert("前の行\nきょう",false)); compose_candidates();
    assert(composer.choices>3); flick_set_candidate_frame(composer.revision,true);
    stroke(400,UI_CHOICES_Y+4,-100,-32);
    assert(composer.page==1 && !strcmp(composer.text,"前の行\nきょう"));
    stroke(300,UI_CHOICES_Y+30,94,40);
    assert(!composer.page);
    stroke(245,UI_CANDIDATE_Y+17,7,54); assert(composer.history==1);
    stroke(245,UI_CANDIDATE_Y+17,4,-54); assert(!composer.history);
    stroke(10,UI_STATUS_H+4,70,9); assert(composer.history==1);
    stroke(245,UI_CANDIDATE_Y+17,-60,4); assert(!composer.history);
    stroke(245,UI_CHOICES_Y+6,5,48); assert(composer.history==1);
    assert(!composer.page && !strcmp(composer.text,"前の行\nきょう"));

    compose_clear();
    assert(compose_insert("きょう",false));
    assert(flick_view().confirm_reading); // Available before the dictionary responds.
    cell(14,0,0);
    assert(!strcmp(composer.text,"きょう") && !flick_view().confirm_reading);
    compose_candidates();
    assert(!composer.choices && !device_link_queued() && !key_count);
    cell(19,0,0);
    assert(!strcmp(composer.text,"きょう\n") && !device_link_queued() && !key_count);
    compose_clear();
    assert(compose_insert("前の行",false));
    cell(19,0,0); assert(!strcmp(composer.text,"前の行\n") && !device_link_queued() && !key_count);
    assert(compose_insert("次の行",false)); cell(14,0,0);
    assert(!strcmp(composer.text,"前の行\n次の行\n") && !device_link_queued() && !key_count);
    compose_clear();
    const char *readings[]={"きょうはがっこうにいく","あしたはあめです","おなかがすいた","はじめまして"};
    const char *sentences[]={"今日は学校に行く","明日は雨です","お腹が空いた","初めまして"};
    const unsigned slots[]={0,0,0,mobile_path?0:1};
    for (size_t n=0;n<sizeof(readings)/sizeof(readings[0]);++n) {
        assert(compose_insert(readings[n],false));compose_candidates();
        unsigned pick=slots[n];
        assert(pick<composer.choices && !strcmp(composer.words[pick],sentences[n]));
        flick_set_candidate_frame(composer.revision,true);stroke(pick_center(pick),UI_CHOICES_Y+16,0,0);
        assert(!strcmp(composer.text,sentences[n]) && !key_count && !flick_view().confirm_reading);
        compose_clear();
    }
    assert(compose_insert("こうしょう",false));compose_candidates();
    choice_page_t short_page=compose_current_page();
    assert(short_page.columns>=4);
    char fourth[DEVICE_TEXT_MAX+1];strcpy(fourth,composer.words[3]);
    flick_set_candidate_frame(composer.revision,true);
    stroke(UI_CANDIDATE_X+composer.choice_end[short_page.columns-1]-1,UI_CHOICES_Y+24,0,0);
    assert(!strcmp(composer.text,"こうしょう"));
    stroke(pick_center(3),UI_CHOICES_Y+24,0,0);
    assert(!strcmp(composer.text,fourth));
    compose_clear();
    // The old three-column boundary is now inside the first of two long labels.
    compose_insert("きょうはがっこうにいく",false);compose_candidates();
    assert(compose_current_page().columns==2 && composer.choices>2);
    flick_set_candidate_frame(composer.revision,true);
    stroke(UI_CANDIDATE_X+composer.choice_end[0],UI_CHOICES_Y+24,0,0);
    assert(!strcmp(composer.text,"きょうはがっこうにいく"));
    stroke(UI_CANDIDATE_X+UI_CANDIDATE_W/3+24,UI_CHOICES_Y+24,0,0);
    assert(!strcmp(composer.text,"今日は学校に行く"));
    compose_clear();
    compose_insert("きょうはがっこうにいく",false);compose_candidates();
    flick_set_candidate_frame(composer.revision,true);
    stroke(UI_CANDIDATE_X+UI_CANDIDATE_W/2,UI_CHOICES_Y+24,-120,0);
    choice_page_t next_page=compose_current_page();
    assert(next_page.first==2);
    char picked[DEVICE_TEXT_MAX+1];strcpy(picked,composer.words[next_page.first]);
    flick_set_candidate_frame(composer.revision,true);
    stroke(pick_center(next_page.first),UI_CHOICES_Y+24,0,0);
    assert(!strcmp(composer.text,picked));
    compose_clear();
    assert(compose_insert("とくに",false));compose_candidates();assert(!strcmp(composer.words[0],"特に"));compose_clear();
    for(unsigned i=0;i<75;++i) assert(compose_insert("あ",false));
    compose_candidates(); assert(composer.choices && composer.start==0);compose_clear();
    stroke(100,36,0,0); stroke(UI_BATTERY_X-24,36,0,0); stroke(UI_BATTERY_X+20,36,0,0);
    assert(flick_local() && flick_view().mode==FLICK_KANA && !key_count);
    pad(); assert(flick_view().mode==FLICK_PAD); pad(); assert(flick_view().mode==FLICK_KANA);
    cell(2,0,0); cell(16,0,0); cell(6,0,-50); cell(16,0,0);
    cell(2,0,50); cell(1,0,-50);
    assert(!strcmp(composer.text,"がっこう") && !key_count);
    compose_candidates(); assert(!strcmp(composer.words[0],"学校"));
    flick_set_candidate_frame(composer.revision,true); stroke(pick_center(0),UI_CHOICES_Y+16,0,0);
    assert(!strcmp(composer.text,"学校") && !device_link_queued());
    compose_clear(); assert(compose_insert("いいね、これ",false));
    compose_candidates();
    unsigned i=0; while(i<composer.choices && strcmp(composer.words[i],"コレ")) ++i;
    assert(i<composer.choices);
    assert(compose_select_index(i) && !strcmp(composer.text,"いいね、コレ"));
    compose_clear(); cell(1,0,0); cell(1,0,0);
    assert(!strcmp(composer.text,"い"));
    compose_move(-1); compose_erase(); assert(!strcmp(composer.text,"い"));
    compose_move(1); compose_erase(); assert(!*composer.text);
    cell(8,0,0); clock_us+=4000000; flick_tick(clock_us);
    cell(16,0,0); cell(16,0,0);
    assert(!strcmp(composer.text,"ぱ") && !key_count);
    compose_clear();
    candidate_set_route(HID_ROUTE_USB);
    uint8_t p[CANDIDATE_PAYLOAD]={DEVICE_POLL,1,0,0,0,0,0,DEVICE_META,3,4,5};
    candidate_receive(HID_ROUTE_USB,p,sizeof p);
    // English starts a local word even when a host field is available.
    cell(10,0,0);
    cell(2,0,0); cell(2,-50,0); cell(2,0,-50);
    compose_candidates();
    assert(!strcmp(composer.text,"abc") && !key_count && composer.choices==1);
    assert(!strcmp(composer.words[0],"ABC"));
    flick_set_candidate_frame(composer.revision,true);
    stroke(pick_center(0),UI_CHOICES_Y+22,0,0);
    assert(!strcmp(composer.text,"ABC") && !device_link_queued());
    compose_candidates(); assert(!composer.choices);
    cell(9,0,0); cell(3,0,0); cell(3,0,0); // Space, d -> e by multitap.
    compose_candidates();
    assert(!strcmp(composer.text,"ABC e") && !strcmp(composer.words[0],"E"));
    compose_clear();
    compose_insert("前abc後",false); compose_move(-1); compose_candidates();
    assert(compose_select(0) && !strcmp(composer.text,"前ABC後"));
    compose_clear(); cell(15,0,0);
    compose_insert("きょうはがっこうにいく",false);compose_candidates();
    flick_set_candidate_frame(composer.revision,true);stroke(pick_center(0),UI_CHOICES_Y+16,0,0);
    assert(!strcmp(composer.text,"今日は学校に行く") && !device_link_queued());
    compose_clear();
    // Convert a word, continue on the same line, then deliver the entire draft once.
    cell(8,0,0); cell(3,-50,0); cell(16,0,0); cell(11,50,0);
    assert(!strcmp(composer.text,"はじめ"));
    compose_candidates();
    unsigned first=0;
    while(first<composer.choices && strcmp(composer.words[first],"初め")) ++first;
    assert(first<composer.choices);
    while (first>=compose_current_page().first+compose_current_page().columns) compose_page(1);
    flick_set_candidate_frame(composer.revision,true);
    stroke(pick_center(first),UI_CHOICES_Y+16,0,0);
    assert(!strcmp(composer.text,"初め") && !device_link_queued());

    static uint8_t before[2][CANDIDATE_STRIP_BYTES],after[2][CANDIDATE_STRIP_BYTES];
    compose_render(before[0],before[1],NULL,0);
    cell(11,0,0); cell(3,-50,0); cell(6,50,0);
    assert(!strcmp(composer.text,"初めまして") && !device_link_queued());
    cell(0,-50,0); cell(4,0,0);
    assert(!strcmp(composer.text,"初めまて"));
    cell(3,-50,0); cell(5,50,0);
    compose_candidates();
    assert(composer.start==strlen("初め") && !strcmp(composer.text,"初めまして"));
    compose_render(after[0],after[1],NULL,0);
    // Compare both brightness planes for the two leading glyphs, excluding the old caret.
    for(unsigned plane=0;plane<2;++plane) {
        unsigned head_ink=0,tail_ink=0;
        for(unsigned row=0;row<CANDIDATE_CONTEXT_HEIGHT;++row) {
            unsigned start=row*(CANDIDATE_STRIP_WIDTH/8);
            assert(!memcmp(before[plane]+start,after[plane]+start,7));
            for(unsigned col=0;col<7;++col) head_ink+=after[plane][start+col];
            for(unsigned col=8;col<18;++col) tail_ink+=after[plane][start+col];
        }
        assert(head_ink && tail_ink);
    }
    send_tap();
    assert(device_link_queued()==1 && !*composer.text);
    candidate_receive(HID_ROUTE_USB,p,sizeof p);
    unsigned phrase_size=reply[3];
    assert(phrase_size==strlen("初めまして"));
    p[5]=reply[0];p[6]=reply[1];
    char delivered[DEVICE_TEXT_MAX+1]={0};
    for(unsigned offset=0;offset<phrase_size;offset+=4) {
        p[7]=offset/4;candidate_receive(HID_ROUTE_USB,p,sizeof p);
        memcpy(delivered+offset,reply+3,phrase_size-offset<4?phrase_size-offset:4);
    }
    assert(!strcmp(delivered,"初めまして"));
    p[0]=DEVICE_ACK;candidate_receive(HID_ROUTE_USB,p,sizeof p);candidate_receive(HID_ROUTE_USB,p,sizeof p);
    assert(device_link_queued()==0);
    p[0]=DEVICE_POLL;p[7]=DEVICE_META;
    compose_insert("きょう",false);compose_candidates();
    assert(!strcmp(composer.words[0],"今日") && compose_select(0));
    assert(!strcmp(composer.text,"今日") && !device_link_queued());
    send_tap();
    assert(device_link_queued()==1 && !*composer.text);
    compose_insert("、",false); assert(compose_commit(false));
    candidate_receive(HID_ROUTE_USB,p,sizeof p);
    assert(reply[3]==6 && !memcmp(p+8,reply+4,3));p[5]=reply[0];p[6]=reply[1];p[7]=0;
    candidate_receive(HID_ROUTE_USB,p,sizeof p);assert(!memcmp(reply+3,"今日",4));
    p[7]=1;candidate_receive(HID_ROUTE_USB,p,sizeof p);assert(!memcmp(reply+3,&"今日"[4],2));
    p[0]=DEVICE_ACK;candidate_receive(HID_ROUTE_USB,p,sizeof p);candidate_receive(HID_ROUTE_USB,p,sizeof p);
    assert(device_link_queued()==1);
    p[0]=DEVICE_POLL;p[7]=DEVICE_META;p[1]=2;candidate_receive(HID_ROUTE_USB,p,sizeof p);
    assert(reply[3]==0);char recovered[DEVICE_TEXT_MAX+1];
    assert(device_link_recover(recovered) && !strcmp(recovered,"、"));
    compose_clear();
    for(unsigned j=0;j<80;j++) assert(compose_insert("あ",false));
    assert(strlen(composer.text)==240 && !compose_insert("い",false) && strlen(composer.text)==240);
    compose_clear(); compose_insert("これ後",false);compose_move(-1);compose_candidates();
    unsigned kata=0;
    while(kata<composer.choices && strcmp(composer.words[kata],"コレ")) ++kata;
    assert(kata<composer.choices && (mobile_path || kata==0));
    assert(compose_select_index(kata) && !strcmp(composer.text,"コレ後"));
    assert(!device_link_queued());
    // A user may have already tapped Send before the Mac was allowed to receive.
    // Exercise the actual touch location and preserve the draft across a wake.
    compose_clear();
    candidate_drop(HID_ROUTE_USB);
    size_t keys_before=key_count;
    assert(compose_insert("テスト",false) && !composer.owner);
    device_link_preview(composer.owner,composer.text);
    stroke(688,154,0,0);
    assert(composer.blocked && !strcmp(composer.text,"テスト") && !device_link_queued());
    candidate_set_route(HID_ROUTE_NONE);
    candidate_set_route(HID_ROUTE_USB);
    p[0]=DEVICE_POLL; p[5]=p[6]=0; p[7]=DEVICE_META; p[12]=DEVICE_PREVIEW_QUERY;
    candidate_receive(HID_ROUTE_USB,p,sizeof p);
    assert(!reply[3] && device_link_status(composer.owner,true)==LINK_MANUAL);
    stroke(688,154,0,0);
    assert(!composer.text[0] && device_link_queued()==1 && key_count==keys_before);
    candidate_receive(HID_ROUTE_USB,p,sizeof p);
    assert(reply[3]==strlen("テスト"));
    p[0]=DEVICE_ACK; p[5]=reply[0]; p[6]=reply[1];
    candidate_receive(HID_ROUTE_USB,p,sizeof p);
    assert(!device_link_queued());
    puts("PASS: physical gesture decoder to offline composition, scoped candidates, transport, idempotent acknowledgement and focus change");
}
int main(int argc,char **argv)
{
    test_kana();
    test_modifier_feedback_and_reports();
    test_modes_and_busy(); test_english_layout();
    test_tracking();
    test_key_seams();
    test_short_flick_and_lift();
    test_delete_target();
    test_symbols();
    test_pointer();
    test_pointer_braking();
    test_coarse_pointer_samples();
    test_scroll();
    test_intermittent_two_finger_scroll();
    test_visible_hit_targets();
    test_candidate_gestures();
    assert(argc==3 || argc==4);test_local(argv[1],argv[2],argc==4 ? argv[3] : NULL);
    puts("flick: kana, correction, modes, queue rejection, click, motion, scroll, drag passed");
}
