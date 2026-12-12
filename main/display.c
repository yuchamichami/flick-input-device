#include "display.h"
#include <string.h>
#include "board_io.h"
#include "board_pins.h"
#include "panel_init_generated.h"
#include "driver/gpio.h"
#include "esp_lcd_panel_rgb.h"
#include "esp_lcd_panel_ops.h"
#include "esp_check.h"
#include "esp_attr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG="display";
static esp_lcd_panel_handle_t panel;
static uint16_t *fb;
static unsigned frames;
static portMUX_TYPE frames_lock=portMUX_INITIALIZER_UNLOCKED;
extern const uint8_t keyboard_rle[] asm("_binary_keyboard_rle_start");
enum { BG_GRAY=17, FIELD_GRAY=33, BOARD_GRAY=26, KEY_GRAY=62, PAD_GRAY=40, ACTION_GRAY=214, HINT_GRAY=183, TEXT_GRAY=244 };
static uint16_t shades[256], pressed_shades[256];
static uint8_t pressed_gray(unsigned v)
{
    if (v <= BOARD_GRAY) return v;
    if(v<=KEY_GRAY) return v+35*(v-BG_GRAY)/(KEY_GRAY-BG_GRAY);
    if(v<=ACTION_GRAY)
        return KEY_GRAY+35+(v-KEY_GRAY)*(ACTION_GRAY-28-KEY_GRAY-35)/(ACTION_GRAY-KEY_GRAY);
    return ACTION_GRAY-28+(v-ACTION_GRAY)*(255-ACTION_GRAY+28)/(255-ACTION_GRAY);
}
static void init_palettes(void)
{
    for (unsigned v=0; v<256; ++v) {
        unsigned rb = (v * 31 + 127) / 255;
        // R45/R57 copy the top bit into bit 0 on the panel. Match green to that wiring.
        unsigned green = (rb << 1) | (rb >> 4);
        shades[v] = (rb << 11) | (green << 5) | rb;
    }
    for (unsigned v=0; v<256; ++v) pressed_shades[v] = shades[pressed_gray(v)];
}
static int page_on_screen = -1;
static unsigned route;
static bool charging, have_candidates, have_host_choices;
static int battery_percent = -1;
static EXT_RAM_BSS_ATTR uint8_t candidate_bits[DISPLAY_CANDIDATE_BYTES];
static void initial_page(void);
static bool IRAM_ATTR vsync(esp_lcd_panel_handle_t p,const esp_lcd_rgb_panel_event_data_t *e,void *ctx)
{
    portENTER_CRITICAL_ISR(&frames_lock);
    ++frames;
    portEXIT_CRITICAL_ISR(&frames_lock);
    return false;
}
unsigned display_frames(void)
{
    portENTER_CRITICAL(&frames_lock);
    unsigned n=frames;
    portEXIT_CRITICAL(&frames_lock);
    return n;
}
esp_err_t display_start(void)
{
    if(panel) return ESP_OK;
    board_backlight_set(0);
    // Case1: both rails are already on; take a deliberate HW reset after settling.
    vTaskDelay(pdMS_TO_TICKS(20));
    ESP_RETURN_ON_ERROR(board_tca_update(TCA_LCD_RESET_N,0),TAG,"reset low");
    vTaskDelay(pdMS_TO_TICKS(10));
    ESP_RETURN_ON_ERROR(board_tca_update(TCA_LCD_RESET_N,TCA_LCD_RESET_N),TAG,"reset release");
    vTaskDelay(pdMS_TO_TICKS(120));
    for(unsigned i=0;i<PANEL_INIT_EVENT_COUNT;++i) {
        const panel_init_event_t *e=&panel_init[i];
        if(e->delay_ms) vTaskDelay(pdMS_TO_TICKS(e->delay_ms));
        else ESP_RETURN_ON_ERROR(board_lcd_command(e->command,e->data),TAG,"manufacturer init #%u",i);
    }
    const esp_lcd_rgb_panel_config_t cfg={
        .clk_src=LCD_CLK_SRC_DEFAULT,.data_width=16,.bits_per_pixel=16,
        .num_fbs=1,.bounce_buffer_size_px=10*LCD_HRES,.dma_burst_size=64,
        .hsync_gpio_num=-1,.vsync_gpio_num=-1,.disp_gpio_num=-1,
        .de_gpio_num=PIN_LCD_DE,.pclk_gpio_num=PIN_LCD_PCLK,
        .data_gpio_nums=LCD_DATA_GPIO_LIST,.flags.fb_in_psram=true,
        .timings={.pclk_hz=LCD_PCLK_HZ,.h_res=LCD_HRES,.v_res=LCD_VRES,
            .hsync_pulse_width=PANEL_HSPW,.hsync_back_porch=PANEL_HBPD,.hsync_front_porch=PANEL_HFPD,
            .vsync_pulse_width=PANEL_VSPW,.vsync_back_porch=PANEL_VBPD,.vsync_front_porch=PANEL_VFPD,
            .flags.pclk_active_neg=true,.flags.de_idle_high=false},
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_rgb_panel(&cfg,&panel),TAG,"RGB allocation");
    void *buffer=NULL;
    esp_err_t err=esp_lcd_rgb_panel_get_frame_buffer(panel,1,&buffer);
    if(err!=ESP_OK) goto fail;
    fb=buffer;
    // Explicit pad strength also removes any drive setting left by ROM/UART use.
    const int data_pins[]=LCD_DATA_GPIO_LIST;
    for(unsigned i=0;i<sizeof(data_pins)/sizeof(data_pins[0]);++i) {
        err=gpio_set_drive_capability(data_pins[i],LCD_DATA_DRIVE_CAP);
        if(err!=ESP_OK) goto fail;
    }
    err=gpio_set_drive_capability(PIN_LCD_PCLK,LCD_TIMING_DRIVE_CAP);
    if(err!=ESP_OK) goto fail;
    err=gpio_set_drive_capability(PIN_LCD_DE,LCD_TIMING_DRIVE_CAP);
    if(err!=ESP_OK) goto fail;
    init_palettes();
    initial_page();
    const esp_lcd_rgb_panel_event_callbacks_t cb={.on_vsync=vsync};
    err=esp_lcd_rgb_panel_register_event_callbacks(panel,&cb,NULL);
    if(err==ESP_OK) err=esp_lcd_panel_reset(panel);
    if(err==ESP_OK) err=esp_lcd_panel_init(panel);
    if(err!=ESP_OK) goto fail;
    vTaskDelay(pdMS_TO_TICKS(100)); // First valid frames before any backlight.
    return ESP_OK;
fail:
    display_stop();
    return err;
}
void display_stop(void)
{
    board_backlight_set(0);
    page_on_screen = -1;
    have_candidates = false;
    if(panel) {esp_lcd_panel_del(panel);panel=NULL;fb=NULL;}
    // Avoid persistent partial image/DC drive when timing stops. Reset asserts sleep defaults.
    board_tca_update(TCA_LCD_RESET_N,0);
}

// keyboard.rle is generated and round-trip checked by tools/make_keyboard.py.
// Each scanline is independent so ordinary touches repaint at most two cells.
enum { HEADER_BYTES=8, SPRITE_ENTRY=12, ROUTE_SYMBOL=0x110000,
       BATTERY_SYMBOL=0x110010, CHOICE_SYMBOL=0x120000 };
static EXT_RAM_BSS_ATTR uint8_t candidate_low[DISPLAY_CANDIDATE_BYTES];
static bool local_mode, local_draft, local_blocked, local_restore, local_delayed, send_pressed;
static device_link_state_t local_link;
static int selected = -1;
static uint32_t choices[5];
static uint32_t editable_glyph;
static unsigned active_tab, direction_on_screen;
static bool confirm_reading;

static uint16_t get_u16(const uint8_t *p)
{
    return p[0] | (uint16_t)p[1] << 8;
}

static uint32_t get_u32(const uint8_t *p)
{
    return get_u16(p) | (uint32_t)get_u16(p+2) << 16;
}

static const uint8_t *row_stream(int page, int y)
{
    unsigned index = page * LCD_VRES + y;
    return keyboard_rle + get_u32(keyboard_rle + HEADER_BYTES + 4*index);
}

static void draw_region(int x0, int y0, int x1, int y1, const uint16_t palette[256])
{
    for (int y=y0; y<y1; ++y) {
        uint16_t *out = fb + y*LCD_HRES + x0;
        const uint8_t *src = row_stream(page_on_screen, y);
        int x = 0;
        while (x < x1) {
            uint8_t op = *src++;
            int end = x + (op & 127) + 1;
            int first = x < x0 ? x0 : x, last = end < x1 ? end : x1;
            if (op & 128) {
                uint16_t color = palette[*src++];
                for (int i=first; i<last; ++i) *out++ = color;
            } else {
                for (int i=first; i<last; ++i) *out++ = palette[src[i-x]];
                src += end-x;
            }
            x = end;
        }
    }
}

static void rectangle(int x, int y, int width, int height, uint8_t gray)
{
    for (int yy=y; yy<y+height; ++yy) {
        uint16_t *out = fb + yy*LCD_HRES + x;
        for (int i=0; i<width; ++i) out[i] = shades[gray];
    }
}

// Only the first code point of the input engine's trusted single-glyph labels is used.
static uint32_t glyph_id(const char *label)
{
    if (!label) return 0;
    const uint8_t *s = (const uint8_t *)label;
    if (s[0] < 128) return s[0];
    if ((s[0] & 0xf0) == 0xe0 && s[1] && s[2])
        return (uint32_t)(s[0]&15)<<12 | (s[1]&63)<<6 | (s[2]&63);
    return 0;
}

static void draw_symbol(uint32_t id,int cx,int cy,unsigned bg,unsigned fg)
{
    if (!id) return;
    const uint8_t *table = keyboard_rle + HEADER_BYTES + 4*get_u16(keyboard_rle+4)*LCD_VRES;
    unsigned lo=0, hi=get_u16(keyboard_rle+6);
    while (lo < hi) {
        unsigned mid = (lo+hi)/2;
        const uint8_t *record = table + mid*SPRITE_ENTRY;
        uint32_t code = get_u32(record);
        if (code < id) { lo=mid+1; continue; }
        if (code > id) { hi=mid; continue; }
        int w=get_u16(record+4), h=get_u16(record+6);
        const uint8_t *src = keyboard_rle + get_u32(record+8);
        int x0=cx-w/2, y0=cy-h/2;
        int remaining=0;
        bool repeated=false;
        uint8_t alpha=0;
        uint16_t tint[256];
        for (unsigned a=0; a<256; ++a)
            tint[a]=shades[(bg*(255-a)+fg*a+127)/255];
        for (int y=y0; y<y0+h; ++y) {
            uint16_t *out = fb+y*LCD_HRES+x0;
            for (int x=0; x<w; ++x) {
                if (!remaining) {
                    uint8_t op=*src++;
                    remaining=(op&127)+1;
                    repeated=(op&128)!=0;
                    if (repeated) alpha=*src++;
                }
                out[x]=tint[repeated ? alpha : *src++];
                --remaining;
            }
        }
        return;
    }
}

static void send_button(void)
{
    if (active_tab==FLICK_PAD) return;
    int cx=UI_SEND_CX, cy=UI_CANDIDATE_Y+UI_CONTEXT_H/2;
    if (local_mode && local_restore && !local_draft) {
        draw_symbol(0x130005,cx,cy,FIELD_GRAY,HINT_GRAY);
    } else {
        draw_symbol(0x130009,cx,cy,FIELD_GRAY,send_pressed ? HINT_GRAY : 255);
    }
}

static void route_label(void)
{
    const int x=UI_BATTERY_X, cy=UI_STATUS_CY, gap=2*UI_UNIT, bolt_width=4*UI_UNIT;
    const int right=x-gap-(charging ? bolt_width+gap : 0);
    const int left=x-2*gap-bolt_width-UI_ROUTE_W;
    rectangle(left,cy-14,x-left,28,BG_GRAY);
    draw_symbol(ROUTE_SYMBOL+route,right-UI_ROUTE_W/2,cy,BG_GRAY,HINT_GRAY);
    if (charging) draw_symbol(ROUTE_SYMBOL+5,x-gap-bolt_width/2,cy,BG_GRAY,TEXT_GRAY);
}

static void battery_label(void)
{
    const int x=UI_BATTERY_X, cy=UI_STATUS_CY;
    unsigned level = battery_percent < 0 ? 0 : 1 + (battery_percent+2)/5;
    draw_symbol(BATTERY_SYMBOL+level,x+UI_BATTERY_W/2,cy,0,255);
}

void display_set_route(unsigned new_route)
{
    if (new_route > 3 || new_route == route) return;
    route = new_route;
    display_set_candidates(NULL,false);
    if (fb && page_on_screen >= 0) route_label();
}

void display_set_charging(bool active)
{
    if (charging == active) return;
    charging = active;
    if (fb && page_on_screen >= 0) route_label();
}

void display_set_battery_percent(int percent)
{
    if (percent < 0 || percent > 100) percent = -1;
    if (percent == battery_percent) return;
    battery_percent = percent;
    if (fb && page_on_screen >= 0) battery_label();
}

static void local_label(void);
static void paint_cell(int cell, bool pressed);
static void show_header_content(void);

static void initial_page(void)
{
    page_on_screen = active_tab = 0;
    have_host_choices=false;
    selected = -1;
    editable_glyph = 0;
    have_candidates = false;
    direction_on_screen = 0;
    memset(choices,0,sizeof(choices));
    draw_region(0,0,LCD_HRES,LCD_VRES,shades);
    route_label();
    battery_label();
    local_label();
    show_header_content();
}

typedef struct { int x, y, w, h; } rect_t;

static bool cell_bounds(int cell, rect_t *r)
{
    if (cell < 0 || cell >= 20) return false;
    if (active_tab == FLICK_PAD) {
        if (cell < 15 || cell > 17) return false;
        int col=cell-15;
        *r = (rect_t){ui_pad_edge(col),UI_PAD_BUTTON_TOP,ui_pad_edge(col+1)-ui_pad_edge(col),UI_PAD_BOTTOM-UI_PAD_BUTTON_TOP};
    } else {
        bool tall_return=active_tab==FLICK_KANA || active_tab==FLICK_ENGLISH;
        if (tall_return && cell==19) cell=14;
        int x = ui_col_edge(cell%5);
        *r = (rect_t){x,UI_KEY_TOP+(cell/5)*UI_ROW_H,ui_col_edge(cell%5+1)-x,UI_ROW_H};
        if (tall_return && cell==14) r->h *= 2;
    }
    return true;
}

static void paint_cell(int cell, bool pressed)
{
    rect_t r;
    if (!cell_bounds(cell,&r)) return;
    draw_region(r.x,r.y,r.x+r.w,r.y+r.h,pressed ? pressed_shades : shades);
    if (active_tab == FLICK_KANA && cell == 14 && confirm_reading) {
        unsigned fill=pressed ? pressed_gray(KEY_GRAY) : KEY_GRAY;
        int cx=r.x+r.w/2, cy=r.y+r.h/2;
        rectangle(cx-34,cy-24,68,48,fill);
        draw_symbol(0x130004,cx,cy,fill,TEXT_GRAY); // 確定
        return;
    }
    if (active_tab == FLICK_KANA && cell == 16 && editable_glyph) {
        unsigned fill = pressed ? pressed_gray(KEY_GRAY) : KEY_GRAY;
        int cx = r.x + r.w/2, cy = r.y + r.h/2;
        rectangle(r.x+12,r.y+12,r.w-24,r.h-24,fill);
        draw_symbol(ROUTE_SYMBOL+4,cx,cy-18,fill,HINT_GRAY);
        draw_symbol(pressed && choices[0] ? choices[0] : editable_glyph,cx,cy+13,fill,TEXT_GRAY);
        return;
    }
    uint32_t hint = direction_on_screen < 5 ? choices[direction_on_screen] : 0;
    if (pressed && hint && active_tab != FLICK_PAD) {
        unsigned fill = pressed_gray(KEY_GRAY);
        // The inner rectangle fits within the rounded face, and clears the
        // secondary legend on number keys before drawing their flick result.
        rectangle(r.x+16,r.y+16,r.w-32,r.h-35,fill);
        draw_symbol(hint,r.x+r.w/2,r.y+r.h/2,fill,TEXT_GRAY);
    }
}

static void local_label(void)
{
    if (active_tab!=FLICK_KANA && active_tab!=FLICK_ENGLISH) return;
    const int cy=UI_STATUS_CY;
    rectangle(UI_MARGIN,cy-18,202,36,BG_GRAY);
    if (!local_mode) return;
    uint32_t label=0;
    if (local_restore) label=0x130002;
    else if (local_delayed) label=0x130003;
    else if (local_draft || local_blocked) {
        if (local_link==LINK_NO_RECEIVER) label=0x13000a;
        else if (local_link==LINK_NO_TARGET) label=0x13000b;
        else if (local_link==LINK_MANUAL) label=0x13000c;
        else if (local_link==LINK_CHANGED) label=0x13000d;
        else if (local_blocked) label=0x130002;
    }
    if (label) draw_symbol(label,UI_MARGIN+(label>=0x13000a ? 100 : 38),cy,BG_GRAY,HINT_GRAY);
}
void display_local_state(bool enabled,bool draft,bool blocked,bool restore,bool delayed,device_link_state_t link)
{
    if (local_mode==enabled && local_draft==draft && local_blocked==blocked && local_restore==restore && local_delayed==delayed && local_link==link) return;
    bool mode_changed=local_mode!=enabled;
    local_link=link;
    local_mode=enabled;local_draft=draft;local_blocked=blocked;local_restore=restore;local_delayed=delayed;
    if (fb && page_on_screen>=0 && active_tab!=FLICK_PAD) {
        local_label();
        send_button();
        if(mode_changed) show_header_content();
    }
}

static bool show_flick_choices(void)
{
    if (local_mode && active_tab==FLICK_KANA) return false; // Preview on the pressed key.
    return !(have_candidates && (have_host_choices || route == 2)) && selected >= 0 &&
           !(active_tab == FLICK_KANA && selected == 16) &&
           (choices[0] || choices[1] || choices[2] || choices[3] || choices[4]);
}

static bool has_candidate_tray(void)
{
    return active_tab==FLICK_KANA || (local_mode && active_tab==FLICK_ENGLISH && have_host_choices);
}

static int editor_height(void)
{
    if (!have_candidates) return 0;
    return has_candidate_tray() && !show_flick_choices() ? DISPLAY_CANDIDATE_H : CANDIDATE_CONTEXT_HEIGHT;
}

// Center the native pixels of each wire band in its touch target.
enum { CONTEXT_PAD = (UI_CONTEXT_H-CANDIDATE_CONTEXT_HEIGHT)/2,
       CHOICES_PAD = (UI_CHOICES_H-CANDIDATE_CHOICES_HEIGHT)/2 };
_Static_assert(CONTEXT_PAD >= 0 && CHOICES_PAD >= 0,"Editor bands must fit");

static int strip_screen_row(int bitmap_y)
{
    return bitmap_y<CANDIDATE_CONTEXT_HEIGHT ? CONTEXT_PAD+bitmap_y :
           UI_CHOICES_Y-UI_CANDIDATE_Y+CHOICES_PAD+bitmap_y-CANDIDATE_CONTEXT_HEIGHT;
}

static void paint_editor_row(int bitmap_y,bool visible)
{
    const int stride=DISPLAY_CANDIDATE_W/8;
    int y=UI_CANDIDATE_Y+strip_screen_row(bitmap_y);
    uint16_t *out=fb+y*LCD_HRES+UI_CANDIDATE_X;
    unsigned bg=bitmap_y<CANDIDATE_CONTEXT_HEIGHT ? FIELD_GRAY : BOARD_GRAY;
    uint16_t colors[4];
    for (unsigned i=0;i<4;++i) colors[i]=shades[(bg*(3-i)+TEXT_GRAY*i+1)/3];
    const uint8_t *high=candidate_bits+bitmap_y*stride, *low=candidate_low+bitmap_y*stride;
    for(int byte=0;byte<stride;++byte) {
        unsigned hi=visible ? high[byte] : 0, lo=visible ? low[byte] : 0;
        for(unsigned bit=0x80;bit;bit>>=1)
            *out++=colors[(hi&bit ? 2 : 0)+(lo&bit ? 1 : 0)];
    }
}

static void show_header_content(void)
{
    if (active_tab == FLICK_PAD) return;
    int height=editor_height();
    // Redraw only the two text strips. Their surrounding surfaces stay in place.
    for (int y=0;y<DISPLAY_CANDIDATE_H;++y) paint_editor_row(y,y<height);
    if (active_tab==FLICK_KANA) {
        if(local_mode && !have_candidates)
            rectangle(UI_CANDIDATE_X+5,UI_CANDIDATE_Y+(UI_CONTEXT_H-29)/2,2,29,HINT_GRAY);
    }
    send_button();
    if (!show_flick_choices()) return;
    for (unsigned i=0; i<5; ++i) {
        if (!choices[i]) continue;
        int x=UI_CANDIDATE_X+(2*(int)i+1)*UI_CANDIDATE_W/10;
        bool active = i==direction_on_screen;
        draw_symbol(CHOICE_SYMBOL+choices[i],x,(UI_CHOICES_Y+UI_CANDIDATE_HIT_BOTTOM)/2,BOARD_GRAY,active ? TEXT_GRAY : HINT_GRAY);
        if (active) rectangle(x-8,(UI_CHOICES_Y+UI_CANDIDATE_HIT_BOTTOM)/2+23,16,2,HINT_GRAY);
    }
}

void display_set_candidates(const uint8_t *bitmap, bool has_choices)
{
    display_local_candidates(bitmap,bitmap,has_choices);
}

void display_local_candidates(const uint8_t *bitmap,const uint8_t *low,bool has_choices)
{
    bool usable = bitmap && fb && page_on_screen >= 0 && active_tab != FLICK_PAD &&
                  (local_mode || route == 1 || route == 2);
    if (usable) {
        if (have_candidates && have_host_choices == has_choices) {
            int height = editor_height();
            const int stride = DISPLAY_CANDIDATE_W/8;
            for (int y=0; y<DISPLAY_CANDIDATE_H; ++y) {
                uint8_t *old = candidate_bits+y*stride;
                const uint8_t *next = bitmap+y*stride;
                uint8_t *old_low=candidate_low+y*stride;
                if (!memcmp(old,next,stride) && !memcmp(old_low,low+y*stride,stride)) continue;
                memcpy(old_low,low+y*stride,stride);
                memcpy(old,next,stride);
                if (y < height) paint_editor_row(y,true);
            }
            return;
        }
        memcpy(candidate_low,low,sizeof(candidate_low));
        memcpy(candidate_bits,bitmap,sizeof(candidate_bits));
    } else if (!have_candidates) {
        return;
    }
    have_candidates = usable;
    have_host_choices = usable && has_choices;
    if (fb && page_on_screen >= 0) show_header_content();
}

void display_ui(const flick_view_t *v)
{
    if (!fb || !v || (unsigned)v->mode > FLICK_PAD) return;
    if(send_pressed!=v->send_pressed) {
        send_pressed=v->send_pressed;
        send_button();
    }
    int page = v->mode==FLICK_KANA ? 0 : v->mode==FLICK_ENGLISH ? 1+v->shift :
               v->mode==FLICK_NUMBERS ? (v->layout_menu ? 4+v->us_layout : 3) : 6+v->drag;
    uint32_t next[5]={0};
    if (v->mode!=FLICK_PAD && v->selected>=0) {
        for (unsigned i=0;i<5;++i) next[i]=glyph_id(flick_choice(i));
    }
    uint32_t glyph = v->mode == FLICK_KANA ? glyph_id(v->pending) : 0;
    bool confirm_changed = confirm_reading != v->confirm_reading;
    confirm_reading = v->confirm_reading;
    bool edit_change = glyph != editable_glyph;
    bool hint_change = memcmp(next,choices,sizeof(next)) || v->direction!=direction_on_screen;
    bool selection_change = v->selected!=selected || hint_change;
    bool had_flick_choices = show_flick_choices();
    int old = selected;
    selected = v->selected;
    editable_glyph = glyph;
    direction_on_screen = v->direction;
    memcpy(choices,next,sizeof(choices));
    if (page != page_on_screen) {
        int previous = page_on_screen;
        if (previous >= 0 && active_tab == v->mode) {
            // Shift, drag and the layout selector change only a few rows. Restore the
            // previous touch first, even if the new page shares those rows.
            paint_cell(old,false);
            page_on_screen=page;
            if (v->mode==FLICK_NUMBERS) draw_region(0,0,UI_LAYOUT_RIGHT,UI_STATUS_H,shades);
            for (int y=UI_STATUS_H;y<LCD_VRES;++y) {
                if (row_stream(previous,y)!=row_stream(page,y)) draw_region(0,y,LCD_HRES,y+1,shades);
            }
        } else {
            if (v->mode == FLICK_PAD) have_candidates=false;
            page_on_screen=page;
            active_tab=v->mode;
            draw_region(0,0,LCD_HRES,LCD_VRES,shades);
            route_label();
            battery_label();
            local_label();
        }
        if (confirm_reading && selected!=14) paint_cell(14,false);
        if (active_tab==FLICK_KANA && editable_glyph && selected!=16) paint_cell(16,false);
        paint_cell(selected,true);
        show_header_content();
        return;
    }
    if (selection_change) {
        if (old!=selected) paint_cell(old,false);
        paint_cell(selected,true);
    }
    if (active_tab==FLICK_KANA && confirm_changed && !(selection_change && (old==14 || selected==14)))
        paint_cell(14,selected==14);
    bool show = show_flick_choices();
    if (show != had_flick_choices || (show && hint_change)) show_header_content();
    if (active_tab==FLICK_KANA && edit_change && !(selection_change && (old==16 || selected==16)))
        paint_cell(16,selected==16);
}
