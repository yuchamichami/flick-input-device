#include "mobile_predictions.h"
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_partition.h"
#include "esp_rom_crc.h"
#else
#include <zlib.h>
#endif

enum { HEADER=24, OFFSET_IN_PHRASES=0x4a0000, MAX_SIZE=0x60000 };
static const uint8_t *model;
static uint32_t groups, rows, surfaces;

static uint32_t u32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1]<<8 | (uint32_t)p[2]<<16 | (uint32_t)p[3]<<24;
}

bool mobile_open(const uint8_t *p,size_t size)
{
    if (!p || size<HEADER || size>MAX_SIZE || memcmp(p,"FKM1",4) || u32(p+4)!=size) return false;
    uint32_t n=u32(p+8), r=u32(p+12), s=u32(p+16);
    if (!n || n>(size-HEADER)/4 || r!=HEADER+4*n || s<=r || s>=size) return false;
#ifdef ESP_PLATFORM
    uint32_t crc=esp_rom_crc32_le(0,p+HEADER,size-HEADER);
#else
    uint32_t crc=crc32(0,p+HEADER,size-HEADER);
#endif
    if (crc!=u32(p+20)) return false;
    // Validate row boundaries once. Lookups then only touch log2(n) rows.
    for (uint32_t i=0;i<n;++i) {
        uint32_t off=u32(p+HEADER+4*i);
        uint32_t end=i+1<n ? u32(p+HEADER+4*(i+1)) : s-r;
        if (off>=end || end>s-r) return false;
        const uint8_t *nul=memchr(p+r+off,0,end-off);
        if (!nul || nul+1>=p+r+end) return false;
        unsigned count=nul[1];
        if (!count || count>MOBILE_CHOICES || p+r+end-(nul+2)!=4*count) return false;
        for (unsigned j=0;j<count;++j) {
            const uint8_t *entry=nul+2+4*j;
            uint32_t at=entry[0] | entry[1]<<8 | (entry[2]&7)<<16;
            if (at>=size-s) return false;
            size_t room=size-s-at;
            const uint8_t *word=p+s+at;
            if (!*word || !memchr(word,0,room<65?room:65)) return false;
        }
    }
    model=p;groups=n;rows=r;surfaces=s;
    return true;
}

#ifdef ESP_PLATFORM
bool mobile_start(void)
{
    const esp_partition_t *part=esp_partition_find_first(ESP_PARTITION_TYPE_DATA,0x41,"kana_phrases");
    if (!part || part->size<OFFSET_IN_PHRASES+MAX_SIZE) return false;
    uint8_t h[HEADER];
    if (esp_partition_read(part,OFFSET_IN_PHRASES,h,sizeof h)!=ESP_OK ||
        memcmp(h,"FKM1",4) || u32(h+4)>MAX_SIZE || u32(h+4)<HEADER) return false;
    esp_partition_mmap_handle_t handle;
    const void *ptr;
    if (esp_partition_mmap(part,OFFSET_IN_PHRASES,u32(h+4),ESP_PARTITION_MMAP_DATA,&ptr,&handle)!=ESP_OK) return false;
    if (mobile_open(ptr,u32(h+4))) return true;
    esp_partition_munmap(handle);
    return false;
}
#endif

unsigned mobile_lookup(const char *reading,const char *left,mobile_choice_t entries[MOBILE_CHOICES])
{
    if (!model) return 0;
    size_t bytes=strlen(reading), left_size=strlen(left);
    if (!bytes || bytes%3 || bytes>3*MOBILE_MAX_KANA || left_size>MOBILE_CONTEXT_BYTES) return 0;
    uint8_t key[MOBILE_CONTEXT_BYTES+1+MOBILE_MAX_KANA+1];
    memcpy(key,left,left_size);
    size_t used=left_size;
    key[used++]=0xff;
    for (size_t i=0;i<bytes;i+=3) {
        const uint8_t *ch=(const uint8_t*)reading+i;
        unsigned cp=(ch[0]&15)*4096u+(ch[1]&63)*64u+(ch[2]&63);
        if (cp!=0x30fc && (cp<0x3041 || cp>0x3096)) return 0;
        key[used++]=cp==0x30fc ? 96 : cp-0x3040;
    }
    key[used]=0;
    unsigned lo=0,hi=groups;
    while (lo<hi) {
        unsigned mid=lo+(hi-lo)/2;
        const uint8_t *row=model+rows+u32(model+HEADER+4*mid);
        int cmp=strcmp((const char*)key,(const char*)row);
        if (cmp<0) hi=mid;
        else if (cmp>0) lo=mid+1;
        else {
            unsigned n=row[used+1];
            const uint8_t *item=row+used+2;
            for (unsigned i=0;i<n;++i,item+=4) {
                uint32_t off=item[0] | item[1]<<8 | (item[2]&7)<<16;
                entries[i]=(mobile_choice_t){(const char*)model+surfaces+off,item[3],item[2]>>3};
            }
            return n;
        }
    }
    return 0;
}
