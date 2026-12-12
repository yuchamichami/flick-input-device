// Simulator for WebHID tests. Only the USB report transport is substituted.
#include "candidate_strip.h"
#include <stdio.h>
#include <assert.h>
static uint8_t reply[8];
int64_t esp_timer_get_time(void) { static int64_t us; return ++us; }
bool hid_candidate_publish(hid_route_t route,const uint8_t data[8]) {
    assert(route==HID_ROUTE_USB);
    memcpy(reply,data,8);
    return true;
}
int main(void) {
    device_link_enable(true);candidate_set_route(HID_ROUTE_USB);
    char s[530];
    while(fgets(s,sizeof s,stdin)) {
        uint8_t in[256]={0},out[64]={0};
        unsigned n=0,len=0;
        for(unsigned i=1;s[i] && s[i]!='\n';i+=2) {
            assert(n<sizeof in && sscanf(s+i,"%2hhx",in+n)==1);
            n++;
        }
        switch(s[0]){
          case '3': assert(n==15);candidate_receive(HID_ROUTE_USB,in,n); break;
          case '4': memcpy(out,reply,8);len=8;break;
          case '6': device_link_text_report(HID_ROUTE_USB,out);len=63;break;
          case 'P': device_link_preview(device_link_field(),(const char*)in);break;
          case 'C': assert(device_link_enqueue(device_link_field(),(const char*)in));break;
          case 'Q': out[0]=device_link_queued();len=1;break;
          default: return 2;
        }
        for(unsigned i=0;i<len;i++)printf("%02x",out[i]);
        putchar('\n');fflush(stdout);
    }
    return 0;
}
