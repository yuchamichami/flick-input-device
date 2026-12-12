#include "device_dict.h"
#include <stdlib.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_partition.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "miniz.h"
#else
#include <zlib.h>
#endif

enum { BLOCK_MAX=16384, GLYPH_RECORD=4+28*4 };
static const uint8_t *blob;
static uint32_t blocks, key_at, block_at, glyph_at, glyph_count;
static char *scratch;
static int cached=-1;
static uint32_t u32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1]<<8 | (uint32_t)p[2]<<16 | (uint32_t)p[3]<<24;
}
static uint8_t *extra_index;
static uint32_t extra_count;

bool device_homophones_open(const uint8_t *p,size_t size)
{
    if(!p || size<=8 || extra_index) return false;
    uint32_t bytes=u32(p), count=u32(p+4);
    if(!count || bytes>1024*1024 || count>=bytes/4) return false;
#ifdef ESP_PLATFORM
    uint8_t *raw=heap_caps_malloc(bytes,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    tinfl_decompressor *dec=heap_caps_malloc(sizeof(*dec),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    size_t input=size-8, output=bytes;
    bool ok=false;
    if(raw && dec) {
        tinfl_init(dec);
        ok=tinfl_decompress(dec,p+8,&input,raw,raw,&output,TINFL_FLAG_PARSE_ZLIB_HEADER |
            TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF)==TINFL_STATUS_DONE && output==bytes;
    }
    free(dec);
#else
    uint8_t *raw=malloc(bytes);
    unsigned long output=bytes;
    bool ok=raw && uncompress(raw,&output,p+8,size-8)==Z_OK && output==bytes;
#endif
    for(uint32_t i=0;ok && i<count;i++) {
        uint32_t start=u32(raw+4*i),end=i+1<count?u32(raw+4*i+4):bytes-4*count;
        ok=start<end && end<=bytes-4*count && raw[4*count+end-1]==0 &&
           memchr(raw+4*count+start,0,end-start-1)!=NULL;
    }
    if(!ok) {free(raw);return false;}
    extra_index=raw;extra_count=count;
    return true;
}

static const char *extra_words(const char *reading)
{
    unsigned lo=0,hi=extra_count;
    while(lo<hi) {
        unsigned mid=lo+(hi-lo)/2;
        const char *key=(const char *)extra_index+4*extra_count+u32(extra_index+4*mid);
        int cmp=strcmp(key,reading);
        if(cmp==0) return key+strlen(key)+1;
        if(cmp<0) lo=mid+1; else hi=mid;
    }
    return NULL;
}
bool device_dict_open(const uint8_t *p,size_t size)
{
    if (!p || size<32 || memcmp(p,"FKD1",4)) return false;
    uint32_t n=u32(p+4), k=u32(p+8), b=u32(p+12), g=u32(p+16), f=u32(p+20);
    if (!n || n>(size-32)/8 || k!=32+8*n || k>=b || b>=g || g>size ||
        f>(size-g)/GLYPH_RECORD || u32(p+24)!=28) return false;
    for (uint32_t i=0;i<n;i++) {
        uint32_t ko=u32(p+32+i*8), bo=u32(p+36+i*8);
        if (ko>=b-k || bo>=g-b || !memchr(p+k+ko,0,b-k-ko) ||
            (i && (ko<=u32(p+24+i*8) || bo<=u32(p+28+i*8)))) return false;
    }
#ifdef ESP_PLATFORM
    if (!scratch) scratch=heap_caps_malloc(BLOCK_MAX+1,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
#else
    if (!scratch) scratch=malloc(BLOCK_MAX+1);
#endif
    if (!scratch) return false;
    blob=p;blocks=n;key_at=k;block_at=b;glyph_at=g;glyph_count=f;cached=-1;
    return true;
}
#ifdef ESP_PLATFORM
bool device_dict_start(void)
{
    const esp_partition_t *part;
    if (esp_partition_register_external(NULL,0x200000,0x900000,"kana_data",ESP_PARTITION_TYPE_DATA,0x40,&part)!=ESP_OK) return false;
    uint8_t h[32];
    if (esp_partition_read(part,0,h,sizeof h)!=ESP_OK || memcmp(h,"FKD1",4)) return false;
    uint64_t size=u32(h+16)+(uint64_t)u32(h+20)*GLYPH_RECORD;
    if (size>part->size || size<32) return false;
    const void *ptr=NULL;
    esp_partition_mmap_handle_t handle;
    if (esp_partition_mmap(part,0,size,ESP_PARTITION_MMAP_DATA,&ptr,&handle)!=ESP_OK) return false;
    if (device_dict_open(ptr,size)) {
        extern const uint8_t extra_start[] asm("_binary_homophones_z_start"), extra_end[] asm("_binary_homophones_z_end");
        if(!device_homophones_open(extra_start,extra_end-extra_start)) ESP_LOGW("dictionary","Additional readings unavailable");
        return true;
    }
    esp_partition_munmap(handle);
    return false;
}
#endif
static bool load_block(uint32_t i)
{
    if (cached==(int)i) return true;
    cached=-1;
    const uint8_t *p=blob+block_at+u32(blob+36+8*i);
    const uint8_t *end=i+1<blocks ? blob+block_at+u32(blob+44+8*i) : blob+glyph_at;
    size_t size=BLOCK_MAX;
#ifdef ESP_PLATFORM
    static tinfl_decompressor *decoder;
    if (!decoder) decoder=heap_caps_malloc(sizeof(*decoder),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if (!decoder) return false;
    size_t input=end-p;
    tinfl_init(decoder);
    if (tinfl_decompress(decoder,p,&input,(uint8_t*)scratch,(uint8_t*)scratch,&size,
                         TINFL_FLAG_PARSE_ZLIB_HEADER|TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF)!=TINFL_STATUS_DONE) return false;
#else
    unsigned long out=size;
    if (uncompress((uint8_t*)scratch,&out,p,end-p)!=Z_OK) return false;
    size=out;
#endif
    scratch[size]=0;
    cached=(int)i;
    return true;
}
size_t device_dict_matches(const char *reading,char words[DICT_CHOICES][WORD_BYTES],size_t *exact_count)
{
    if (exact_count) *exact_count=0;
    if (!blob || !*reading) return 0;
    size_t prefix=strlen(reading),count=0;
    uint32_t low=0,high=blocks;
    while (low+1<high) {
        uint32_t mid=(low+high)/2;
        const char *key=(const char*)blob+key_at+u32(blob+32+8*mid);
        if (strcmp(key,reading)<=0) low=mid; else high=mid;
    }
    for (uint32_t i=low;i<blocks && i<=low+1;i++) {
        if (!load_block(i)) break;
        for (const char *row=scratch;*row;) {
            const char *end=strchr(row,'\n'), *tab=strchr(row,'\t');
            if (!end || !tab || tab>=end) return count;
            int cmp=strncmp(row,reading,prefix);
            if (cmp>0) return count;
            if (!cmp) {
                bool exact=(size_t)(tab-row)==prefix;
                const char *start=tab+1;
                do {
                    const char *next=memchr(start,'\t',end-start);
                    size_t n=(next?next:end)-start;
                    bool unique=n && n<WORD_BYTES;
                    for (size_t j=0;unique && j<count;j++)
                        if (strlen(words[j])==n && !memcmp(words[j],start,n)) unique=false;
                    if (unique) {
                        memcpy(words[count],start,n);words[count++][n]=0;
                        if (exact && exact_count) *exact_count=count;
                        if (count==DICT_CHOICES) return count;
                    }
                    if (!exact || !next) break;
                    start=next+1;
                } while(start<end);
                if(exact) {
                    const char *word=extra_words(reading);
                    while(word && *word && count<DICT_CHOICES) {
                        size_t n=strcspn(word,"\t");
                        if(n && n<WORD_BYTES) {
                            memcpy(words[count],word,n);
                            words[count++][n]=0;
                        }
                        word=word[n] ? word+n+1 : NULL;
                    }
                    if(exact_count) *exact_count=count;
                    if(count==DICT_CHOICES) return count;
                }
            }
            row=end+1;
        }
    }
    return count;
}
size_t device_dict_lookup(const char *reading,char words[DICT_CHOICES][WORD_BYTES])
{
    return device_dict_matches(reading,words,NULL);
}
const uint8_t *device_glyph(uint32_t cp)
{
    size_t lo=0,hi=glyph_count;
    while(lo<hi) {
        size_t m=(lo+hi)/2;
        const uint8_t *g=blob+glyph_at+m*GLYPH_RECORD;
        uint32_t code=u32(g);
        if(code==cp) return g+4;
        if(code<cp) lo=m+1; else hi=m;
    }
    return NULL;
}
