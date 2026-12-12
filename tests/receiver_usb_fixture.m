// Explicit hardware test. Run with the companion stopped or still awaiting
// permission. No access to another application's editor or the clipboard.
#import "../host/macos/editor_raster.h"
#include "../host/macos/candidate_hid.h"
#include <stdio.h>
#include <unistd.h>

extern bool fixture_screen_matches(uint32_t token,uint16_t crc);
int main(int argc, const char **argv) {
    @autoreleasepool {
        if (argc!=2 || strcmp(argv[1],"--test-display")) return 2;
        uint8_t ignored[DEVICE_TEXT_MAX+1]; bool draft; uint16_t seq;
        for (int i=0;i<12 && !candidate_hid_connection();i++) {
            device_hid_text(0,false,0,&draft,&seq,ignored);
            usleep(60000);
        }
        if (candidate_hid_connection()!=FLICK_USB || !device_hid_inline_editor()) return 3;
        uint32_t cookie=arc4random()|1u, token=arc4random()|1u;
        uint32_t generation=candidate_hid_invalidate();
        for (NSString *s in @[@"がっこう", @"学校", @"学校です", @"学校です\n", @"学校です\n今日"]) {
            NSData *bits=FlickInlineEditorPage(@{@"text":s,@"caret":@(s.length)},cookie,0);
            if (bits.length!=CANDIDATE_STRIP_BYTES || !candidate_hid_send(bits.bytes,token,false,generation) ||
                !fixture_screen_matches(token,candidate_crc16(bits.bytes,bits.length))) {
                candidate_hid_disconnect();
                return 4;
            }
            puts("PASS: device confirmed exact frame, token and CRC");
            usleep(110000);
        }
        candidate_hid_disconnect();
        return 0;
    }
}
