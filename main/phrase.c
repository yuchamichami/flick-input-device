#include "phrase.h"
#include "candidate_wire.h"
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_partition.h"
#endif

enum { HEADER=32, GLYPH_RECORD=200, BEAM=8, MAX_KANA=DEVICE_TEXT_MAX/3 };
static const uint8_t *data;
// Surfaces for literal kana point here; callers may release their reading immediately.
static char cached_reading[DEVICE_TEXT_MAX+1];
static unsigned cached_kana;
static unsigned groups, classes, rows, matrix, glyphs, glyph_count;
static uint32_t le32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1]<<8 | (uint32_t)p[2]<<16 | (uint32_t)p[3]<<24;
}
static unsigned le16(const uint8_t *p) { return p[0] | (unsigned)p[1]<<8; }
bool phrase_open(const uint8_t *p,size_t size)
{
    if (!p || size<HEADER || memcmp(p,"FKP1",4) || le32(p+4)!=size) return false;
    unsigned n=le32(p+8), k=le32(p+12), ro=le32(p+16), ma=le32(p+20), gl=le32(p+24), gc=le32(p+28);
    if (!n || !k || k>384 || n>(size-HEADER)/4 || ro!=HEADER+4*n || ro>=ma ||
        gl>size || ma>gl || gl-ma!=2*k*k || gc>(size-gl)/GLYPH_RECORD ||
        size-gl!=gc*GLYPH_RECORD) return false;
    cached_kana=0;
    data=p;groups=n;classes=k;rows=ro;matrix=ma;glyphs=gl;glyph_count=gc;
    return true;
}
#ifdef ESP_PLATFORM
bool phrase_start(void)
{
    const esp_partition_t *part=NULL;
    if (esp_partition_register_external(NULL,0xb00000,0x500000,"kana_phrases",
        ESP_PARTITION_TYPE_DATA,0x41,&part)!=ESP_OK) return false;
    uint8_t h[HEADER];
    if (esp_partition_read(part,0,h,sizeof h)!=ESP_OK || memcmp(h,"FKP1",4)) return false;
    unsigned size=le32(h+4);
    if (size<HEADER || size>part->size) return false;
    const void *p; esp_partition_mmap_handle_t handle;
    if (esp_partition_mmap(part,0,size,ESP_PARTITION_MMAP_DATA,&p,&handle)!=ESP_OK) return false;
    if (phrase_open(p,size)) return true;
    esp_partition_munmap(handle);
    return false;
}
#endif
const uint8_t *phrase_glyph(uint32_t cp)
{
    unsigned lo=0,hi=glyph_count;
    while (lo<hi) {
        unsigned mid=(lo+hi)/2;const uint8_t *g=data+glyphs+mid*GLYPH_RECORD;
        uint32_t id=le32(g);
        if (id==cp) return g+4;
        if (id<cp) lo=mid+1; else hi=mid;
    }
    return NULL;
}
typedef struct {
    int cost;
    unsigned short right;
    uint8_t from, parent, bytes;
    const uint8_t *surface;
} path_t;
// Only the single dictionary worker touches the lattice. Once a position is
// expanded, its paths never move, so later positions can point back to them.
static path_t paths[MAX_KANA+1][BEAM];
static uint8_t count[MAX_KANA+1];
static int transition(unsigned right,unsigned left)
{
    return (int16_t)le16(data+matrix+2*(right*classes+left));
}
static void offer(unsigned from,unsigned parent,unsigned end,unsigned right,int best,
                  const uint8_t *surface,unsigned bytes)
{
    unsigned worst=0, same=0, worst_same=0;
    for(unsigned i=0;i<count[end];++i) {
        const path_t *p=&paths[end][i];
        if(p->cost>paths[end][worst].cost) worst=i;
        if(p->right!=right) continue;
        if(p->from==from && p->parent==parent && p->bytes==bytes && !memcmp(p->surface,surface,bytes)) {
            if(best<p->cost) paths[end][i].cost=best;
            return;
        }
        if(!same || p->cost>paths[end][worst_same].cost) worst_same=i;
        ++same;
    }
    unsigned slot=count[end];
    if(same>=3) slot=worst_same;
    else if(slot==BEAM) slot=worst;
    if(slot==count[end]) ++count[end];
    else if(paths[end][slot].cost<=best) return;
    paths[end][slot]=(path_t){best,right,from,parent,bytes,surface};
}
static void extend(unsigned from,unsigned end,unsigned left,unsigned right,int word_cost,
                   const uint8_t *surface,unsigned bytes)
{
    for (unsigned i=0;i<count[from];++i) {
        int cost=paths[from][i].cost+transition(paths[from][i].right,left)+word_cost;
        offer(from,i,end,right,cost,surface,bytes);
    }
}
static const uint8_t *row_at(unsigned index)
{
    unsigned offset=le32(data+HEADER+4*index);
    return offset<matrix-rows ? data+rows+offset : NULL;
}
// Find the first lexicon key with this prefix; longer prefixes start there too.
static const uint8_t *prefix_row(const uint8_t *key,unsigned len,unsigned *first)
{
    unsigned lo=*first,hi=groups;
    while(lo<hi) {
        unsigned mid=(lo+hi)/2;
        const char *row=(const char *)row_at(mid);
        if(!row) return NULL;
        if(strncmp(row,(const char *)key,len)<0) lo=mid+1; else hi=mid;
    }
    *first=lo;
    if(lo==groups) return NULL;
    const uint8_t *row=row_at(lo);
    if(!row) return NULL;
    return strncmp((const char*)row,(const char*)key,len)==0 ? row : NULL;
}
unsigned phrase_decode(const char *reading,char words[PHRASE_CHOICES][DEVICE_TEXT_MAX+1],phrase_tails_t *tails)
{
    if (tails) tails->count=0;
    size_t bytes=strlen(reading); unsigned n=bytes/3;
    if (!data || n<2 || n>MAX_KANA || 3*n!=bytes) return false;
    uint8_t key[MAX_KANA];
    for(unsigned i=0;i<n;++i) {
        const uint8_t *s=(const uint8_t*)reading+3*i;
        unsigned cp=(s[0]&15)*4096u+(s[1]&63)*64u+(s[2]&63);
        if ((cp<0x3041 || cp>0x3096) && cp!=0x30fc) return false;
        key[i]=cp==0x30fc?96:cp-0x3040;
    }
    unsigned common=0;
    while (common<n && common<cached_kana &&
           !memcmp(cached_reading+3*common,reading+3*common,3)) ++common;
    memcpy(cached_reading+3*common,reading+3*common,bytes-3*common+1);
    cached_kana=n;
    memset(count+common+1,0,n-common);
    count[0]=1; paths[0][0]=(path_t){0};
    // Paths ending in the unchanged prefix are complete. New dictionary words
    // may still straddle the edit, up to the lexicon's maximum 24 kana.
    unsigned start=common>23 ? common-23 : 0;
    for (unsigned i=start;i<n && common<n;++i) {
        if (i>=common) extend(i,i+1,0,0,13500,(const uint8_t*)cached_reading+3*i,3);
        unsigned first=0;
        for (unsigned len=i<common ? common+1-i : 1;i+len<=n && len<=24;++len) {
            const uint8_t *row=prefix_row(key+i,len,&first);
            if (!row) break;
            if (row[len]) continue;
            const uint8_t *p=row+len+1;
            if(p>=data+matrix) continue;
            unsigned options=*p++;
            if(options>12) continue;
            while (options--) {
                if(data+matrix-p<7) break;
                unsigned left=le16(p),right=le16(p+2),size=p[6];
                if(left>=classes || right>=classes || data+matrix-p<7+(int)size) break;
                extend(i,i+len,left,right,(int16_t)le16(p+4),size?p+7:(const uint8_t*)cached_reading+3*i,size?size:3*len);
                p+=7+size;
            }
        }
    }
    unsigned result=0, visited=0;
    for(unsigned attempt=0;attempt<count[n] && result<PHRASE_CHOICES;++attempt) {
        int best=0;unsigned slot=BEAM;
        for(unsigned i=0;i<count[n];++i) {
            if(visited&(1u<<i)) continue;
            int cost=paths[n][i].cost+transition(paths[n][i].right,0);
            if(slot==BEAM || cost<best) {best=cost;slot=i;}
        }
        visited|=1u<<slot;
        const path_t *parts[MAX_KANA];unsigned num=0,used=0;
        for(unsigned end=n;end;) {
            const path_t *p=&paths[end][slot];parts[num++]=p;used+=p->bytes;
            end=p->from;slot=p->parent;
        }
        if(used>DEVICE_TEXT_MAX) continue;
        if (tails && !result) {
            unsigned prefix=used;
            for (unsigned j=0;j<num && j<PHRASE_TAILS;++j) {
                prefix-=parts[j]->bytes;
                if (prefix) tails->cut[tails->count++]=(phrase_boundary_t){3u*parts[j]->from,prefix};
            }
        }
        char *out=words[result];
        while(num) { const path_t *p=parts[--num];memcpy(out,p->surface,p->bytes);out+=p->bytes; }
        *out=0;
        unsigned i=0;
        while(i<result && strcmp(words[i],words[result])) ++i;
        if(i==result) ++result;
    }
    return result;
}

unsigned phrase_candidates(const char *reading,char words[PHRASE_CHOICES][DEVICE_TEXT_MAX+1])
{
    return phrase_decode(reading,words,NULL);
}
