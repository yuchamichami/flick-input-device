#include "composer.h"
#include "ui_layout.h"
#include "phrase.h"
#include "mobile_predictions.h"
#include "candidate_strip.h"
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#endif
composer_t composer;
#define C composer
static unsigned previous(unsigned pos)
{
    if(pos) while ((C.text[--pos]&0xc0)==0x80 && pos) {}
    return pos;
}
static unsigned next(unsigned pos)
{
    if(C.text[pos]) while ((C.text[++pos]&0xc0)==0x80) {}
    return pos;
}
static unsigned code(const char *s)
{
    const uint8_t *p=(const uint8_t*)s;
    if (*p<128) return *p;
    if (*p<224) return (p[0]&31)*64+(p[1]&63);
    if (*p<240) return (p[0]&15)*4096+(p[1]&63)*64+(p[2]&63);
    return (p[0]&7)*262144+(p[1]&63)*4096+(p[2]&63)*64+(p[3]&63);
}
static bool splice(unsigned from,unsigned to,const char *value)
{
    size_t len=strlen(C.text),n=strlen(value);
    if (from>to || to>len || len-(to-from)+n>DEVICE_TEXT_MAX) {C.blocked=true;++C.revision;return false;}
    if (!len) C.owner=device_link_field();
    memmove(C.text+from+n,C.text+to,len-to+1);
    memcpy(C.text+from,value,n);
    C.cursor=from+n; C.boundary=C.boundary<from ? C.boundary : from;
    C.history=0;C.choices=0;C.blocked=false;C.dirty=true;++C.revision;
    return true;
}
bool compose_insert(const char *s,bool replace)
{
    return splice(replace?previous(C.cursor):C.cursor,C.cursor,s);
}
void compose_move(int delta)
{
    C.cursor=delta<0?previous(C.cursor):next(C.cursor);
    if(C.boundary>C.cursor) C.boundary=C.cursor;
    C.history=0;C.page=C.visible_choices=C.choices=0;C.dirty=true;++C.revision;
}
void compose_erase(void)
{
    if(C.cursor) splice(previous(C.cursor),C.cursor,"");
}
void compose_clear(void)
{
    uint32_t rev=C.revision+1;memset(&C,0,sizeof C);C.revision=rev;
}
typedef struct {
    uint32_t revision;
    char key[DEVICE_TEXT_MAX+1];
    char left[MOBILE_CONTEXT_BYTES+1];
    char preferred[WORD_BYTES];
} search_request_t;

typedef struct {
    uint32_t revision;
    unsigned count;
    char words[DICT_CHOICES+PHRASE_CHOICES+2][DEVICE_TEXT_MAX+1];
} search_result_t;

// Store only explicit choices. The UI task owns this session history; no flash writes.
enum { LEARNED=24, LEARN_READING=49 };
typedef struct { char reading[LEARN_READING], word[WORD_BYTES]; } learned_t;
static learned_t *learned;
static unsigned learn_next;
void compose_enable_learning(void)
{
#ifdef ESP_PLATFORM
    if (!learned) learned=heap_caps_calloc(LEARNED,sizeof(*learned),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
#else
    static learned_t host_history[LEARNED];
    learned=host_history;
#endif
}
static void remember(const char *reading,const char *word)
{
    if (!learned || strlen(reading)>=LEARN_READING || strlen(word)>=WORD_BYTES) return;
    for (unsigned i=0;i<LEARNED;++i) {
        if (!strcmp(learned[i].reading,reading)) {
            strcpy(learned[i].word,word);
            return;
        }
    }
    strcpy(learned[learn_next].reading,reading);
    strcpy(learned[learn_next].word,word);
    learn_next=(learn_next+1)%LEARNED;
}

enum { LIST_CAP=DICT_CHOICES+PHRASE_CHOICES+2, POOL_CAP=LIST_CAP+2*MOBILE_CHOICES+2 };
typedef struct { const char *word; int score; } ranked_t;

static void offer_word(ranked_t *pool,unsigned *count,const char *word,int score)
{
    for (unsigned i=0;i<*count;++i) {
        if (!strcmp(pool[i].word,word)) {
            if (score>pool[i].score) pool[i].score=score;
            return;
        }
    }
    if (*count<POOL_CAP) pool[(*count)++]=(ranked_t){word,score};
}
static void search(const search_request_t *request,search_result_t *result)
{
    const char *key=request->key;
    result->revision=request->revision;
    static char singles[DICT_CHOICES][WORD_BYTES];
    static char phrases[PHRASE_CHOICES][DEVICE_TEXT_MAX+1];
    size_t exact=0;
    unsigned count=device_dict_matches(key,singles,&exact);
    phrase_tails_t tails;
    unsigned sentences=phrase_decode(key,phrases,&tails);
    ranked_t pool[POOL_CAP];
    unsigned used=0;
    // Preserve dictionary order as the backoff for readings absent from the corpus.
    if (exact && strlen(key)<=12) offer_word(pool,&used,singles[0],94);
    if (sentences) offer_word(pool,&used,phrases[0],93);
    for (unsigned j=0;j<exact;++j) offer_word(pool,&used,singles[j],90-(int)j);
    for (unsigned j=1;j<sentences;++j) offer_word(pool,&used,phrases[j],72-(int)j);
    char kata[DEVICE_TEXT_MAX+1];
    size_t size=strlen(key);
    memcpy(kata,key,size+1);
    for(size_t i=0;i<size;i+=3) {
        unsigned cp=code(key+i);
        if(cp<=0x3096) cp+=0x60;
        kata[i]=0xe0|(cp>>12);
        kata[i+1]=0x80|((cp>>6)&63);
        kata[i+2]=0x80|(cp&63);
    }
    offer_word(pool,&used,key,64);
    offer_word(pool,&used,kata,63);
    for (unsigned j=exact;j<count;++j) offer_word(pool,&used,singles[j],60-(int)j);
    mobile_choice_t matches[MOBILE_CHOICES];
    unsigned n=mobile_lookup(key,"",matches);
    for (unsigned i=0;i<n;++i) offer_word(pool,&used,matches[i].word,matches[i].score);
    // Prefer the longest matching suffix of the actual text left of the reading.
    const char *left=request->left;
    while (*left) {
        n=mobile_lookup(key,left,matches);
        if (n) {
            for (unsigned i=0;i<n;++i) offer_word(pool,&used,matches[i].word,matches[i].score);
            break;
        }
        do { ++left; } while (((unsigned char)*left&0xc0)==0x80);
    }
    // A single optional completion for the tail of an unconfirmed sentence.
    // All cuts come from the winning segmentation; the exact sentence stays available.
    char continuation[DEVICE_TEXT_MAX+1];
    int strongest=0;
    if (size>=18) for (unsigned j=0;j<tails.count;++j) {
        phrase_boundary_t cut=tails.cut[j];
        unsigned typed=(size-cut.reading_byte)/3;
        if (typed<3 || typed>MOBILE_MAX_KANA) continue;
        // A speculative tail must agree with kanji already explained by the
        // best full conversion (e.g. 学校に行く must not become 学校にいくらですか).
        const char *surface=phrases[0]+cut.surface_byte;
        size_t stable=0;
        for (size_t pos=0;surface[pos];) {
            unsigned cp=code(surface+pos);
            do { ++pos; } while (((unsigned char)surface[pos]&0xc0)==0x80);
            if (cp>=0x3400 && cp<=0x9fff) stable=pos;
        }
        n=mobile_lookup(key+cut.reading_byte,"",matches);
        for (unsigned i=0;i<n;++i) {
            if (!matches[i].missing || matches[i].score<105 ||
                strncmp(matches[i].word,surface,stable)) continue;
            size_t length=strlen(matches[i].word);
            int confidence=(int)matches[i].score+(int)typed*3;
            if (confidence<=strongest || cut.surface_byte+length>DEVICE_TEXT_MAX) continue;
            memcpy(continuation,phrases[0],cut.surface_byte);
            memcpy(continuation+cut.surface_byte,matches[i].word,length+1);
            strongest=confidence;
        }
    }
    if (strongest) offer_word(pool,&used,continuation,92);
    if (*request->preferred) offer_word(pool,&used,request->preferred,255);
    // Stable insertion sort of pointers. Copy UTF-8 only once per displayed choice.
    for (unsigned i=1;i<used;++i) {
        ranked_t value=pool[i];
        unsigned at=i;
        while (at && pool[at-1].score<value.score) { pool[at]=pool[at-1]; --at; }
        pool[at]=value;
    }
    result->count=0;
    unsigned literals_left=strcmp(kata,key)?2:1;
    for (unsigned i=0;i<used && result->count<LIST_CAP;++i) {
        bool literal=!strcmp(pool[i].word,key) || !strcmp(pool[i].word,kata);
        if (!literal && LIST_CAP-result->count<=literals_left) continue;
        strcpy(result->words[result->count++],pool[i].word);
        if (literal) --literals_left;
    }
}

#ifdef ESP_PLATFORM
static QueueHandle_t requests,results;
static void dictionary_worker(void *unused)
{
    (void)unused;
    search_request_t request;
    static search_result_t result;
    for(;;) {
        xQueueReceive(requests,&request,portMAX_DELAY);
        search(&request,&result);
        xQueueOverwrite(results,&result);
    }
}

bool compose_start_worker(void)
{
    requests=xQueueCreate(1,sizeof(search_request_t));
    results=xQueueCreate(1,sizeof(search_result_t));
    if(requests && results && xTaskCreate(dictionary_worker,"kana_dict",6144,NULL,1,NULL)==pdPASS) return true;
    if(requests) vQueueDelete(requests);
    if(results) vQueueDelete(results);
    requests=results=NULL;
    return false;
}
#endif

// UI revisions can also change after a rejected send or a full draft.
static uint32_t requested_revision;
static void layout_candidates(void);
static void apply_result(const search_result_t *result)
{
    if(result->revision!=requested_revision || C.dirty || !compose_has_reading()) return;
    memcpy(C.words,result->words,result->count*sizeof(C.words[0]));
    C.page=0;
    C.visible_choices=C.choices=result->count;
    layout_candidates();
    ++C.revision;
}

static bool is_reading_kana(unsigned pos)
{
    unsigned ch=code(C.text+pos);
    return (ch>=0x3041 && ch<=0x3096) || ch==0x30fc;
}
bool compose_has_reading(void)
{
    return C.cursor>C.boundary && is_reading_kana(previous(C.cursor));
}
void compose_confirm_reading(void)
{
    C.boundary=C.start=C.cursor;
    C.page=C.visible_choices=C.choices=0;
    C.dirty=true;
    ++C.revision; // Ignore any in-flight dictionary result for the old reading.
}
static bool ascii_letter(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static void uppercase_candidate(void)
{
    while (C.start > C.boundary && ascii_letter(C.text[C.start-1])) --C.start;
    bool changed = false;
    unsigned length = C.cursor-C.start;
    for (unsigned i=0; i<length; ++i) {
        char c=C.text[C.start+i];
        if (c >= 'a' && c <= 'z') {
            c=(char)(c-'a'+'A');
            changed=true;
        }
        C.words[0][i]=c;
    }
    C.words[0][length]=0;
    C.page=0;
    C.visible_choices=C.choices=changed ? 1 : 0;
    layout_candidates();
}

static bool prepare_search(search_request_t *request)
{
    if (!C.dirty) return false;
    unsigned previous_start=C.start;
    C.dirty=false; C.start=C.cursor; C.choices=0;
    if (C.cursor>C.boundary && ascii_letter(C.text[C.cursor-1])) {
        uppercase_candidate();
        return false;
    }
    while(C.start>C.boundary) {
        unsigned prev=previous(C.start);
        if(!is_reading_kana(prev)) break;
        C.start=prev;
    }
    unsigned n=C.cursor-C.start;
    if (!n || C.start!=previous_start) C.page=C.visible_choices=0;
    if (!n || n>DEVICE_TEXT_MAX) return false;
    requested_revision=request->revision=C.revision;
    memcpy(request->key,C.text+C.start,n);
    request->key[n]=0;
    unsigned left=C.start;
    for (unsigned i=0;i<4 && left;++i) {
        unsigned at=previous(left);
        if (C.text[at]=='\n') break;
        left=at;
    }
    memcpy(request->left,C.text+left,C.start-left);
    request->left[C.start-left]=0;
    request->preferred[0]=0;
    for (unsigned i=0;learned && i<LEARNED;++i) {
        if (!strcmp(learned[i].reading,request->key)) {
            strcpy(request->preferred,learned[i].word);
            break;
        }
    }
    return true;
}

void compose_candidates(void)
{
    static search_result_t result;
#ifdef ESP_PLATFORM
    if(results && xQueueReceive(results,&result,0)==pdTRUE) apply_result(&result);
#endif
    search_request_t request;
    if (!prepare_search(&request)) return;
#ifdef ESP_PLATFORM
    if(requests) { xQueueOverwrite(requests,&request); return; }
#endif
    search(&request,&result);
    apply_result(&result);
}
void compose_page(int delta)
{
    if(!C.choices) return;
    unsigned pages=C.page_count;
    if (pages==1) return;
    C.page=(C.page+pages+(delta<0?-1:1))%pages;++C.revision;
}
bool compose_commit(bool explicit_target)
{
    if (!C.text[0]) return false;
    uint32_t field=device_link_field();
    if (field && (explicit_target || field==C.owner) && device_link_enqueue(field,C.text)) {compose_clear();return true;}
    C.blocked=true;++C.revision;return false;
}
bool compose_select(unsigned slot)
{
    choice_page_t page=compose_current_page();
    return slot<page.columns && compose_select_index(page.first+slot);
}
bool compose_select_index(unsigned i)
{
    if (i>=C.choices) return false;
    unsigned len=C.cursor-C.start;
    char reading[LEARN_READING];
    if (len<sizeof(reading)) { memcpy(reading,C.text+C.start,len); reading[len]=0; }
    if (!splice(C.start,C.cursor,C.words[i])) return false;
    if (len<sizeof(reading) && !ascii_letter(reading[0])) remember(reading,C.words[i]);
    // Freeze this reading for subsequent conversion while keeping the line editable.
    C.boundary=C.cursor;
    C.page=C.visible_choices=0;
    return true;
}
static void put(uint8_t *b,int x,int y)
{
    if((unsigned)x<CANDIDATE_STRIP_WIDTH && (unsigned)y<CANDIDATE_STRIP_HEIGHT)
        b[y*(CANDIDATE_STRIP_WIDTH/8)+x/8]|=0x80>>(x&7);
}
// Rounded advances from the same 30 px Noto Sans JP Regular used to bake
// the centered 28 px glyph tiles in both on-device font packs.
static int text_advance(unsigned cp)
{
    static const uint8_t ascii[] = {
        7, 10, 14, 17, 17, 28, 20, 8, 10, 10, 14, 17, 8, 10, 8, 12,
        17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 8, 8, 17, 17, 17, 14,
        28, 18, 20, 19, 21, 18, 17, 21, 22, 9, 16, 19, 16, 24, 22, 22,
        19, 22, 19, 18, 18, 22, 17, 26, 17, 16, 18, 10, 12, 10, 17, 17,
        18, 17, 19, 15, 19, 17, 10, 17, 18, 8, 8, 17, 9, 28, 18, 18,
        19, 19, 12, 14, 11, 18, 16, 24, 15, 16, 14, 10, 8, 10, 17,
    };
    return cp>=32 && cp<=126 ? ascii[cp-32] : 30;
}

static void glyph(uint8_t *high,uint8_t *low,unsigned cp,int x,int y)
{
    x -= 14-(text_advance(cp)+1)/2;
    const uint8_t *smooth=phrase_glyph(cp);
    if (smooth) {
        for(int row=0;row<28;++row) for(int col=0;col<28;++col) {
            unsigned alpha=(smooth[7*row+col/4]>>(6-2*(col%4)))&3;
            if(alpha&2) put(high,x+col,y+row);
            if(alpha&1) put(low,x+col,y+row);
        }
        return;
    }
    const uint8_t *g=device_glyph(cp);
    if(!g && cp==0x2026) {
        // Older on-device fonts omit U+2026. Draw a centered three-dot mark.
        for(int dot=0;dot<3;++dot)
            for(int dy=0;dy<3;++dy) for(int dx=0;dx<3;++dx) {
                put(high,x+5+7*dot+dx,y+13+dy);
                put(low,x+5+7*dot+dx,y+13+dy);
            }
        return;
    }
    if(!g) g=device_glyph('?');
    if(g) for(int row=0;row<28;++row) for(int col=0;col<28;++col)
        if(g[4*row+col/8]&(0x80>>(col&7))) {put(high,x+col,y+row);put(low,x+col,y+row);}
}
static const char *next_char(const char *s)
{
    do { ++s; } while ((*s&0xc0)==0x80);
    return s;
}

enum { CHOICE_MARGIN=3*UI_UNIT, CHOICE_MIN_WIDTH=18*UI_UNIT, CHOICE_TEXT_Y=CANDIDATE_CONTEXT_HEIGHT+17 };

static int choice_width(const char *word)
{
    int width=0;
    for (const char *s=word;*s;s=next_char(s)) width+=text_advance(code(s));
    return width;
}

// Build pages once per dictionary result. Rendering and touch use the same columns.
static void layout_candidates(void)
{
    C.page_count=0;
    unsigned x=0;
    for (unsigned i=0;i<C.visible_choices;++i) {
        int width=choice_width(C.words[i])+2*CHOICE_MARGIN;
        width=(width+UI_UNIT-1)/UI_UNIT*UI_UNIT;
        if (width<CHOICE_MIN_WIDTH) width=CHOICE_MIN_WIDTH;
        if (width>CANDIDATE_STRIP_WIDTH) width=CANDIDATE_STRIP_WIDTH;
        if (i==0 || x+width>CANDIDATE_STRIP_WIDTH) {
            C.pages[C.page_count++]=(choice_page_t){.first=i};
            x=0;
        }
        x+=width;
        C.choice_end[i]=x;
        ++C.pages[C.page_count-1].columns;
    }
}
choice_page_t compose_current_page(void)
{
    return C.visible_choices && C.page<C.page_count ? C.pages[C.page] : (choice_page_t){0,0};
}

int compose_choice_slot(int x)
{
    choice_page_t page=compose_current_page();
    int left=0;
    for (unsigned slot=0;slot<page.columns;++slot) {
        int right=C.choice_end[page.first+slot];
        if (x<right) return x>=left+6 && x<right-6 ? (int)slot : -1;
        left=right;
    }
    return -1;
}

static void draw_candidate(uint8_t *high,uint8_t *low,int left,int cell_width,const char *word)
{
    int width=choice_width(word);
    int budget=cell_width-2*CHOICE_MARGIN;
    bool truncate=width>budget;
    const char *end=word;
    if (truncate) {
        width=text_advance(0x2026);
        while (*end && width+text_advance(code(end))<=budget) {
            width+=text_advance(code(end));
            end=next_char(end);
        }
    } else end=word+strlen(word);
    // Match the leading inset of the editable line, including on short pages.
    int x=left+UI_UNIT;
    for (const char *s=word;s<end;s=next_char(s)) {
        unsigned cp=code(s);
        glyph(high,low,cp,x,CHOICE_TEXT_Y);
        x+=text_advance(cp);
    }
    if (truncate) glyph(high,low,0x2026,x,CHOICE_TEXT_Y);
}
// Copy only the visible cut of the host line. The pixels never enter the outgoing text.
static void copy_host_line(uint8_t *high,uint8_t *low,const uint8_t *line,
                           int src,int dst,int width)
{
    const int stride=CANDIDATE_STRIP_WIDTH/8;
    for(int y=0;y<CANDIDATE_CONTEXT_HEIGHT;++y) {
        for(int i=0;i<width;++i) {
            int px=src+i;
            if(line[y*stride+px/8] & (0x80u>>(px&7))) {
                put(high,dst+i,y);
                put(low,dst+i,y);
            }
        }
    }
}

// Walk the same pixel span for the current line and for history navigation.
static unsigned line_start(unsigned cursor,int limit,int *used)
{
    int width=0;
    while (cursor) {
        unsigned prev=previous(cursor);
        int advance=text_advance(code(C.text+prev));
        if (C.text[prev]=='\n' || width+advance>limit) break;
        width+=advance;
        cursor=prev;
    }
    if (used) *used=width;
    return cursor;
}
static void draw_draft_line(uint8_t *bitmap,uint8_t *low,const uint8_t *host,uint32_t field,
                            unsigned cursor,bool browsing)
{
    int left_width;
    unsigned lo=line_start(cursor,20*28,&left_width);
    int x=4, host_caret=0;
    const uint8_t *line=NULL;
    if(host && field && field==C.owner) {
        const uint8_t *tag=host+INLINE_TAG_OFFSET;
        host_caret=tag[8] | tag[9]<<8;
        if(!memcmp(tag,INLINE_TAG,4) && candidate_u32(tag+4)==field &&
           host_caret>=1 && host_caret+2<CANDIDATE_STRIP_WIDTH && tag[10]<=1)
            line=host+(tag[10]?INLINE_LINE_BYTES:0);
    }
    if(line && lo==0) {
        // Scroll the oldest host pixels off the left before clipping the local caret.
        int available=CANDIDATE_STRIP_WIDTH-32-left_width;
        x=host_caret<available ? host_caret : available;
        if(x<4) x=4;
        int width=x<host_caret ? x : host_caret;
        copy_host_line(bitmap,low,line,host_caret-width,x-width,width);
    }
    unsigned i=lo;
    for(;x<CANDIDATE_STRIP_WIDTH;i=next(i)) {
        if(!browsing && i==cursor) for(int y=5;y<34;y++) {put(bitmap,x-2,y);put(low,x-2,y);}
        if((browsing && i==cursor) || !C.text[i] || C.text[i]=='\n') break;
        unsigned cp=code(C.text+i);
        glyph(bitmap,low,cp,x,5);
        x+=text_advance(cp);
    }
    if(!browsing && line && !C.text[i] && x+2<CANDIDATE_STRIP_WIDTH) {
        int src=host_caret+2, dst=x+2;
        int width=CANDIDATE_STRIP_WIDTH-(src>dst?src:dst);
        copy_host_line(bitmap,low,line,src,dst,width);
    }
}

void compose_render(uint8_t bitmap[CANDIDATE_STRIP_BYTES],uint8_t low[CANDIDATE_STRIP_BYTES],
                    const uint8_t *host,uint32_t field)
{
    memset(bitmap,0,CANDIDATE_STRIP_BYTES);
    memset(low,0,CANDIDATE_STRIP_BYTES);
    unsigned cursor=C.cursor, back=C.history;
    while(back && cursor) {
        unsigned start=line_start(cursor,20*28,NULL);
        if(!start) break;
        cursor=C.text[start-1]=='\n' ? start-1 : line_start(cursor,16*28,NULL);
        --back;
    }
    unsigned draft_pages=C.history-back;
    const uint8_t *tag=host ? host+INLINE_TAG_OFFSET : NULL;
    bool valid=tag && field && (!C.text[0] || C.owner==field) &&
               !memcmp(tag,INLINE_TAG,4) && candidate_u32(tag+4)==field && tag[10]<=1;
    const uint8_t *nav=valid && !memcmp(host+INLINE_NAV_OFFSET,INLINE_NAV,4) ? host+INLINE_NAV_OFFSET : NULL;
    unsigned available=nav ? nav[4] : valid ? tag[11] : 0;
    // Local text can cover part of the Mac's current line even before a newline.
    // Give that line its own stop when the insertion prefix no longer fits.
    bool host_prefix=false;
    if(valid && back && C.text[0]) {
        unsigned head=0;
        for(unsigned i=0;i<cursor && C.text[i]!='\n';i=next(i)) head+=text_advance(code(C.text+i));
        host_prefix=(tag[8]+(tag[9]<<8))+head>CANDIDATE_STRIP_WIDTH-32;
        if(host_prefix) --back;
    }
    if(back>available) back=available;
    C.history=draft_pages+back+(host_prefix?1:0);
    C.host_page=nav ? back : 0;
    if(back && valid) {
        const uint8_t *fallback=host;
        if(nav && nav[5] && nav[6]<=1) fallback=host+nav[6]*INLINE_LINE_BYTES;
        memcpy(bitmap,fallback,INLINE_LINE_BYTES);
        if(back<=tag[11]) {
            size_t at=(1u+tag[10])*INLINE_LINE_BYTES;
            size_t end=nav ? INLINE_NAV_OFFSET : INLINE_TAG_OFFSET;
            for(unsigned n=1;n<=back && at+2<=end;++n) {
                size_t bytes=host[at] | ((size_t)host[at+1]<<8);
                at+=2;
                if(!bytes || bytes>end-at) break;
                if(n==back) candidate_unpack(host+at,bytes,bitmap,INLINE_LINE_BYTES);
                at+=bytes;
            }
        }
        memcpy(low,bitmap,INLINE_LINE_BYTES);
    } else if(valid && (!C.text[0] || host_prefix)) {
        const uint8_t *line=host+(host_prefix && tag[10] ? INLINE_LINE_BYTES : 0);
        memcpy(bitmap,line,INLINE_LINE_BYTES);
        memcpy(low,line,INLINE_LINE_BYTES);
    } else {
        draw_draft_line(bitmap,low,host,field,C.history?cursor:C.cursor,C.history!=0);
    }
    choice_page_t choices=compose_current_page();
    int left=0;
    for(unsigned slot=0;slot<choices.columns;slot++) {
        unsigned idx=choices.first+slot;
        int right=C.choice_end[idx];
        draw_candidate(bitmap,low,left,right-left,C.words[idx]);
        left=right;
    }
}
