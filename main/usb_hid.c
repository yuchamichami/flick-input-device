#include "hid.h"
#include "candidate_strip.h"
#include "power.h"
#include "hid_queue.h"
#include "board_pins.h"
#include "tinyusb.h"
#include "tusb_cdc_acm.h"
#include "tusb_console.h"
#include "tusb.h"
#include "esp_check.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "esp_attr.h"
#include "esp_private/usb_phy.h"
#include "esp_timer.h"
#include <stdio.h>
#include <string.h>
#include <stdatomic.h>

enum { ITF_CDC=0,ITF_CDC_DATA,ITF_HID,ITF_EDITOR,ITF_COUNT };
enum { HID_KEYS=0,HID_EDITOR=1 };
_Static_assert(CFG_TUD_HID==2,"Separate USB keyboard and editor interfaces required");
#define USB_CONFIG_LENGTH (TUD_CONFIG_DESC_LEN+TUD_CDC_DESC_LEN+2*TUD_HID_DESC_LEN)
static uint8_t usb_map[sizeof(editor_descriptor)+sizeof(text_descriptor)];
static const uint8_t configuration[]={
    TUD_CONFIG_DESCRIPTOR(1,ITF_COUNT,0,USB_CONFIG_LENGTH,TUSB_DESC_CONFIG_ATT_SELF_POWERED,500),
    TUD_CDC_DESCRIPTOR(ITF_CDC,4,0x81,8,0x02,0x82,64),
    TUD_HID_DESCRIPTOR(ITF_HID,5,HID_ITF_PROTOCOL_KEYBOARD,sizeof(keyboard_report_descriptor),0x83,16,1),
    TUD_HID_DESCRIPTOR(ITF_EDITOR,6,HID_ITF_PROTOCOL_NONE,sizeof(usb_map),0x84,16,16),
};
static char serial[13];
static const char *strings[]={"\x09\x04","Flick prototype","Flick Kana USB",serial,
    "Diagnostics","Keyboard and trackpad","Flick editor"};
static atomic_bool configured,suspended;
static hid_queue_t outgoing;
static atomic_bool drop_pending;
static portMUX_TYPE state_lock = portMUX_INITIALIZER_UNLOCKED;
static uint8_t current_keyboard[8], current_buttons;
static uint8_t last_candidate_action[CANDIDATE_ACTION_BYTES];

const uint8_t *tud_hid_descriptor_report_cb(uint8_t instance)
{
    return instance==HID_KEYS ? keyboard_report_descriptor : instance==HID_EDITOR ? usb_map : NULL;
}
uint16_t tud_hid_get_report_cb(uint8_t instance,uint8_t report_id,hid_report_type_t type,
                               uint8_t *buffer,uint16_t reqlen)
{
    if(instance==HID_EDITOR && type==HID_REPORT_TYPE_FEATURE && report_id==DEVICE_TEXT_REPORT) {
        _Static_assert(CFG_TUD_HID_EP_BUFSIZE>=DEVICE_TEXT_BYTES+1,"control report must fit");
        if(reqlen<DEVICE_TEXT_BYTES) return 0;
        device_link_text_report(HID_ROUTE_USB,buffer);
        return DEVICE_TEXT_BYTES;
    }
    if (instance==HID_EDITOR && type == HID_REPORT_TYPE_FEATURE && report_id == CANDIDATE_ACTION_ID) {
        size_t n = reqlen < CANDIDATE_ACTION_BYTES ? reqlen : CANDIDATE_ACTION_BYTES;
        portENTER_CRITICAL(&state_lock);
        memcpy(buffer, last_candidate_action, n);
        portEXIT_CRITICAL(&state_lock);
        return n;
    }
    if (instance!=HID_KEYS || type != HID_REPORT_TYPE_INPUT || report_id > FLICK_MOUSE_ID) return 0;
    size_t n = hid_report_length(report_id);
    if (n > reqlen) n = reqlen;
    portENTER_CRITICAL(&state_lock);
    if (report_id == FLICK_MOUSE_ID) {
        memset(buffer, 0, n); // A GET_REPORT must never replay relative motion.
        if (n) buffer[0] = current_buttons;
    } else {
        memcpy(buffer, current_keyboard, n);
    }
    portEXIT_CRITICAL(&state_lock);
    return n;
}
void tud_hid_set_report_cb(uint8_t instance,uint8_t report_id,hid_report_type_t type,
                          const uint8_t *buffer,uint16_t size)
{
    if (instance==HID_EDITOR && type == HID_REPORT_TYPE_OUTPUT && report_id == CANDIDATE_REPORT_ID &&
        hid_usb_configured() && !hid_usb_suspended())
        candidate_receive(HID_ROUTE_USB, buffer, size);
}
void tud_mount_cb(void) {atomic_store(&drop_pending,true);atomic_store(&configured,true);atomic_store(&suspended,false);}
void tud_umount_cb(void)
{
    atomic_store(&drop_pending,true);atomic_store(&configured,false);atomic_store(&suspended,false);
    candidate_drop(HID_ROUTE_USB);
    power_usb_grant_lost(false);
}
void tud_suspend_cb(bool remote_wakeup_en)
{
    atomic_store(&drop_pending,true);atomic_store(&suspended,true);
    candidate_drop(HID_ROUTE_USB);
    if (atomic_load(&configured)) power_usb_grant_lost(true);
}
void tud_resume_cb(void) {atomic_store(&suspended,false);}
bool hid_usb_configured(void) {return atomic_load(&configured);}
bool hid_usb_suspended(void) {return atomic_load(&suspended);}

void hid_release(hid_route_t route)
{
    if (route == HID_ROUTE_BLE) {
        hid_ble_release();
    } else if (route == HID_ROUTE_USB) {
        outgoing.head = outgoing.count = 0;
        flick_report_t neutral[] = {{.id=FLICK_KEYBOARD_ID},{.id=FLICK_MOUSE_ID}};
        hid_queue_add(&outgoing, neutral, 2);
    }
}

static bool submit(hid_route_t route, const flick_report_t *reports, size_t count)
{
    if (route == HID_ROUTE_BLE) return hid_ble_enqueue(reports, count);
    if (route != HID_ROUTE_USB || !hid_usb_configured() || hid_usb_suspended()) return false;
    if (atomic_exchange(&drop_pending, false)) hid_release(HID_ROUTE_USB);
    return hid_queue_add(&outgoing, reports, count);
}

bool hid_candidate_publish(hid_route_t route, const uint8_t payload[CANDIDATE_ACTION_BYTES])
{
    if (route == HID_ROUTE_BLE) {
        flick_report_t r = {.id = CANDIDATE_ACTION_ID};
        memcpy(r.data, payload, CANDIDATE_ACTION_BYTES);
        return submit(route, &r, 1);
    }
    if (route != HID_ROUTE_USB || !hid_usb_configured() || hid_usb_suspended()) return false;
    portENTER_CRITICAL(&state_lock);
    memcpy(last_candidate_action, payload, CANDIDATE_ACTION_BYTES);
    portEXIT_CRITICAL(&state_lock);
    return true;
}

bool hid_keys(hid_route_t route, const hid_stroke_t *strokes, size_t count)
{
    flick_report_t reports[2 * HID_KEY_BATCH];
    size_t n = hid_key_reports(strokes,count,reports);
    return n && submit(route,reports,n);
}

bool hid_key(hid_route_t route, uint8_t modifiers, uint8_t usage)
{
    hid_stroke_t key = {.modifiers = modifiers, .usage = usage};
    return hid_keys(route, &key, 1);
}

// US host layout. The input engine can use hid_keys for OS/layout-specific strokes.
static hid_stroke_t ascii_key(char ch)
{
    const char *plain = "-=[]\\;'\x60,./";
    const char *upper = "_+{}|:\"~<>?";
    const uint8_t usages[] = {0x2d,0x2e,0x2f,0x30,0x31,0x33,0x34,0x35,0x36,0x37,0x38};
    hid_stroke_t s = {0};
    if (ch >= 'a' && ch <= 'z') s.usage = 4 + ch - 'a';
    else if (ch >= 'A' && ch <= 'Z') {s.usage = 4 + ch - 'A'; s.modifiers = 2;}
    else if (ch >= '1' && ch <= '9') s.usage = 0x1e + ch - '1';
    else if (ch == '0') s.usage = 0x27;
    else {
        const char *shift_digits = "!@#$%^&*()";
        const char *p;
        if ((p = strchr(shift_digits, ch))) {s.usage = 0x1e + (p-shift_digits); s.modifiers = 2;}
        else if ((p = strchr(plain, ch))) s.usage = usages[p-plain];
        else if ((p = strchr(upper, ch))) {s.usage = usages[p-upper]; s.modifiers = 2;}
        else if (ch == ' ') s.usage = 0x2c;
        else if (ch == '\t') s.usage = 0x2b;
        else if (ch == '\b') s.usage = 0x2a;
        else if (ch == '\n' || ch == '\r') s.usage = 0x28;
        else if (ch == 1) s.usage = 0x50;
    }
    return s;
}

bool hid_text(hid_route_t route, const char *ascii)
{
    if (!ascii) return false;
    size_t n = strlen(ascii);
    if (!n || n > HID_KEY_BATCH) return false;
    hid_stroke_t strokes[HID_KEY_BATCH];
    for (size_t i = 0; i < n; ++i) strokes[i] = ascii_key(ascii[i]);
    return hid_keys(route, strokes, n);
}

bool hid_mouse(hid_route_t route, uint8_t buttons, int8_t dx, int8_t dy, int8_t wheel)
{
    if (buttons > 7) return false;
    if (route == HID_ROUTE_USB && tud_hid_get_protocol() == HID_PROTOCOL_BOOT) return false;
    const flick_report_t r = {.id = FLICK_MOUSE_ID, .data = {buttons,
        dx == INT8_MIN ? -127 : dx, dy == INT8_MIN ? -127 : dy,
        wheel == INT8_MIN ? -127 : wheel}};
    return submit(route, &r, 1);
}

bool hid_usb_poll(void)
{
    if (atomic_exchange(&drop_pending, false)) hid_release(HID_ROUTE_USB);
    if (!outgoing.count || !hid_usb_configured() || hid_usb_suspended()) return false;
    if (!tud_hid_ready()) return true;
    flick_report_t *r = &outgoing.items[outgoing.head];
    bool boot = tud_hid_get_protocol() == HID_PROTOCOL_BOOT;
    if (boot && r->id == FLICK_MOUSE_ID) {hid_queue_take(&outgoing); return outgoing.count != 0;}
    if (!tud_hid_report(boot ? 0 : r->id, r->data, hid_report_length(r->id))) return true;
    portENTER_CRITICAL(&state_lock);
    if (r->id == FLICK_MOUSE_ID) current_buttons = r->data[0];
    else memcpy(current_keyboard, r->data, sizeof(current_keyboard));
    portEXIT_CRITICAL(&state_lock);
    hid_queue_take(&outgoing);
    return outgoing.count != 0;
}
// A 1200-baud touch followed by DTR falling requests one update window.
static RTC_NOINIT_ATTR uint32_t update_cookie;
static const uint32_t update_magic=0x464c5550;
static bool armed_1200;
static bool dtr_asserted;

static void usb_line_coding(int port, cdcacm_event_t *event)
{
    armed_1200=event->line_coding_changed_data.p_line_coding->bit_rate==1200;
}

static void usb_line_state(int port, cdcacm_event_t *event)
{
    bool next_dtr=event->line_state_changed_data.dtr;
    if (armed_1200 && dtr_asserted && !next_dtr) {
        update_cookie=update_magic;
        esp_restart();
    }
    dtr_asserted=next_dtr;
}

static void update_window(void)
{
    bool requested=esp_reset_reason()==ESP_RST_SW && update_cookie==update_magic;
    update_cookie=0;
    if (!requested) return;
    usb_phy_handle_t phy;
    const usb_phy_config_t config={.controller=USB_PHY_CTRL_SERIAL_JTAG,.target=USB_PHY_TARGET_INT};
    if (usb_new_phy(&config,&phy)!=ESP_OK) return;
    // The host uses esptool's native USB reset. With no host the keyboard resumes.
    vTaskDelay(pdMS_TO_TICKS(30000));
    usb_del_phy(phy);
}
esp_err_t hid_usb_start(void)
{
    memcpy(usb_map,editor_descriptor,sizeof(editor_descriptor));
    memcpy(usb_map+sizeof(editor_descriptor),text_descriptor,sizeof(text_descriptor));
    update_window();
    uint8_t mac[6];ESP_RETURN_ON_ERROR(esp_read_mac(mac,ESP_MAC_WIFI_STA),"usb","MAC");
    snprintf(serial,sizeof(serial),"%02X%02X%02X%02X%02X%02X",mac[0],mac[1],mac[2],mac[3],mac[4],mac[5]);
    const tinyusb_config_t cfg={.device_descriptor=NULL,.string_descriptor=strings,
        .string_descriptor_count=sizeof(strings)/sizeof(strings[0]),
        .external_phy=false,.configuration_descriptor=configuration,
        .self_powered=true,.vbus_monitor_io=PIN_VBUS_VALID};
    ESP_RETURN_ON_ERROR(tinyusb_driver_install(&cfg),"usb","TinyUSB");
    const tinyusb_config_cdcacm_t cdc={.usb_dev=TINYUSB_USBDEV_0,.cdc_port=TINYUSB_CDC_ACM_0,
        .rx_unread_buf_sz=1024,.callback_line_coding_changed=usb_line_coding,
        .callback_line_state_changed=usb_line_state};
    ESP_RETURN_ON_ERROR(tusb_cdc_acm_init(&cdc),"usb","CDC");
    return esp_tusb_init_console(TINYUSB_CDC_ACM_0);
}
