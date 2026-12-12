// Test transport between the real Mac worker and the firmware's packet handler.
// The test build substitutes the IOKit discovery and report entry points only.
#include "../main/candidate_strip.h"
#include <IOKit/hid/IOHIDLib.h>
#include <assert.h>
#include <time.h>
static hid_route_t channel;
static uint8_t response[CANDIDATE_ACTION_BYTES];
static bool lose_ack;
static unsigned packet_delay;
void test_packet_delay(unsigned us) { packet_delay=us; }
int64_t esp_timer_get_time(void) { return clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW)/1000; }
bool hid_candidate_publish(hid_route_t route,const uint8_t data[CANDIDATE_ACTION_BYTES])
{
    assert(route==channel);
    memcpy(response,data,sizeof response);
    return true;
}
static IOReturn loop_write(IOHIDDeviceRef dev,IOHIDReportType type,CFIndex report,const uint8_t *p,CFIndex size)
{
    assert(dev && type==kIOHIDReportTypeOutput && p[0]==report);
    if(packet_delay && report==CANDIDATE_REPORT_ID && p[1]<CANDIDATE_CHUNK_MOD) usleep(packet_delay);
    if (report==CANDIDATE_BATCH_ID) {
        assert(size==1+CANDIDATE_BATCH_BYTES && p[1]<=CANDIDATE_BATCH_COUNT);
        for (unsigned i=0;i<p[1];i++) candidate_receive(channel,p+2+i*CANDIDATE_PAYLOAD,CANDIDATE_PAYLOAD);
    } else {
        assert(report==CANDIDATE_REPORT_ID && size==1+CANDIDATE_PAYLOAD);
        if (p[1]==DEVICE_ACK && lose_ack) lose_ack=false;
        else candidate_receive(channel,p+1,size-1);
    }
    return kIOReturnSuccess;
}
static IOReturn loop_read(IOHIDDeviceRef dev,IOHIDReportType type,CFIndex report,uint8_t *p,CFIndex *size)
{
    assert(dev && type==kIOHIDReportTypeFeature && p[0]==report);
    if (report==CANDIDATE_ACTION_ID) {
        assert(*size==sizeof response+1);
        memcpy(p+1,response,sizeof response);
    } else {
        assert(report==DEVICE_TEXT_REPORT && *size==DEVICE_TEXT_BYTES+1);
        device_link_text_report(channel,p+1);
    }
    return kIOReturnSuccess;
}
#define IOHIDDeviceSetReport loop_write
#define IOHIDDeviceGetReport loop_read
#include "loopback_driver.inc"

void test_connect(hid_route_t route)
{
    channel=route;
    device_link_enable(true);
    candidate_set_route(route);
    current=(IOHIDDeviceRef)&channel;
    bluetooth=route==HID_ROUTE_BLE;
    text_capable=true;
    batch_supported=bluetooth;
    editor_header=supports_editor_header(bluetooth);
    assert(editor_header && local_capable && inline_capable);
    atomic_store(&connection,FLICK_WAITING);
    forget_frame();
    lose_ack=true;
}
