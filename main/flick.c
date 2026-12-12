#include "flick.h"
#include "ui_layout.h"
#include "composer.h"
#include "candidate_strip.h"
#include "candidate_wire.h"
#include <stdlib.h>
#include <string.h>

enum { TAP, LEFT, UP, RIGHT, DOWN };
enum { DELETE_CELL = 4, MODIFY_CELL = 16 };
enum { NO_ZONE = -1, POINTER = 20, SCROLL, SEND_ZONE, CONTEXT_ROW, LAYOUT_JIS, LAYOUT_US, KEY_GUTTER };
enum { HID_ENTER = 0x28, HID_BACKSPACE = 0x2a, HID_SPACE = 0x2c,
       HID_RIGHT = 0x4f, HID_LEFT, HID_DOWN, HID_UP, HID_KANA = 0x90, HID_EISU };
enum { EDIT_US = 3000000, TAP_LIMIT_US = 320000, CONTROL_FLICK_PX = 20, TEXT_FLICK_RADIUS = 28, FLICK_HYSTERESIS = 6,
       TAP_SLOP = 10, CONTROL_TAP_SLOP = 16, POINTER_SLOP = 3, WHEEL_PX = 16, PAIR_GRACE_US = 140000 };

typedef struct { const char *glyph, *roma; } kana_form_t;
typedef struct { kana_form_t forms[3]; bool has_small; } kana_t;
#define K(g,r) {{{g,r}},false}
#define V(g,r,g2,r2) {{{g,r},{g2,r2}},false}
#define W(g,r,g2,r2,g3,r3) {{{g,r},{g2,r2},{g3,r3}},false}
#define S(g,r,g2,r2) {{{g,r},{g2,r2}},true}
#define SV(g,r,g2,r2,g3,r3) {{{g,r},{g2,r2},{g3,r3}},true}
// Columns are tap, left, up, right, down. Romaji goes through the host IME.
static const kana_t kana[20][5] = {
    [1] = {S("あ","a","ぁ","xa"), S("い","i","ぃ","xi"), SV("う","u","ぅ","xu","ゔ","vu"), S("え","e","ぇ","xe"), S("お","o","ぉ","xo")},
    [2] = {V("か","ka","が","ga"), V("き","ki","ぎ","gi"), V("く","ku","ぐ","gu"), V("け","ke","げ","ge"), V("こ","ko","ご","go")},
    [3] = {V("さ","sa","ざ","za"), V("し","shi","じ","ji"), V("す","su","ず","zu"), V("せ","se","ぜ","ze"), V("そ","so","ぞ","zo")},
    [6] = {V("た","ta","だ","da"), V("ち","chi","ぢ","di"), SV("つ","tsu","っ","xtu","づ","du"), V("て","te","で","de"), V("と","to","ど","do")},
    [7] = {K("な","na"), K("に","ni"), K("ぬ","nu"), K("ね","ne"), K("の","no")},
    [8] = {W("は","ha","ば","ba","ぱ","pa"), W("ひ","hi","び","bi","ぴ","pi"), W("ふ","fu","ぶ","bu","ぷ","pu"), W("へ","he","べ","be","ぺ","pe"), W("ほ","ho","ぼ","bo","ぽ","po")},
    [11] = {K("ま","ma"), K("み","mi"), K("む","mu"), K("め","me"), K("も","mo")},
    [12] = {[TAP]=S("や","ya","ゃ","xya"), [UP]=S("ゆ","yu","ゅ","xyu"), [DOWN]=S("よ","yo","ょ","xyo")},
    [13] = {K("ら","ra"), K("り","ri"), K("る","ru"), K("れ","re"), K("ろ","ro")},
    [17] = {S("わ","wa","ゎ","xwa"), K("を","wo"), K("ん","nn"), K("ー","-")},
    [18] = {K("、",","), K("。","."), K("？","?"), K("！","!"), K("・","/")}
};
#undef K
#undef V
#undef W
#undef S
#undef SV

static const char *const letters[20] = {
    [1]="@#/&_", [2]="abc", [3]="def", [6]="ghi", [7]="jkl", [8]="mno",
    [11]="pqrs", [12]="tuv", [13]="wxyz", [17]="'\"()", [18]=".,?!"
};
static const char digits[20][2] = {
    [1]={'1','!'}, [2]={'2','@'}, [3]={'3','#'},
    [6]={'4','$'}, [7]={'5','%'}, [8]={'6','&'},
    [11]={'7','+'}, [12]={'8','*'}, [13]={'9','('},
    [16]={'-','_'}, [17]={'0',')'}, [18]={'.',':'}, [19]={'/','?'}
};
static flick_keys_fn send_keys;
static flick_mouse_fn send_mouse;
static flick_candidate_fn send_candidate;
static flick_reading_fn publish_reading;
enum { READING_LIMIT = 45 };
// Kana from the layout are one BMP code point, three UTF-8 bytes each.
static char typed_reading[READING_LIMIT*3+1];
static size_t reading_length;
static void reset_reading(void)
{
    reading_length=0;
    typed_reading[0]=0;
}
static void note_kana(const char *glyph,bool replace)
{
    if (replace && reading_length) --reading_length;
    if (reading_length==READING_LIMIT) {
        memmove(typed_reading,typed_reading+3,(READING_LIMIT-1)*3);
        --reading_length;
    }
    memcpy(typed_reading+3*reading_length,glyph,3);
    typed_reading[3*++reading_length]=0;
    if (publish_reading) publish_reading(flick_reading_hash(typed_reading),(unsigned)reading_length);
}
void flick_set_reading_handler(flick_reading_fn handler) { publish_reading=handler; }
static bool candidate_visible;
static uint32_t displayed_version;
enum { CANDIDATE_ROW = 30, CANDIDATE_TAP_PX = 20, CANDIDATE_SWIPE_PX = 36, CANDIDATE_SWIPE_Y = 30 };
static flick_mode_t mode, last_text;
static bool shift, drag, release_due, language_due, us_layout, layout_menu;
static const kana_t *recent;
static unsigned variant;
static int64_t deadline;
enum { MULTITAP_US = 650000 };
static int tap_cell = NO_ZONE;
// A zero-contact report has no lift coordinate. Briefly wait for the same
// contact to resume before treating such a report as a completed kana key.
enum { KANA_GAP_US=22000, KANA_RESUME_PX=72, KANA_FLICK_PX=18, KANA_RETURN_PX=8,
       KANA_SHORT_FLICK_PX=14, KANA_LIFT_ONLY_PX=27 };
static struct { int64_t due; uint16_t x,y; uint8_t id; } kana_lift;
static unsigned tap_direction;
static bool tap_upper;
static int64_t tap_until;

static unsigned next_tap_direction(int cell)
{
    unsigned dir = tap_direction;
    do { dir = (dir + 1) % 5; } while (!kana[cell][dir].forms[0].glyph);
    return dir;
}
static struct {
    int zone, x, y, last_x, last_y;
    int64_t start, last_motion_us;
    unsigned direction;
    bool moved;
    uint32_t candidate_version;
    bool left_candidate_row;
} finger = {.zone = NO_ZONE};

enum { MOTION_UNIT = 256, POINTER_REPORT_US = 4000, POINTER_SPAN_US = 12000,
       SPEED_RISE_US = 16000, MOTION_RETRY_US = 32000 };
static struct {
    int x, y;               // Pending relative motion in 1/256 HID counts.
    int speed;              // Filter only the speed used for acceleration.
    int64_t last_report, due, expires;
} pointer;

static struct {
    int x, y, x2, y2, remainder;
    int64_t resume_before;
} scroll;
static flick_pad_stats_t pad_stats;
flick_pad_stats_t flick_pad_stats(void) { return pad_stats; }

static flick_key_t ascii_key(char c)
{
    if (c >= 'a' && c <= 'z') return (flick_key_t){0, 4 + c - 'a'};
    if (c >= 'A' && c <= 'Z') return (flick_key_t){2, 4 + c - 'A'};
    if (c >= '1' && c <= '9') return (flick_key_t){0, 0x1e + c - '1'};
    switch (c) {
        case '0': return (flick_key_t){0, 0x27};
        case '-': return (flick_key_t){0, 0x2d};
        case ',': return (flick_key_t){0, 0x36};
        case '.': return (flick_key_t){0, 0x37};
        case '/': return (flick_key_t){0, 0x38};
        case '?': return (flick_key_t){2, 0x38};
        case '!': return (flick_key_t){2, 0x1e};
        case 0x27: return us_layout ? (flick_key_t){0, 0x34} : (flick_key_t){2, 0x24};
        case '"': return (flick_key_t){2, us_layout ? 0x34 : 0x1f};
        case '#': return (flick_key_t){2, 0x20};
        case '$': return (flick_key_t){2, 0x21};
        case '%': return (flick_key_t){2, 0x22};
        case '@': return us_layout ? (flick_key_t){2, 0x1f} : (flick_key_t){0, 0x2f};
        case ':': return us_layout ? (flick_key_t){2, 0x33} : (flick_key_t){0, 0x34};
        case '&': return (flick_key_t){2, us_layout ? 0x24 : 0x23};
        case '+': return (flick_key_t){2, us_layout ? 0x2e : 0x33};
        case '*': return (flick_key_t){2, us_layout ? 0x25 : 0x34};
        case '(': return (flick_key_t){2, us_layout ? 0x26 : 0x25};
        case ')': return (flick_key_t){2, us_layout ? 0x27 : 0x26};
        case '_': return (flick_key_t){2, us_layout ? 0x2d : 0x87};
        default: return (flick_key_t){0};
    }
}

// A replacement is one FIFO operation: one IME kana deletion, then its new romaji.
static bool submit(uint8_t prefix, const char *text, flick_key_t suffix)
{
    flick_key_t keys[8];
    size_t n = 0;
    if (language_due && mode != FLICK_PAD)
        keys[n++] = (flick_key_t){0, mode == FLICK_KANA ? HID_KANA : HID_EISU};
    if (prefix) keys[n++] = (flick_key_t){0,prefix};
    while (text && *text) keys[n++] = ascii_key(*text++);
    if (suffix.usage) keys[n++] = suffix;
    if (n && (!send_keys || !send_keys(keys,n))) return false;
    language_due = false;
    return true;
}
static unsigned next_variant(void)
{
    unsigned next = (variant + 1) % 3;
    return recent->forms[next].glyph ? next : 0;
}

static bool can_voice(void)
{
    return recent && recent->forms[recent->has_small ? 2 : 1].glyph;
}

static void release_mouse(void)
{
    scroll.resume_before = 0;
    pointer.x = pointer.y = 0;
    if (drag || release_due)
        release_due = !send_mouse || !send_mouse(0,0,0,0);
    drag = false;
}
void flick_cancel(void)
{
    layout_menu=false;
    kana_lift.due=0;
    reset_reading();
    tap_cell = NO_ZONE;
    candidate_visible = false;
    finger.zone = NO_ZONE;
    recent = NULL;
    shift = false;
    language_due = true;
    release_mouse();
}
static bool local_input;
void flick_enable_local(void)
{
    local_input=true;
    device_link_enable(local_input);
}
bool flick_local(void) {return local_input;}
static bool input_glyph(const char *glyph,const char *roma,bool replace)
{
    if (local_input) return compose_insert(glyph,replace);
    return submit(replace?HID_BACKSPACE:0,roma,(flick_key_t){0});
}
void flick_init(flick_keys_fn keys, flick_mouse_fn mouse)
{
    local_input=false;
    pad_stats = (flick_pad_stats_t){0};
    publish_reading = NULL;
    send_candidate = NULL;
    send_keys = keys;
    send_mouse = mouse;
    mode = last_text = FLICK_KANA;
    drag = release_due = us_layout = false;
    flick_cancel();
}

void flick_set_candidate_handler(flick_candidate_fn handler)
{
    send_candidate = handler;
}

void flick_set_candidate_frame(uint32_t version, bool visible)
{
    displayed_version = version;
    candidate_visible = visible;
}

static void change_mode(flick_mode_t target)
{
    layout_menu=false;
    kana_lift.due=0;
    reset_reading();
    tap_cell = NO_ZONE;
    candidate_visible = false;
    recent = NULL;
    release_mouse();
    finger.zone = NO_ZONE;
    mode = target;
    shift = false;
    if (target != FLICK_PAD) {
        last_text = target;
        language_due = true;
        if (!local_input) submit(0,NULL,(flick_key_t){0});
    }
}
void flick_set_us_layout(bool us)
{
    us_layout = us;
}
void flick_toggle_pad(void)
{
    change_mode(mode == FLICK_PAD ? last_text : FLICK_PAD);
}

static int zone_at(int x, int y)
{
    if (x < 0 || y < 0 || x >= 720 || y >= 720) return NO_ZONE;
    if (y < UI_STATUS_H) {
        if (layout_menu && mode==FLICK_NUMBERS && y>=UI_MARGIN && x>=UI_MARGIN && x<UI_LAYOUT_RIGHT) {
            if (x<UI_MARGIN+UI_LAYOUT_OPTION_W) return LAYOUT_JIS;
            if (x>=UI_LAYOUT_RIGHT-UI_LAYOUT_OPTION_W) return LAYOUT_US;
        }
        return NO_ZONE;
    }
    if (mode == FLICK_PAD)
        return y < UI_PAD_BUTTON_TOP ? POINTER : 15 + ui_pad_button(x);
    if (x>=UI_SEND_LEFT && x<UI_SEND_RIGHT && y>=UI_CANDIDATE_Y && y<UI_CANDIDATE_Y+UI_CONTEXT_H) return SEND_ZONE;
    if (local_input && y<UI_CHOICES_Y) return CONTEXT_ROW;
    if (y < UI_CANDIDATE_HIT_BOTTOM)
        return y >= UI_CHOICES_Y && candidate_visible && (mode == FLICK_KANA || (local_input && mode == FLICK_ENGLISH)) ? CANDIDATE_ROW : local_input ? CONTEXT_ROW : NO_ZONE;
    int cell = ui_key_cell(x,y);
    return (mode==FLICK_KANA || mode==FLICK_ENGLISH) && cell==19 ? 14 : cell;
}
static int candidate_slot_at(int x)
{
    return local_input ? compose_choice_slot(x-UI_CANDIDATE_X) : ui_candidate_slot(x,3);
}

// Once acquired, a key tracks the stroke across cell boundaries.
static int down_zone(int x,int y,int guard)
{
    int zone=zone_at(x,y);
    if (mode==FLICK_PAD || (unsigned)zone>=20) return zone;
    int col=zone%5, row=(y-UI_KEY_TOP)/UI_ROW_H;
    if ((col>0 && x<ui_col_edge(col)+guard) ||
        (col<4 && x>=ui_col_edge(col+1)-guard)) return KEY_GUTTER;
    bool merged=(mode==FLICK_KANA || mode==FLICK_ENGLISH) && zone==14;
    int within=(y-UI_KEY_TOP)%UI_ROW_H;
    if ((row>0 && within<guard && !(merged && row==3)) ||
        (row<3 && within>=UI_ROW_H-guard && !(merged && row==2))) return KEY_GUTTER;
    return zone;
}

static char english_letter(int cell, unsigned dir, bool upper)
{
    const char *group = letters[cell];
    if (!group || dir >= strlen(group)) return 0;
    char c = group[dir];
    return upper && c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c;
}
static char text_key(int cell, unsigned dir)
{
    if (mode == FLICK_NUMBERS) {
        if (dir == TAP) return digits[cell][0];
        if (dir == UP) return digits[cell][1];
        return 0;
    }
    return english_letter(cell,dir,shift);
}
static uint8_t control_key(int cell)
{
    if (cell == 0) return mode == FLICK_NUMBERS ? HID_LEFT : HID_RIGHT;
    if (cell == 5) return HID_RIGHT;
    if (cell == 9) return HID_SPACE;
    if (cell == 14 && mode != FLICK_KANA) return HID_ENTER;


    return 0;
}
static void send_action(void)
{
    tap_cell=NO_ZONE;
    recent=NULL;
    if (local_input && composer.text[0]) {
        compose_commit(true);
    } else if (local_input && device_link_queued()) {
        char recovered[DEVICE_TEXT_MAX+1];
        if (device_link_recover(recovered) && compose_insert(recovered,false)) composer.owner=0;
    } else {
        const flick_key_t enter={0,HID_ENTER};
        if (send_keys && send_keys(&enter,1)) reset_reading();
    }
}

static bool return_confirms_reading(void)
{
    return mode==FLICK_KANA && local_input && compose_has_reading();
}
static void handle_return(void)
{
    recent=NULL;
    if (return_confirms_reading()) {
        compose_confirm_reading();
        return;
    }
    if (local_input && (composer.text[0] || device_link_pending())) {
        compose_insert("\n",false);
        return;
    }
    if (!local_input && send_candidate && send_candidate(finger.candidate_version,CANDIDATE_NEWLINE)) {
        reset_reading();
        return;
    }
    const flick_key_t newline={2,HID_ENTER};
    if (send_keys && send_keys(&newline,1)) reset_reading();
}

static void key_release(int cell, unsigned dir, int64_t now)
{
    if ((unsigned)cell >= 20) return;
    int previous = finger.start < tap_until ? tap_cell : NO_ZONE;
    bool repeat = dir == TAP && cell == previous;
    tap_cell = NO_ZONE;
    if (dir == TAP) {
        if (cell==14) { handle_return(); return; }
        if (cell==9 && mode==FLICK_KANA) {
            recent=NULL;
            if (local_input && composer.text[0]) compose_insert(" ",false);
            else if (!local_input || !device_link_pending()) {
                const flick_key_t space={0,HID_SPACE};
                if (send_keys && send_keys(&space,1)) reset_reading();
            }
            return;
        }
        if (cell == 10 && mode == FLICK_KANA) { change_mode(FLICK_ENGLISH); return; }
        if (cell == 15) {
            change_mode(mode == FLICK_KANA ? FLICK_NUMBERS : FLICK_KANA);
            return;
        }
        if (cell == 10 && mode == FLICK_ENGLISH) { change_mode(FLICK_NUMBERS); return; }
    }
    if (mode == FLICK_KANA) {
        if (cell==0 && dir==TAP && previous!=NO_ZONE) { recent=NULL; return; }
        bool reverse=cell==5 && dir==TAP;
        if (reverse) {
            if ((unsigned)previous>=20 || !kana[previous][TAP].forms[0].glyph) return;
            cell=previous;
            repeat=true;
        }
        unsigned column=dir;
        if (reverse) {
            column=tap_direction;
            do {column=(column+4)%5;} while(!kana[cell][column].forms[0].glyph);
        } else if (repeat) column=next_tap_direction(cell);
        const kana_t *k = &kana[cell][column];
        if (k->forms[0].glyph) {
            recent = NULL;
            if (!input_glyph(k->forms[0].glyph,k->forms[0].roma,repeat)) return;
            if (cell==18) reset_reading();
            else if (!local_input) note_kana(k->forms[0].glyph,repeat);
            if (dir == TAP) {
                tap_cell = cell;
                tap_direction = column;
                tap_until = now + MULTITAP_US;
            }
            if (k->forms[1].glyph) {
                recent = k;
                variant = 0;
                deadline = now + EDIT_US;
            }
            return;
        }
        if (cell == MODIFY_CELL && dir == TAP) {
            if (!recent || (!local_input && now >= deadline)) { recent = NULL; return; }
            unsigned next = next_variant();
            if (input_glyph(recent->forms[next].glyph,recent->forms[next].roma,true)) {
                if (!local_input) note_kana(recent->forms[next].glyph,true);
                variant = next;
                deadline = now + EDIT_US;
            } else recent = NULL;
            return;
        }
    } else {
        if (mode == FLICK_NUMBERS && cell == 10) {
            if (dir == TAP) change_mode(FLICK_ENGLISH);
            if (dir == UP) layout_menu=true;
            return;
        }
        if (mode == FLICK_ENGLISH) {
            bool reverse = cell == 5 && dir == TAP;
            if (cell == 0 && dir == TAP && previous != NO_ZONE) return;
            if (reverse) {
                if ((unsigned)previous >= 20) return;
                cell = previous;
            }
            const char *group = letters[cell];
            if (group) {
                unsigned count = strlen(group);
                unsigned column = reverse ? (tap_direction+count-1)%count :
                                  repeat ? (tap_direction+1)%count : dir;
                bool replace = reverse || repeat;
                bool upper = replace ? tap_upper : shift;
                char c = english_letter(cell,column,upper);
                bool letter = group[0] >= 'a' && group[0] <= 'z';
                bool draft = local_input && (letter || composer.text[0] || device_link_pending() || !device_link_field());
                if (c && (draft ? compose_insert((char[]){c,0},replace) : submit(replace ? HID_BACKSPACE : 0,NULL,ascii_key(c)))) {
                    if (c >= 'A' && c <= 'Z') shift = false;
                    if (dir == TAP) {
                        tap_cell = cell;
                        tap_direction = column;
                        tap_upper = upper;
                        tap_until = now + MULTITAP_US;
                    }
                }
                return;
            }
        }
        char c = text_key(cell,dir);
        if (c) {
            if ((local_input && (composer.text[0] || device_link_pending() || !device_link_field()) ? compose_insert((char[]){c,0},false) : submit(0,NULL,ascii_key(c))) && c >= 'A' && c <= 'Z') shift = false;
            return;
        }
        if (mode == FLICK_ENGLISH && cell == 16 && dir == TAP) {
            shift = !shift;
            return;
        }
    }
    uint8_t usage = control_key(cell);
    if ((cell==0 || cell==5) && dir!=TAP) {
        static const uint8_t arrows[]={0,HID_LEFT,HID_UP,HID_RIGHT,HID_DOWN};
        usage=arrows[dir];
    }
    else if (dir != TAP || !usage) return;
    recent = NULL;
    if (local_input && composer.text[0]) {
        if (usage==HID_LEFT || usage==HID_RIGHT) compose_move(usage==HID_LEFT?-1:1);
        else if (usage==HID_SPACE) compose_insert(" ",false);
        else if (usage==HID_ENTER) compose_commit(true);
        return;
    }
    if (local_input && device_link_pending()) return;
    if (submit(0,NULL,(flick_key_t){0,usage})) reset_reading();
}

static void delete_once(void)
{
    const flick_key_t key = {0,HID_BACKSPACE};
    recent = NULL;
    if (local_input && composer.text[0]) {compose_erase();return;}
    if (local_input && device_link_pending()) return;
    if (send_keys && send_keys(&key,1) && reading_length) {
        typed_reading[3*--reading_length]=0;
        if (publish_reading) publish_reading(flick_reading_hash(typed_reading),(unsigned)reading_length);
    }
}

static int clamp_delta(int v) { return v < -127 ? -127 : v > 127 ? 127 : v; }
static void click(uint8_t button)
{
    bool held = drag;
    release_mouse();
    if (release_due || !send_mouse || (held && button == 1)) return;
    if (send_mouse(0,0,0,button))
        release_due = !send_mouse(0,0,0,0);
}
// A one-pixel hysteresis on the absolute coordinate prevents a finger resting
// between sensor pixels from alternating the amplified cursor position.
static int pointer_step(int position, int *anchor)
{
    int delta = position - *anchor;
    if (abs(delta) <= 1) return 0;
    int step = delta - (delta > 0 ? 1 : -1);
    *anchor += step;
    return step;
}

static int pointer_gain(int dx, int dy, int64_t elapsed, bool first)
{
    int ax = abs(dx), ay = abs(dy);
    int major = ax > ay ? ax : ay;
    int minor = ax > ay ? ay : ax;
    if (elapsed < 2000) elapsed = 2000;
    int speed = (int)((major + 3 * minor / 8) * 1000000LL / elapsed);
    if (speed > 1600) speed = 1600;
    // Ease into acceleration. When the finger brakes to line up a target,
    // immediately use that slower speed for the newly measured movement.
    if (first || speed < pointer.speed || elapsed >= 80000) pointer.speed = speed;
    else pointer.speed += (int)((speed - pointer.speed) * elapsed / (elapsed + SPEED_RISE_US));
    // This panel measures about 10 touch pixels per mm. Up to 16 mm/s,
    // each touch pixel earns exactly one HID count. Long sweeps still reach 9.75.
    if (pointer.speed <= 160) return MOTION_UNIT;
    if (pointer.speed >= 1100) return 2496;
    return MOTION_UNIT + (pointer.speed - 160) * (2496 - MOTION_UNIT) / (1100 - 160);
}

// Each tick sends at most one report and only distance already measured. Share
// a coarse sensor step across the next few real ticks without predicting motion.
static void send_pointer_motion(int64_t now, bool finish)
{
    if (now >= pointer.expires) {
        pointer.x %= MOTION_UNIT;
        pointer.y %= MOTION_UNIT;
        return;
    }
    int64_t elapsed = now - pointer.last_report;
    if (!finish && elapsed < POINTER_REPORT_US) return;
    if (elapsed > POINTER_REPORT_US) elapsed = POINTER_REPORT_US;
    int x = pointer.x, y = pointer.y;
    if (!finish && now < pointer.due) {
        int64_t window = elapsed + pointer.due - now;
        x = (int)(x * elapsed / window);
        y = (int)(y * elapsed / window);
    }
    x /= MOTION_UNIT;
    y /= MOTION_UNIT;
    int major = abs(x) > abs(y) ? abs(x) : abs(y);
    if (!major) return;
    if (major > 127) { // Keep a diagonal's heading within the signed HID range.
        x = x * 127 / major;
        y = y * 127 / major;
    }
    if (send_mouse(x,y,0,drag)) {
        pointer.x -= x * MOTION_UNIT;
        pointer.y -= y * MOTION_UNIT;
        pointer.last_report = now;
    }
}

static void pad_motion(int x, int y, int64_t now, bool first)
{
    if (!finger.moved || finger.zone != POINTER || !send_mouse || release_due) return;
    int dx = pointer_step(x, &finger.last_x);
    int dy = pointer_step(y, &finger.last_y);
    if (!dx && !dy) return;
    int64_t elapsed = now - finger.last_motion_us;
    int gain = pointer_gain(dx, dy, elapsed, first);
    if (first) {
        // The hysteresis already consumed one pixel. Exclude the rest of the
        // tap dead zone once instead of sending it all when the threshold trips.
        int major = abs(dx) > abs(dy) ? abs(dx) : abs(dy);
        dx -= dx * (POINTER_SLOP - 1) / major;
        dy -= dy * (POINTER_SLOP - 1) / major;
    }
    if (now >= pointer.expires) {
        // Expire stale whole counts but keep fractional precision even when
        // moving slowly enough to wait many report periods between pixels.
        pointer.x %= MOTION_UNIT;
        pointer.y %= MOTION_UNIT;
    }
    pointer.x += dx * gain;
    pointer.y += dy * gain;
    // Keep at most four HID reports worth under overload, preserving direction.
    int major = abs(pointer.x) > abs(pointer.y) ? abs(pointer.x) : abs(pointer.y);
    const int limit = 4 * 127 * MOTION_UNIT;
    if (major > limit) {
        pointer.x = (int)((int64_t)pointer.x * limit / major);
        pointer.y = (int)((int64_t)pointer.y * limit / major);
    }
    if (elapsed < POINTER_REPORT_US) elapsed = POINTER_REPORT_US;
    if (elapsed > POINTER_SPAN_US) elapsed = POINTER_SPAN_US;
    pointer.due = now + elapsed - POINTER_REPORT_US;
    pointer.expires = now + MOTION_RETRY_US;
    finger.last_motion_us = now;
}

// Sum the two Y coordinates so half-pixel centroid motion survives across
// samples. Opposing finger movements (pinch) and horizontal motion cancel out.
static void scroll_pair(void)
{
    if (finger.zone != SCROLL || !send_mouse || release_due) return;
    int wheel = clamp_delta((finger.last_y - finger.y) / (2 * WHEEL_PX));
    if (wheel && send_mouse(0,0,wheel,0))
        finger.last_y -= wheel * (2 * WHEEL_PX);
}

static void remember_pair(touch_event_t e)
{
    pad_stats.separation_x = abs(e.x - e.x2);
    pad_stats.separation_y = abs(e.y - e.y2);
    scroll.x = e.x; scroll.y = e.y;
    scroll.x2 = e.x2; scroll.y2 = e.y2;
}

static bool parallel_return(touch_event_t e)
{
    int dx = (int)e.x-scroll.x, dx2 = (int)e.x2-scroll.x2;
    int dy = (int)e.y-scroll.y, dy2 = (int)e.y2-scroll.y2;
    // Reused IDs can describe a newly placed finger. Only bridge short,
    // mutually consistent movements of the two independently tracked points.
    return abs(dx)<=72 && abs(dx2)<=72 && abs(dy)<=72 && abs(dy2)<=72 &&
           abs(dx-dx2)<=24 && abs(dy-dy2)<=24;
}
static void pad_release(int zone, bool tap)
{
    if (!tap) return;
    if (zone == POINTER) {
        if (!drag) click(1);
    } else if (zone == 15 || zone == 17) {
        click(zone == 15 ? 1 : 2);
    } else if (zone == 16) {
        if (drag || release_due) release_mouse();
        else drag = send_mouse && send_mouse(0,0,0,1);
    }
}

static void finish_kana_lift(void)
{
    int cell=finger.zone;
    int64_t released=kana_lift.due-KANA_GAP_US;
    kana_lift.due=0;
    finger.zone=NO_ZONE;
    key_release(cell,finger.direction,released);
}

void flick_tick(int64_t now)
{
    if (kana_lift.due && now>=kana_lift.due) finish_kana_lift();
    if (release_due) release_mouse();
    scroll_pair();
    if (finger.zone == POINTER && (abs(pointer.x) >= MOTION_UNIT || abs(pointer.y) >= MOTION_UNIT))
        send_pointer_motion(now, false);
    if (!local_input && recent && now >= deadline) recent = NULL;
}
static bool is_text_key(int cell)
{
    if ((unsigned)cell >= 20) return false;
    switch (mode) {
        case FLICK_KANA: return kana[cell][TAP].forms[0].glyph != NULL;
        case FLICK_ENGLISH: return letters[cell] != NULL;
        case FLICK_NUMBERS: return digits[cell][0] != 0;
        default: return false;
    }
}

static unsigned update_direction(int dx,int dy,unsigned current,bool lift)
{
    int ax = abs(dx), ay = abs(dy);
    if (is_text_key(finger.zone)) {
        int distance_squared = dx*dx + dy*dy;
        int radius = mode==FLICK_KANA ? KANA_FLICK_PX : TEXT_FLICK_RADIUS;
        if (mode==FLICK_KANA && current==TAP) {
            // Two samples advancing on the same axis support a short flick.
            // A lift with no such lead-in needs a clearer endpoint.
            bool horizontal=ax>ay;
            int travel=horizontal?dx:dy;
            int previous=horizontal?finger.last_x-finger.x:finger.last_y-finger.y;
            int across=horizontal?finger.last_y-finger.y:finger.last_x-finger.x;
            bool advancing=abs(previous)>=4 && abs(previous)>abs(across) &&
                ((previous<0)==(travel<0)) && abs(travel)>=abs(previous)+2 &&
                abs(travel)>=2*(horizontal?ay:ax);
            if (advancing) radius=KANA_SHORT_FLICK_PX;
            else if (lift) radius=KANA_LIFT_ONLY_PX;
        }
        const int return_radius = mode==FLICK_KANA ? KANA_RETURN_PX : radius-FLICK_HYSTERESIS;
        if (distance_squared < return_radius * return_radius) return TAP;
        if (distance_squared < radius * radius) return current;
    } else {
        int largest = ax > ay ? ax : ay;
        if (largest < CONTROL_FLICK_PX - FLICK_HYSTERESIS) return TAP;
        if (largest < CONTROL_FLICK_PX) return current;
    }
    bool was_horizontal = current == LEFT || current == RIGHT;
    bool horizontal = ax > ay;
    if (current != TAP && abs(ax-ay) < FLICK_HYSTERESIS) horizontal = was_horizontal;
    if (horizontal) return dx < 0 ? LEFT : RIGHT;
    return dy < 0 ? UP : DOWN;
}
void flick_input(touch_event_t e, int64_t now)
{
    if (e.kind == TOUCH_CANCEL || (e.kind != TOUCH_NONE && (e.x >= 720 || e.y >= 720))) {
        tap_cell = NO_ZONE;
        finger.zone = NO_ZONE;
        kana_lift.due=0;
        release_mouse();
        return;
    }
    if (kana_lift.due) {
        if (e.kind==TOUCH_DOWN) {
            int dx=(int)e.x-kana_lift.x, dy=(int)e.y-kana_lift.y;
            int target=down_zone(e.x,e.y,(UI_KEY_INSET+1)/2);
            bool new_key=finger.direction==TAP && target!=NO_ZONE && target!=KEY_GUTTER && target!=finger.zone;
            if (e.inferred && e.id==kana_lift.id && now<kana_lift.due &&
                dx*dx+dy*dy<=KANA_RESUME_PX*KANA_RESUME_PX && !new_key) {
                kana_lift.due=0;
                e.kind=TOUCH_MOVE;
            } else finish_kana_lift();
        } else if (e.kind!=TOUCH_NONE) kana_lift.due=0;
    }
    if (e.kind == TOUCH_PAIR_PAUSE) {
        tap_cell = NO_ZONE;
        bool was_scroll = finger.zone == SCROLL;
        int remainder = (finger.last_y - finger.y) % (2 * WHEEL_PX);
        finger.zone = NO_ZONE;
        release_mouse();
        if (was_scroll) {
            scroll.remainder = remainder;
            scroll.resume_before = now + PAIR_GRACE_US;
        }
        return;
    }
    if (e.kind == TOUCH_PAIR_BEGIN || e.kind == TOUCH_PAIR_RESUME) {
        // The pair takes over the entire first gesture, including a pending
        // key, trackpad tap, or pad button. No single-finger UP will follow.
        tap_cell = NO_ZONE;
        bool resume = e.kind == TOUCH_PAIR_RESUME && scroll.resume_before > now;
        int gap = resume && parallel_return(e) ? scroll.y + scroll.y2 - e.y - e.y2 : 0;
        bool available = finger.zone == POINTER || finger.zone == SCROLL || finger.zone == NO_ZONE;
        finger.zone = NO_ZONE;
        release_mouse();
        int mid_y = (e.y + e.y2) / 2;
        if (mode == FLICK_PAD && available && e.y >= UI_STATUS_H && e.y2 >= UI_STATUS_H &&
            zone_at((e.x+e.x2)/2,mid_y) == POINTER) {
            finger.zone = SCROLL;
            ++pad_stats.starts;
            pad_stats.resumes += resume;
            finger.y = e.y + e.y2;
            finger.last_y = finger.y + gap + (resume ? scroll.remainder : 0);
            remember_pair(e);
            scroll_pair();
        }
        return;
    }
    if (e.kind == TOUCH_PAIR_MOVE) {
        if (finger.zone == SCROLL) {
            finger.y = e.y + e.y2;
            remember_pair(e);
            scroll_pair();
        }
        return;
    }
    if (finger.zone==KEY_GUTTER && (e.kind==TOUCH_MOVE || e.kind==TOUCH_UP)) {
        // A fingertip can land on a seam and settle onto a painted key.
        // Only acquire a text key on a small, early in-contact correction.
        int dx=(int)e.x-finger.x,dy=(int)e.y-finger.y;
        if (e.kind==TOUCH_UP || now-finger.start>40000 || dx*dx+dy*dy>16*16) {
            finger.zone=NO_ZONE;
            return;
        }
        if (!is_text_key(down_zone(e.x,e.y,UI_KEY_INSET))) return;
        e.kind=TOUCH_DOWN;
    }
    if (e.kind == TOUCH_DOWN) {
        if (mode != FLICK_PAD) flick_tick(now);
        finger.zone = down_zone(e.x,e.y,(UI_KEY_INSET+1)/2);
        if (finger.zone != LAYOUT_JIS && finger.zone != LAYOUT_US) layout_menu=false;
        if (finger.zone != KEY_GUTTER && finger.zone != tap_cell &&
            !((mode==FLICK_KANA || mode==FLICK_ENGLISH) && (finger.zone==0 || finger.zone==5))) tap_cell = NO_ZONE;
        finger.candidate_version = local_input ? composer.revision : displayed_version;
        finger.left_candidate_row = false;
        if(finger.zone!=NO_ZONE && finger.zone!=KEY_GUTTER && finger.zone!=CONTEXT_ROW && finger.zone!=CANDIDATE_ROW) composer.history=0;
        finger.x = finger.last_x = e.x;
        finger.y = finger.last_y = e.y;
        finger.start = finger.last_motion_us = now;
        pointer.x = pointer.y = 0;
        pointer.last_report = now - POINTER_REPORT_US;
        finger.direction = TAP;
        finger.moved = false;
        return;
    }
    if (finger.zone == NO_ZONE || (e.kind != TOUCH_MOVE && e.kind != TOUCH_UP)) return;
    if (finger.zone==SEND_ZONE && zone_at(e.x,e.y)!=SEND_ZONE) {
        finger.zone=NO_ZONE;
        return;
    }
    if (finger.zone == DELETE_CELL || (mode == FLICK_KANA && finger.zone == MODIFY_CELL)) {
        int cell = finger.zone;
        if (zone_at(e.x,e.y) != cell) finger.zone = NO_ZONE;
        else if (e.kind == TOUCH_UP) {
            finger.zone = NO_ZONE;
            if (cell == DELETE_CELL) delete_once();
            else key_release(cell,TAP,now);
        }
        return;
    }
    int dx = (int)e.x - finger.x;
    int dy = (int)e.y - finger.y;
    if (finger.zone == POINTER && e.kind == TOUCH_UP) {
        // The FT6336U may report a shifted centroid as the finger lifts.
        // Finish measured motion; use the release coordinates only to veto
        // a click if they jump far from a stationary contact.
        if (finger.moved) send_pointer_motion(now, true);
        else if (abs(dx) <= TAP_SLOP && abs(dy) <= TAP_SLOP)
            pad_release(POINTER, now - finger.start <= TAP_LIMIT_US);
        pointer.x = pointer.y = 0;
        finger.zone = NO_ZONE;
        return;
    }
    bool vertical_read = local_input && finger.zone==CANDIDATE_ROW && abs(dy)>=20 && abs(dy)>2*abs(dx);
    if (finger.zone==CONTEXT_ROW || vertical_read) {
        int travel=abs(dx)>abs(dy) ? dx : dy;
        if(abs(travel)>=18) {
            if(travel>0 && composer.history<255) ++composer.history;
            if(travel<0 && composer.history) --composer.history;
            finger.zone=NO_ZONE;
        } else if(e.kind==TOUCH_UP) finger.zone=NO_ZONE;
        return;
    }
    if (finger.zone == CANDIDATE_ROW) {
        if (abs(dx)>=CANDIDATE_SWIPE_PX && 2*abs(dx)>3*abs(dy) &&
            finger.x>=UI_CANDIDATE_X && finger.x<UI_CANDIDATE_X+UI_CANDIDATE_W && candidate_visible) {
            if(local_input) compose_page(dx<0?1:-1);
            else if(send_candidate && displayed_version==finger.candidate_version)
                send_candidate(displayed_version,dx<0?CANDIDATE_NEXT:CANDIDATE_PREVIOUS);
            finger.zone=NO_ZONE;
            tap_cell=NO_ZONE;
            return;
        }
        if (e.y < UI_CHOICES_Y || e.y >= UI_CANDIDATE_HIT_BOTTOM || abs(dy) > CANDIDATE_SWIPE_Y)
            finger.left_candidate_row = true;
        int slot=candidate_slot_at(finger.x);
        if (abs(dx) > CANDIDATE_TAP_PX || abs(dy) > CANDIDATE_TAP_PX ||
            candidate_slot_at(e.x) != slot) finger.moved = true;
        if (e.kind == TOUCH_UP) {
            finger.zone = NO_ZONE;
            if (finger.left_candidate_row || !candidate_visible || (!local_input && !send_candidate) ||
                finger.candidate_version != (local_input?composer.revision:displayed_version)) return;
            unsigned action;
            if (!finger.moved && slot >= 0)
                action = (unsigned)slot;
            else return;
            recent = NULL;
            if (local_input) {
                compose_select(action);
                tap_cell=NO_ZONE;return;
            }
            if (send_candidate(finger.candidate_version,action) && action<CANDIDATE_PREVIOUS) {
                reset_reading();
                tap_cell=NO_ZONE;
            }
        }
        return;
    }
    int slop = finger.zone == POINTER ? POINTER_SLOP : TAP_SLOP;
    if (mode != FLICK_PAD) slop = CONTROL_TAP_SLOP;
    bool first_move = !finger.moved && (abs(dx) > slop || abs(dy) > slop);
    if (first_move) finger.moved = true;
    // Preserve the last previewed flick when the contact centroid jumps at lift.
    // A short flick with no directional MOVE can still use its UP endpoint.
    if (e.kind != TOUCH_UP || finger.direction == TAP)
        finger.direction = update_direction(dx,dy,finger.direction,e.kind==TOUCH_UP);
    if (mode==FLICK_KANA && is_text_key(finger.zone) && e.kind==TOUCH_MOVE) {
        finger.last_x=e.x;
        finger.last_y=e.y;
    }
    if (mode == FLICK_PAD) pad_motion(e.x,e.y,now,first_move);
    if (e.kind == TOUCH_UP) {
        if (e.inferred && mode==FLICK_KANA && is_text_key(finger.zone)) {
            kana_lift.due=now+KANA_GAP_US;
            kana_lift.x=e.x; kana_lift.y=e.y; kana_lift.id=e.id;
            return;
        }
        int zone = finger.zone;
        bool small_tap = !finger.moved;
        finger.zone = NO_ZONE;
        if (zone == LAYOUT_JIS || zone == LAYOUT_US) {
            if (small_tap && zone_at(e.x,e.y) == zone) {
                flick_set_us_layout(zone == LAYOUT_US);
                layout_menu=false;
            }
        } else if (zone == SEND_ZONE) {
            if (zone_at(e.x,e.y)==SEND_ZONE) send_action();
        } else if ((mode==FLICK_KANA || mode==FLICK_ENGLISH) && zone==14 &&
                   (!small_tap || zone_at(e.x,e.y) != zone)) {
            return;
        } else if (mode == FLICK_PAD) {
            pad_release(zone,small_tap && now - finger.start <= TAP_LIMIT_US);
        } else {
            key_release(zone,finger.direction,now);
        }
    }
}
flick_view_t flick_view(void)
{
    return (flick_view_t){.mode = mode, .shift = shift, .drag = drag, .us_layout = us_layout, .layout_menu = layout_menu,
        .confirm_reading = return_confirms_reading(), .send_pressed = finger.zone==SEND_ZONE,
        .selected = finger.zone >= 0 && finger.zone < 20 ? finger.zone : -1,
        .direction = finger.zone >= 0 && finger.zone < 20 ? finger.direction : TAP,
        .can_voice = can_voice(), .can_small = recent && recent->has_small,
        .pending = recent ? recent->forms[variant].glyph : ""};
}
const char *flick_choice(unsigned direction)
{
    int cell = finger.zone;
    if (cell < 0 || cell >= 20 || mode == FLICK_PAD || direction > DOWN) return "";
    if (mode == FLICK_KANA) {
        if (cell == MODIFY_CELL && recent && direction == TAP)
            return recent->forms[next_variant()].glyph;
        const char *g = kana[cell][direction].forms[0].glyph;
        return g ? g : "";
    }
    static char label[2];
    if (mode == FLICK_ENGLISH && direction == TAP && cell == tap_cell && finger.start < tap_until)
        label[0] = english_letter(cell,(tap_direction+1)%strlen(letters[cell]),tap_upper);
    else label[0] = text_key(cell,direction);
    return label;
}

const char *flick_hint(void)
{
    if (mode == FLICK_KANA && finger.zone >= 0 && finger.zone == tap_cell &&
        finger.direction == TAP && finger.start < tap_until) return flick_choice(next_tap_direction(tap_cell));
    return flick_choice(finger.direction);
}
