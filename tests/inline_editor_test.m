#import <Foundation/Foundation.h>
#include <assert.h>
#include "../main/composer.h"
#include "../host/macos/editor_raster.h"

static uint32_t field=73;
static unsigned sends;
static char delivered[DEVICE_TEXT_MAX+1];
uint32_t device_link_field(void) { return field; }
bool device_link_enqueue(uint32_t target,const char *text)
{
    assert(target==field);
    ++sends;
    strcpy(delivered,text);
    return true;
}
static int pixel(const uint8_t *b,int x,int y)
{
    return !!(b[y*(CANDIDATE_STRIP_WIDTH/8)+x/8] & (0x80>>(x&7)));
}
static void check_latin_spacing(void)
{
    uint8_t high[CANDIDATE_STRIP_BYTES],low[CANDIDATE_STRIP_BYTES];
    compose_clear();
    assert(compose_insert("前iW a後",false));
    compose_move(-1);
    compose_candidates();
    compose_render(high,low,NULL,0);
    // Draft starts at x=4. The caret is drawn two pixels before the pen.
    int caret=4+30+8+26+7+17-2;
    for (int y=5;y<34;++y) assert(pixel(high,caret,y) && pixel(low,caret,y));
    assert(compose_select(0));
    assert(compose_commit(false) && !strcmp(delivered,"前iW A後"));
    compose_clear();
}
static void check_inline(NSDictionary *context)
{
    NSData *frame=FlickInlineEditorRaster(context,field);
    const uint8_t *host=frame.bytes, *tag=host+INLINE_TAG_OFFSET;
    assert(!memcmp(tag,INLINE_TAG,4) && candidate_u32(tag+4)==field);
    unsigned x=tag[8]+256u*tag[9];
    const uint8_t *line=host+(tag[10]?INLINE_LINE_BYTES:0);
    assert(x>=4 && x+60<CANDIDATE_STRIP_WIDTH);
    compose_clear();
    const char *steps[]={"な","い"};
    for(unsigned n=0;n<2;++n) {
        uint8_t high[CANDIDATE_STRIP_BYTES],low[CANDIDATE_STRIP_BYTES];
        uint8_t local[CANDIDATE_STRIP_BYTES],local_low[CANDIDATE_STRIP_BYTES];
        assert(compose_insert(steps[n],false)); compose_candidates();
        compose_render(high,low,host,field);
        compose_render(local,local_low,NULL,0);
        unsigned head=0,tail=0;
        for(int y=0;y<CANDIDATE_CONTEXT_HEIGHT;++y) {
            for(unsigned col=0;col<x-2;++col) {
                assert(pixel(high,col,y)==pixel(line,col,y));
                head+=pixel(high,col,y);
            }
            unsigned width=30*(n+1);
            for(unsigned col=0;col<width;++col) {
                assert(pixel(high,x+col,y)==pixel(local,4+col,y));
                assert(pixel(low,x+col,y)==pixel(local_low,4+col,y));
                tail+=pixel(high,x+col,y);
            }
            for(unsigned col=x+width+2;col<CANDIDATE_STRIP_WIDTH;++col)
                assert(pixel(high,col,y)==pixel(line,col-width,y));
        }
        assert(head && tail);
        assert(!memcmp(high+INLINE_LINE_BYTES,local+INLINE_LINE_BYTES,CANDIDATE_STRIP_BYTES-INLINE_LINE_BYTES));
        compose_render(high,low,host,field+1);
        assert(!memcmp(high,local,sizeof(high)) && !memcmp(low,local_low,sizeof(low)));
    }
    unsigned before=sends;
    assert(compose_commit(false) && sends==before+1 && !strcmp(delivered,"ない"));
}
int main(void)
{
    @autoreleasepool {
        __attribute__((objc_precise_lifetime)) NSData *dict=[NSData dataWithContentsOfFile:@"build/device-dictionary.bin"];
        __attribute__((objc_precise_lifetime)) NSData *pack=[NSData dataWithContentsOfFile:@"build/phrase-pack.bin"];
        assert(device_dict_open(dict.bytes,dict.length) && phrase_open(pack.bytes,pack.length));
        NSData *extra=[NSData dataWithContentsOfFile:@"main/homophones.z"];
        assert(device_homophones_open(extra.bytes,extra.length));
        compose_clear();
        assert(compose_insert("こうしょう",false)); compose_candidates();
        unsigned slot=0;
        while(slot<composer.choices && strcmp(composer.words[slot],"校章")) ++slot;
        assert(slot>=3 && slot<composer.choices);
        assert(compose_select_index(slot) && !strcmp(composer.text,"校章"));

        compose_clear();
        NSData *history=FlickInlineEditorRaster(@{@"text":@"一行目\r\n二行目\n三行目",@"caret":@11},field);
        const uint8_t *past=history.bytes;
        assert(past[INLINE_TAG_OFFSET+11]==2);
        assert(compose_insert("追記\n下書き",false));
        uint8_t highPast[CANDIDATE_STRIP_BYTES],lowPast[CANDIDATE_STRIP_BYTES];
        for(unsigned back=1;back<=4;back++) {
            composer.history=back;
            compose_render(highPast,lowPast,past,field);
            assert(composer.history==MIN(back,3u));
            if(back>=2) {
                NSString *expected=back==2?@"二行目":@"一行目";
                NSData *row=FlickEditorRaster(@{@"text":expected,@"caret":@3,@"history":@YES},@[]);
                assert(!memcmp(highPast,row.bytes,INLINE_LINE_BYTES));
            }
            assert(!strcmp(composer.text,"追記\n下書き") && composer.cursor==strlen(composer.text));
        }
        compose_render(highPast,lowPast,past,field+1);
        assert(composer.history==1);
        assert(compose_insert("。",false) && !composer.history);
        compose_clear();
        puts("PASS: supplemental homophones, host and draft line history, field isolation, resume typing");
        NSMutableArray *lines=[NSMutableArray new];
        for(unsigned i=0;i<14;++i) [lines addObject:[NSString stringWithFormat:@"履歴%u",i]];
        NSString *paragraph=[lines componentsJoinedByString:@"\n"];
        NSDictionary *context=@{@"text":paragraph,@"caret":@(paragraph.length)};
        NSData *first=FlickInlineEditorPage(context,field,0);
        assert(((const uint8_t *)first.bytes)[INLINE_NAV_OFFSET+4]==13);
        assert(((const uint8_t *)first.bytes)[INLINE_TAG_OFFSET+11]==0);
        assert(!memcmp(first.bytes,FlickInlineEditorRaster(context,field).bytes,INLINE_LINE_BYTES));
        composer.history=12;compose_render(highPast,lowPast,first.bytes,field);
        assert(composer.history==12 && composer.host_page==12);
        NSData *loaded=FlickInlineEditorPage(context,field,composer.host_page);
        compose_render(highPast,lowPast,loaded.bytes,field);
        NSData *expected=FlickEditorRaster(@{@"text":@"履歴1",@"caret":@3,@"history":@YES},@[]);
        assert(!memcmp(highPast,expected.bytes,INLINE_LINE_BYTES));
        compose_clear();
        NSString *longLine=@"あいうえおかきくけこさしすせそたちつてとなにぬねの";
        assert(compose_insert(longLine.UTF8String,false));
        compose_render(highPast,lowPast,NULL,0);
        uint16_t current=candidate_crc16(highPast,INLINE_LINE_BYTES);
        composer.history=1;compose_render(highPast,lowPast,NULL,0);
        assert(composer.history==1 && current!=candidate_crc16(highPast,INLINE_LINE_BYTES));
        assert(!strcmp(composer.text,longLine.UTF8String) && composer.cursor==strlen(composer.text));
        composer.history=0;compose_render(highPast,lowPast,NULL,0);
        assert(current==candidate_crc16(highPast,INLINE_LINE_BYTES));
        compose_clear();
        NSDictionary *longContext=@{@"text":longLine,@"caret":@(longLine.length)};
        NSData *older=FlickInlineEditorPage(longContext,field,1);
        expected=FlickEditorRaster(@{@"text":[longLine substringToIndex:9],@"caret":@9,@"history":@YES},@[]);
        composer.history=1;compose_render(highPast,lowPast,older.bytes,field);
        assert(composer.host_page==1 && !memcmp(highPast,expected.bytes,INLINE_LINE_BYTES));
        compose_clear();
        puts("PASS: older pages fetched on demand; unbroken host and device text; cursor and draft preserved");
        check_latin_spacing();
        check_inline(@{@"text":@"変わって",@"caret":@4});
        check_inline(@{@"text":@"変わってよ",@"caret":@4});
        check_inline(@{@"text":@"前の行\n変わっているよ",@"caret":@10,@"selected":[NSValue valueWithRange:NSMakeRange(8,2)]});
        compose_clear(); assert(compose_insert("かわって",false));compose_candidates();
        unsigned i=0;while(i<composer.choices && strcmp(composer.words[i],"変わって")) ++i;
        assert(i<composer.choices && compose_select_index(i));assert(compose_insert("な",false) && !strcmp(composer.text,"変わってな"));
        assert(compose_insert("い",false) && !strcmp(composer.text,"変わってない"));
        uint8_t high[CANDIDATE_STRIP_BYTES],low[CANDIDATE_STRIP_BYTES];
        compose_render(high,low,NULL,0);
        printf("Local sentence row CRC %04x/%04x\n",candidate_crc16(high,INLINE_LINE_BYTES),candidate_crc16(low,INLINE_LINE_BYTES));
        assert(compose_commit(false) && !strcmp(delivered,"変わってない"));
        puts("PASS: candidate then suffix, Mac text then draft, insertion and replacement, other field hidden, no duplicated prefix");
    }
}
