#include "esp_attr.h"
#include "board_io.h"
#include "board_pins.h"
#include "candidate_strip.h"
#include "composer.h"
#include "mobile_predictions.h"
#include "phrase.h"
#include <string.h>
#include "display.h"
#include "hid.h"
#include "standby.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "flick.h"
#include "power.h"
#include "touch_input.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "flick_daily";
_Static_assert(DISPLAY_CANDIDATE_W == CANDIDATE_STRIP_WIDTH && DISPLAY_CANDIDATE_BYTES == CANDIDATE_STRIP_BYTES,
               "Mac and LCD text header dimensions must match");
static EXT_RAM_BSS_ATTR uint8_t candidate_pixels[CANDIDATE_STRIP_BYTES];
static hid_route_t input_route;
static unsigned accepted_keys, accepted_mouse, accepted_wheel, rejected_reports;

static bool send_keys(const flick_key_t *keys, size_t count)
{
    hid_stroke_t strokes[12];
    if (input_route == HID_ROUTE_NONE) return false;
    if (count > sizeof(strokes) / sizeof(strokes[0])) return false;
    for (size_t i = 0; i < count; ++i)
        strokes[i] = (hid_stroke_t){.modifiers = keys[i].modifiers, .usage = keys[i].usage};
    bool accepted = hid_keys(input_route, strokes, count);
    if (accepted) accepted_keys += count;
    else ++rejected_reports;
    return accepted;
}

static bool send_mouse(int8_t dx, int8_t dy, int8_t wheel, uint8_t buttons)
{
    if (input_route == HID_ROUTE_NONE) return !buttons && !dx && !dy && !wheel;
    bool accepted = hid_mouse(input_route, buttons, dx, dy, wheel);
    if (accepted) {
        ++accepted_mouse;
        if (wheel) ++accepted_wheel;
    }
    else ++rejected_reports;
    return accepted;
}

static void send_reading(uint32_t hash,unsigned length)
{
    static uint16_t sequence;
    uint8_t p[CANDIDATE_ACTION_BYTES]={0};
    candidate_put32(p,hash);
    p[4]=length;
    ++sequence; p[5]=(uint8_t)sequence; p[6]=sequence>>8;
    p[7]=CANDIDATE_READING_MARK;
    hid_candidate_publish(input_route,p);
}

static bool send_candidate_action(uint32_t version, unsigned action)
{
    bool accepted = candidate_action(version, action);
    ESP_LOGI(TAG, "candidate gesture=%u accepted=%d route=%u", action, accepted, (unsigned)input_route);
    return accepted;
}

typedef enum { BUTTON_NONE, BUTTON_SHORT, BUTTON_LONG } button_action_t;
typedef struct {
    int raw, stable;
    bool armed, tracking;
    int64_t changed_at, pressed_at;
} button_t;

static button_t button_init(int pin, int64_t now)
{
    int level = gpio_get_level(pin);
    return (button_t){.raw=level, .stable=level, .armed=level != 0, .changed_at=now};
}

static button_action_t button_read(button_t *b, int pin, int64_t now, int64_t hold_us)
{
    int level = gpio_get_level(pin);
    if (level != b->raw) {
        b->raw = level;
        b->changed_at = now;
    }
    if (now - b->changed_at < 25000) return BUTTON_NONE;
    if (level != b->stable) {
        b->stable = level;
        if (level) {
            bool short_press = b->tracking;
            b->tracking = false;
            b->armed = true;
            return short_press ? BUTTON_SHORT : BUTTON_NONE;
        }
        b->tracking = b->armed;
        b->armed = false;
        b->pressed_at = now;
    }
    if (b->tracking && now - b->pressed_at >= hold_us) {
        b->tracking = false;
        return BUTTON_LONG;
    }
    return BUTTON_NONE;
}

static void clear_input(void)
{
    flick_cancel();
    hid_release(input_route);
}

static void diagnostic_stop(const char *stage,esp_err_t err)
{
    power_inhibit_charging();
    board_backlight_set(0);
    for(;;) {
        ESP_LOGE(TAG,"STOP stage=%s error=%s; charging=OFF backlight=OFF; reset after correction",stage,esp_err_to_name(err));
        vTaskDelay(pdMS_TO_TICKS(3000));
    }
}
#define STAGE(name, expression) do { \
    ESP_LOGI(TAG,"START %s",name); \
    esp_err_t stage_err=(expression); \
    if(stage_err!=ESP_OK) diagnostic_stop(name,stage_err); \
    ESP_LOGI(TAG,"OK %s",name); \
} while(0)

// Older personal prototypes stored their standalone network credentials together.
static esp_err_t remove_legacy_credentials(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open("flick_gpt", NVS_READONLY, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    if (err != ESP_OK) return err;
    size_t size = 0;
    err = nvs_get_blob(handle, "personal", NULL, &size);
    nvs_close(handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    if (err != ESP_OK) return err;

    err = nvs_open("flick_gpt", NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;
    err = nvs_erase_key(handle, "personal");
    if (err == ESP_OK) err = nvs_commit(handle);
    if (err == ESP_OK) {
        err = nvs_get_blob(handle, "personal", NULL, &size);
        if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
        else if (err == ESP_OK) err = ESP_FAIL;
    }
    nvs_close(handle);
    return err;
}

void app_main(void)
{
    board_safe_outputs();
    standby_prepare_boot();
    flick_init(send_keys, send_mouse);
    flick_set_candidate_handler(send_candidate_action);
    flick_set_reading_handler(send_reading);
    ESP_ERROR_CHECK(hid_usb_start());
    vTaskDelay(pdMS_TO_TICKS(3000));
    ESP_LOGI(TAG,"FLICK-DAILY device composition v1; reset=%d; keyboard + two-finger pad, USB/BLE",
        esp_reset_reason());
    ESP_LOGI(TAG,"PSRAM heap total=%u free=%u; internal free=%u",
        (unsigned)heap_caps_get_total_size(MALLOC_CAP_SPIRAM),
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    STAGE("I2C",board_bus_init());
    STAGE("backlight PWM (OFF)",board_backlight_init());
    STAGE("TCA9534 at 0x20",board_tca_init());
    STAGE("USB/Type-C source and charger",power_start());
    while(!power_get().permitted) {
        power_state_t p=power_get();
        ESP_LOGI(TAG,"WAIT power usb=%d suspended=%d vbus=%d cc=%u/%u vbat=%umV source_error=%d",
            hid_usb_configured(),hid_usb_suspended(),p.vbus,p.cc1,p.cc2,p.battery_mv,p.source_error);
        for(unsigned i=0;i<100 && !power_get().permitted;++i) { standby_poll_button(); vTaskDelay(pdMS_TO_TICKS(20)); }
    }
    esp_err_t ble_error=nvs_flash_init();
    if (ble_error == ESP_OK) {
        esp_err_t cleanup = remove_legacy_credentials();
        if (cleanup == ESP_OK) ESP_LOGI(TAG, "Legacy standalone credentials absent");
        else ESP_LOGE(TAG, "Legacy credential cleanup failed: %s", esp_err_to_name(cleanup));
    }
    nvs_handle_t preferences = 0;
    bool have_preferences = ble_error == ESP_OK &&
        nvs_open("flick_prefs", NVS_READWRITE, &preferences) == ESP_OK;
    uint8_t saved_us = 0;
    if (have_preferences && nvs_get_u8(preferences, "us_layout", &saved_us) == ESP_OK)
        flick_set_us_layout(saved_us != 0);
    if(ble_error==ESP_OK) ble_error=hid_ble_start();
    ESP_LOGI(TAG,"BLE HID start=%s",esp_err_to_name(ble_error));
    esp_err_t touch_err=board_touch_init();
    if(touch_err==ESP_OK) touch_err=touch_input_start();
    bool touch_ok=touch_err==ESP_OK;
    ESP_LOGI(TAG,"FT6336U at 0x38: %s",esp_err_to_name(touch_err));
    const gpio_config_t buttons={.pin_bit_mask=(1ULL<<PIN_BTN1_N)|(1ULL<<PIN_BTN2_N),
        .mode=GPIO_MODE_INPUT,.pull_up_en=GPIO_PULLUP_ENABLE};
    STAGE("side buttons",gpio_config(&buttons));
    static EXT_RAM_BSS_ATTR uint8_t local_pixels[CANDIDATE_STRIP_BYTES],local_low[CANDIDATE_STRIP_BYTES];
    bool dict_ok=device_dict_start();
    if (dict_ok) {
        static char fixture[DICT_CHOICES][WORD_BYTES];
        int64_t started=esp_timer_get_time();
        dict_ok=device_dict_lookup("がっこう",fixture)>0 && !strcmp(fixture[0],"学校");
        ESP_LOGI(TAG,"dictionary fixture ok=%d cold_us=%lld",dict_ok,(long long)(esp_timer_get_time()-started));
        unsigned count=device_dict_lookup("こうしょう",fixture);
        bool found=false;
        for(unsigned i=0;i<count;i++) if(!strcmp(fixture[i],"校章")) found=true;
        ESP_LOGI(TAG,"homophone fixture ok=%d choices=%u",found,count);
    }
    if (phrase_start()) {
        int64_t start=esp_timer_get_time();
        unsigned found=phrase_candidates("きょうはがっこうにいく",composer.words);
        bool ok=found && !strcmp(composer.words[0],"今日は学校に行く") && phrase_glyph(0x5b66);
        ESP_LOGI(TAG,"phrase/font fixture ok=%d cold_us=%lld",ok,(long long)(esp_timer_get_time()-start));
    } else ESP_LOGW(TAG,"Phrase lexicon and font unavailable");
    // Exercise the installed dictionary, editor and display planes before enabling input.
    // Only the checksums of this fixed fixture are logged. No text is sent to a host.
    if (dict_ok) {
        compose_insert("かわって",false);
        compose_candidates();
        unsigned n=0;
        while(n<composer.choices && strcmp(composer.words[n],"変わって")) ++n;
        if(n<composer.choices) {
            compose_select_index(n);
            compose_insert("な",false);
            compose_insert("い",false);
            compose_render(local_pixels,local_low,NULL,0);
            ESP_LOGI(TAG,"inline editor fixture local=%d row=%04x/%04x",
                     !strcmp(composer.text,"変わってない"),
                     candidate_crc16(local_pixels,INLINE_LINE_BYTES),candidate_crc16(local_low,INLINE_LINE_BYTES));
        } else ESP_LOGW(TAG,"inline editor fixture candidate missing");
        compose_clear();
    }
    bool mobile_ok=mobile_start();
    int64_t ranked_at=esp_timer_get_time();
    compose_insert("きょうは",false);
    compose_candidates();
    bool ranking_ok=composer.choices && !strcmp(composer.words[0],"今日は");
    ESP_LOGI(TAG,"mobile index=%d ranking fixture=%d search_us=%lld",mobile_ok,ranking_ok,
             (long long)(esp_timer_get_time()-ranked_at));
    compose_clear();
    compose_enable_learning();
    if (dict_ok && !compose_start_worker()) ESP_LOGW(TAG,"Dictionary search on UI task");
    flick_enable_local();
    ESP_LOGI(TAG,"device dictionary %s",dict_ok?"ready":"unavailable; using local kana");
    uint32_t rendered=UINT32_MAX, rendered_field=0;
    unsigned rendered_history=0, requested_page=0;
    uint32_t requested_field=0;
    bool last_local=false;
    bool running=false,failed=false;
    unsigned previous_frames=0;
    int64_t last_log=0;
    int64_t input_enabled_after=0;
    int64_t last_activity = esp_timer_get_time();
    button_t sw1 = button_init(PIN_BTN1_N, last_activity);
    button_t sw2 = button_init(PIN_BTN2_N, last_activity);
    bool dark = false;
    bool wake_touch = false;
    uint32_t candidate_version = 0, candidate_action_version = 0;
    bool candidates_visible = false, choices_actionable = false;
    unsigned last_backlight = 0;
    int last_mode = -1;
    for(;;) {
        TickType_t loop_start = xTaskGetTickCount();
        power_state_t p=power_get();
        if(p.permitted && !running && !failed) {
            ESP_LOGI(TAG,"START supplier LCD init + RGB 720x720 PCLK=%u",LCD_PCLK_HZ);
            esp_err_t err=display_start();
            if(ble_error==ESP_OK) hid_ble_resume();
            running=err==ESP_OK;failed=!running;
            input_enabled_after=esp_timer_get_time();
            last_activity = input_enabled_after;
            last_backlight = 0;
            dark = false;
            wake_touch = false;
            ESP_LOGI(TAG,"LCD start result=%s internal_free=%u psram_free=%u",esp_err_to_name(err),
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
            if(failed) display_stop();
        } else if(!p.permitted && running) {
            hid_ble_pause();display_stop();running=false;
            ESP_LOGW(TAG,"LCD stopped: source grant lost");
        }
        p=power_get();

        touch_input_event_t ev;
        int64_t now=esp_timer_get_time();
        hid_route_t route = HID_ROUTE_NONE;
        if (running && p.permitted) {
            if (p.vbus && hid_usb_configured() && !hid_usb_suspended()) route = HID_ROUTE_USB;
            else if ((!p.vbus || !hid_usb_configured() || !hid_usb_suspended()) && hid_ble_connected()) route = HID_ROUTE_BLE;
        }
        if (route != input_route) {
            clear_input();
            input_enabled_after = now;
            input_route = route;
            rendered=UINT32_MAX;
            hid_release(route);
            ESP_LOGI(TAG, "input route=%s", route == HID_ROUTE_BLE ? "BLE" :
                     route == HID_ROUTE_USB ? "USB" : "idle");
        }
        button_action_t power_button = button_read(&sw1, PIN_BTN1_N, now, 2000000);
        button_action_t layout_button = button_read(&sw2, PIN_BTN2_N, now, 3000000);
        if (power_button != BUTTON_NONE || layout_button != BUTTON_NONE) last_activity = now;
        if (power_button == BUTTON_LONG) standby_enter();
        if (power_button == BUTTON_SHORT && running) {
            clear_input();
            dark = !dark;
            input_enabled_after = now;
        }
        if (layout_button == BUTTON_LONG && running && ble_error == ESP_OK) {
            hid_ble_pair_window();
            dark = false;
        } else if (layout_button == BUTTON_SHORT && running) {
            if (!dark) flick_toggle_pad();
            dark = false;
            input_enabled_after = now;
        }
        // Preserve the physical gesture order while the Mac finishes the preceding candidate.
        while (!candidate_commit_pending() && touch_input_pop(&ev)) {
            if (!running || ev.read_done_us <= input_enabled_after) continue;
            last_activity = now;
            if (ev.event.kind == TOUCH_DOWN || ev.event.kind == TOUCH_PAIR_BEGIN) {
                if (dark) wake_touch = true;
                dark = false;
            }
            if (wake_touch) {
                if (ev.event.kind == TOUCH_UP || ev.event.kind == TOUCH_CANCEL) wake_touch = false;
                continue;
            }
            if (!dark) {
                // Preserve input deadlines for queued keystrokes. Pace pointer
                // reports once per loop against the real clock, even after a stall.
                if (flick_view().mode != FLICK_PAD) flick_tick(ev.read_done_us);
                flick_input(ev.event, ev.read_done_us);
            }
        }
        if (running && !dark && now - last_activity >= 120000000) {
            clear_input();
            dark = true;
        }
        if (!p.vbus && !composer.text[0] && !device_link_queued() && now - last_activity >= 600000000) standby_enter();
        unsigned backlight = running && p.permitted && !dark ? p.backlight_percent : 0;
        if (last_backlight != backlight) {
            board_backlight_set(backlight);
            last_backlight = backlight;
        }
        if (route || flick_local()) flick_tick(esp_timer_get_time());
        // Service the IN endpoint in the same pass as the touch event, before drawing.
        bool usb_pending = hid_usb_poll();
        flick_view_t view = flick_view();
        candidate_set_route(running && p.permitted && !dark && view.mode != FLICK_PAD
                            ? route : HID_ROUTE_NONE);
        if (view.us_layout != (saved_us != 0)) {
            saved_us = view.us_layout;
            esp_err_t saved = have_preferences ? nvs_set_u8(preferences, "us_layout", saved_us) : ESP_FAIL;
            if (saved == ESP_OK) saved = nvs_commit(preferences);
            if (saved != ESP_OK) ESP_LOGW(TAG, "Layout preference is temporary: %s", esp_err_to_name(saved));
        }
        if (running) {
            display_set_charging(p.charge_allowed && p.charge_status == CHARGE_ACTIVE);
            display_set_battery_percent(p.battery_percent);
            display_set_route(hid_ble_pairing() && !hid_ble_connected() ? 3u : (unsigned)route);
            display_ui(&view);
            bool visible;
            bool local=flick_local();
            bool changed_mode=last_local!=local || last_mode!=(int)view.mode;
            bool changed_host=candidate_snapshot(&candidate_version,&candidate_action_version,&visible,&choices_actionable,candidate_pixels);
            if (changed_host) candidates_visible=visible;
            static uint32_t preview_revision=UINT32_MAX;
            if (local && preview_revision!=composer.revision) {
                device_link_preview(composer.owner,composer.text);
                preview_revision=composer.revision;
            }
            compose_candidates();
            bool draft=local && composer.text[0];
            display_local_state(local,draft,composer.blocked,device_link_can_restore(),device_link_delayed(),
                                device_link_status(composer.owner,draft));
            uint32_t field=device_link_field();
            if(field!=rendered_field || changed_mode) composer.history=0;
            if(local && (draft || composer.history) && view.mode!=FLICK_PAD) {
                if (rendered!=composer.revision || rendered_history!=composer.history || changed_mode || changed_host || field!=rendered_field) {
                    compose_render(local_pixels,local_low,candidates_visible?candidate_pixels:NULL,field);
                    rendered_history=composer.history;
                    display_local_candidates(local_pixels,local_low,composer.visible_choices>0);
                    rendered=composer.revision;
                }
            } else if(changed_mode || changed_host || rendered!=UINT32_MAX) {
                if (local && candidates_visible) {
                    memcpy(local_pixels,candidate_pixels,INLINE_LINE_BYTES);
                    memset(local_pixels+INLINE_LINE_BYTES,0,sizeof(local_pixels)-INLINE_LINE_BYTES);
                }
                display_set_candidates(candidates_visible?(local?local_pixels:candidate_pixels):NULL,
                                       !local && choices_actionable);
                rendered=UINT32_MAX;
            }
            flick_set_candidate_frame(local?composer.revision:candidate_action_version,
                                     (view.mode==FLICK_KANA || (local && view.mode==FLICK_ENGLISH)) && (local?composer.choices>0:choices_actionable));
            unsigned page=local && composer.history && view.mode!=FLICK_PAD ? composer.host_page : 0;
            if(field!=requested_field || page!=requested_page) {
                device_link_view(field,page);
                requested_field=field;
                requested_page=page;
            }
            rendered_field=field;
            last_local=local;
        }
        if (last_mode != (int)view.mode) {
            ESP_LOGI(TAG, "layout=%d", (int)view.mode);
            last_mode = (int)view.mode;
        }
        if(now-last_log>=3000000) {
            touch_input_stats_t ts=touch_input_stats();
            unsigned frames=display_frames();
            unsigned fps10=last_log?(unsigned)((uint64_t)(frames-previous_frames)*10000000/(now-last_log)):0;
            ESP_LOGI(TAG,"STATUS lcd=%d failed=%d frames=%u fps=%u.%u usb=%d vbus=%d cc=%u/%u BL=%u%% charge_permit=%u chg_n=%d ic_state=%u vbat=%umV heap=%u",
                running,failed,frames,fps10/10,fps10%10,hid_usb_configured(),p.vbus,p.cc1,p.cc2,
                backlight, (unsigned)p.charge_allowed, p.charge_status_valid ? (int)!p.charge_pin_low : -1,
                (unsigned)p.charge_status, p.battery_mv,
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
            ESP_LOGI(TAG,"TOUCH ready=%d reads=%lu irq=%lu errors=%lu overflow=%lu down/up/cancel=%lu/%lu/%lu xy=%u/%u max_read=%luus gap=%luus",
                touch_ok,(unsigned long)ts.reads,(unsigned long)ts.irqs,(unsigned long)ts.errors,
                (unsigned long)ts.queue_overflows,(unsigned long)ts.downs,(unsigned long)ts.ups,
                (unsigned long)ts.cancels,ts.x,ts.y,(unsigned long)ts.max_read_us,(unsigned long)ts.max_poll_gap_us);
            flick_pad_stats_t ps = flick_pad_stats();
            ESP_LOGI(TAG, "INPUT route=%u layout=%d keys=%u pointer=%u pairs=%lu pad_start/resume=%lu/%lu wheel=%u refused=%u bat_est=%d pad_sep_px=%u/%u",
                     (unsigned)input_route, (int)view.mode, accepted_keys, accepted_mouse,
                     (unsigned long)ts.pairs, (unsigned long)ps.starts, (unsigned long)ps.resumes,
                     accepted_wheel, rejected_reports, p.battery_percent,
                     (unsigned)ps.separation_x, (unsigned)ps.separation_y);
            ESP_LOGI(TAG,"EDITOR state=%u draft=%d queued=%u visible=%d",
                     (unsigned)device_link_status(composer.owner,composer.text[0]!=0),composer.text[0]!=0,
                     device_link_queued(),candidates_visible);
            ESP_LOGI(TAG, "FT raw n0/1/2/other=%lu/%lu/%lu/%lu max=%02x p2_alone/moving=%lu/%lu bad_id/flag/xy/blocked=%lu/%lu/%lu/%lu p2id=%04x p2flag=%02x gest/count_last_mask=%lu/%02x/%02x",
                     (unsigned long)ts.raw.counts[0], (unsigned long)ts.raw.counts[1],
                     (unsigned long)ts.raw.counts[2], (unsigned long)ts.raw.counts[3], (unsigned)ts.raw.status_max,
                     (unsigned long)ts.raw.p2_active_alone, (unsigned long)ts.raw.p2_changes_alone, (unsigned long)ts.raw.pair_bad_id,
                     (unsigned long)ts.raw.pair_bad_flag, (unsigned long)ts.raw.pair_bad_xy,
                     (unsigned long)ts.raw.pair_blocked, (unsigned)ts.raw.p2_id_mask,
                     (unsigned)ts.raw.p2_flag_mask, (unsigned long)ts.raw.gesture_samples,
                     (unsigned)ts.raw.gesture_last, (unsigned)ts.raw.gesture_mask);
            previous_frames=frames;last_log=now;
        }
        if (usb_pending) {
            vTaskDelay(1);
        } else if (running && !dark && view.mode == FLICK_PAD && now - last_activity < 80000) {
            // While a finger is moving, include processing time in the service period.
            xTaskDelayUntil(&loop_start, pdMS_TO_TICKS(4));
        } else {
            vTaskDelay(pdMS_TO_TICKS(5));
        }
    }
}
