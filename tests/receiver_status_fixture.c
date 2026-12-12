// Test-only inspection of the device's normal status reply.
#include "../host/macos/candidate_hid.c"

bool fixture_screen_matches(uint32_t token,uint16_t crc)
{
    const uint8_t check[CANDIDATE_PAYLOAD]={CANDIDATE_STATUS};
    for (unsigned i=0;i<8;++i) {
        uint8_t p[CANDIDATE_ACTION_BYTES];
        if (!write_packet(check)) return false;
        usleep(8000);
        if (read_feature(p) && p[7]==0xb2 && p[6] && candidate_u32(p)==token &&
            (uint16_t)(p[4] | p[5]<<8)==crc) return true;
    }
    return false;
}
