#include "touch_decode.h"
#include "board_pins.h"

static touch_event_t event(touch_track_t *s,touch_kind_t kind)
{
    return (touch_event_t){.kind=kind,.x=s->x,.y=s->y,.x2=s->x2,.y2=s->y2,.id=s->id};
}
touch_event_t touch_cancel(touch_track_t *s)
{
    touch_kind_t kind=(s->down || s->pair_only)?TOUCH_CANCEL:TOUCH_NONE;
    s->down=false;s->paired=false;s->pair_only=false;s->resume_ids=false;s->blocked=true;
    return event(s,kind);
}
typedef struct {
    uint16_t x, y;
    uint8_t id, flag;
} point_t;

void touch_observe_raw(touch_raw_observer_t *o,const uint8_t raw[TOUCH_SAMPLE_BYTES],bool blocked)
{
    touch_raw_stats_t *s = &o->stats;
    unsigned count = raw[1] & 15;
    ++s->counts[count > 2 ? 3 : count];
    if (raw[1] > s->status_max) s->status_max = raw[1];
    if (!count || count > 2) { o->single_before = false; return; }

    unsigned gesture = raw[0];
    if (gesture && gesture != 0xff) {
        // 0x10/14/18/1C = directional gestures; 0x48/49 = zoom. Other
        // codes stay observable without assigning them a finger count.
        unsigned bit = 6;
        if (gesture>=0x10 && gesture<=0x1c && !(gesture & 3)) bit=(gesture-0x10)/4;
        if (gesture==0x48 || gesture==0x49) bit=4+gesture-0x48;
        ++s->gesture_samples;
        s->gesture_last=gesture; s->gesture_mask |= 1u << bit;
    }
    const uint8_t *p1 = raw+2, *p2 = raw+8;
    unsigned id1 = p1[2]>>4, id2 = p2[2]>>4;
    unsigned f1 = p1[0]>>6, f2 = p2[0]>>6;
    s->p2_id_mask |= 1u << id2;
    s->p2_flag_mask |= 1u << f2;
    bool bad_id = id1==id2 || id1==15 || id2==15;
    bool bad_flag = (f1 & 1) || (f2 & 1);
    // Test the untransformed raw panel coordinates.
    bool bad_xy = false;
    for (unsigned i=0; i<2; ++i) {
        const uint8_t *p = i ? p2 : p1;
        unsigned x = ((p[0]&15)<<8) | p[1], y = ((p[2]&15)<<8) | p[3];
        if (x >= (TOUCH_SWAP_XY ? LCD_VRES : LCD_HRES) ||
            y >= (TOUCH_SWAP_XY ? LCD_HRES : LCD_VRES)) bad_xy = true;
    }
    if (count == 1) {
        uint32_t signature = ((uint32_t)p2[0]<<24) | ((uint32_t)p2[1]<<16) |
                             ((uint32_t)p2[2]<<8) | p2[3];
        s->p2_changes_alone += o->single_before && signature != o->previous_p2;
        o->previous_p2 = signature;
        s->p2_active_alone += !bad_id && !bad_flag && !bad_xy;
    } else {
        s->pair_bad_id += bad_id;
        s->pair_bad_flag += bad_flag;
        s->pair_bad_xy += bad_xy;
        s->pair_blocked += blocked;
    }
    o->single_before = count == 1;
}

static bool read_point(const uint8_t *raw, point_t *p)
{
    p->flag = raw[0] >> 6;
    p->id = raw[2] >> 4;
    unsigned x = ((raw[0] & 15) << 8) | raw[1];
    unsigned y = ((raw[2] & 15) << 8) | raw[3];
#if TOUCH_SWAP_XY
    unsigned tmp=x;x=y;y=tmp;
#endif
    if (p->flag == 3 || p->id == 15 || x >= LCD_HRES || y >= LCD_VRES) return false;
    p->x = TOUCH_MIRROR_X ? LCD_HRES-1-x : x;
    p->y = TOUCH_MIRROR_Y ? LCD_VRES-1-y : y;
    return true;
}

static touch_event_t pause_pair(touch_track_t *s)
{
    touch_kind_t k = s->down ? TOUCH_PAIR_PAUSE : TOUCH_NONE;
    s->resume_ids = s->paired || (s->pair_only && s->resume_ids);
    s->down = s->paired = false;
    s->pair_only = true;
    return event(s,k);
}

static touch_event_t track_pair(touch_track_t *s, point_t a, point_t b)
{
    if (a.id == b.id) return touch_cancel(s);
    if (a.flag == 1 || b.flag == 1) return pause_pair(s);
    // Order by contact ID, so swapping the two register slots doesn't move the fingers.
    if (a.id > b.id) { point_t tmp=a; a=b; b=tmp; }
    bool same_ids = a.id == s->id && b.id == s->id2;
    touch_kind_t kind = s->pair_only && s->resume_ids && same_ids ? TOUCH_PAIR_RESUME : TOUCH_PAIR_BEGIN;
    if (s->paired) {
        bool changed = a.x != s->x || a.y != s->y || b.x != s->x2 || b.y != s->y2;
        if (same_ids) kind = changed ? TOUCH_PAIR_MOVE : TOUCH_NONE;
    }
    s->down = s->paired = true;
    s->pair_only = s->resume_ids = false;
    s->id = a.id;  s->x = a.x;  s->y = a.y;
    s->id2 = b.id; s->x2 = b.x; s->y2 = b.y;
    return event(s,kind);
}

touch_event_t touch_decode(touch_track_t *s,const uint8_t b[TOUCH_FRAME_BYTES])
{
    unsigned count=b[0]&15;
    if(count==0) {
        // With no contacts, point registers do not contain a valid endpoint.
        touch_kind_t kind=(s->paired || s->pair_only)?TOUCH_CANCEL:s->down?TOUCH_UP:TOUCH_NONE;
        s->down=s->paired=s->blocked=false;
        s->pair_only=s->resume_ids=false;
        touch_event_t e=event(s,kind);
        e.inferred=kind==TOUCH_UP;
        return e;
    }
    if(s->blocked) return event(s,TOUCH_NONE);
    if(count>2) return touch_cancel(s);
    if(count==1 && (s->paired || s->pair_only)) return pause_pair(s);
    point_t p;
    if (!read_point(b+1,&p)) return touch_cancel(s);
    if (count == 2) {
        point_t second;
        if (!read_point(b+7,&second)) return touch_cancel(s);
        return track_pair(s,p,second);
    }
    if(s->down && p.id!=s->id) return pause_pair(s);
    if(p.flag==1) {
        if(!s->down) return event(s,TOUCH_NONE);
        s->x=p.x;s->y=p.y;s->down=false;
        return event(s,TOUCH_UP);
    }
    touch_kind_t kind=!s->down?TOUCH_DOWN:
        (p.x!=s->x || p.y!=s->y)?TOUCH_MOVE:TOUCH_NONE;
    s->down=true;s->id=p.id;s->x=p.x;s->y=p.y;
    touch_event_t e=event(s,kind);
    e.inferred=kind==TOUCH_DOWN && p.flag==2;
    return e;
}
