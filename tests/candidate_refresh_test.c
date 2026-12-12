// Drive the UI and dictionary completion steps independently, as on the ESP32.
#include "../main/composer.c"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

uint32_t device_link_field(void) { return 41; }
bool device_link_enqueue(uint32_t field,const char *text) { (void)field;(void)text;return false; }

int main(int argc,char **argv)
{
    assert(argc==2);
    FILE *file=fopen(argv[1],"rb");
    assert(file && !fseek(file,0,SEEK_END));
    size_t size=ftell(file);
    rewind(file);
    uint8_t *dict=malloc(size);
    assert(dict && fread(dict,1,size,file)==size && device_dict_open(dict,size));
    fclose(file);

    search_request_t first,late,current;
    search_result_t result;
    uint8_t before[2][CANDIDATE_STRIP_BYTES],after[2][CANDIDATE_STRIP_BYTES];
    const size_t band=CANDIDATE_STRIP_BYTES-INLINE_LINE_BYTES;
    assert(compose_insert("き",false) && prepare_search(&first));
    search(&first,&result);apply_result(&result);
    assert(composer.choices>3);
    compose_page(1);
    compose_render(before[0],before[1],NULL,0);
    assert(compose_insert("ょ",false) && prepare_search(&late));
    assert(compose_insert("う",false) && prepare_search(&current));
    search(&late,&result);apply_result(&result);
    compose_render(after[0],after[1],NULL,0);
    assert(memcmp(before[0],after[0],INLINE_LINE_BYTES)); // Body already reads きょう.
    for(unsigned plane=0;plane<2;plane++)
        assert(!memcmp(before[plane]+INLINE_LINE_BYTES,after[plane]+INLINE_LINE_BYTES,band));
    assert(composer.visible_choices && !composer.choices && !compose_select(0));
    compose_page(1);assert(composer.page==1);
    search(&current,&result);apply_result(&result);
    assert(composer.page==0 && composer.choices && composer.visible_choices==composer.choices);
    compose_render(after[0],after[1],NULL,0);
    assert(memcmp(before[0]+INLINE_LINE_BYTES,after[0]+INLINE_LINE_BYTES,band));
    assert(compose_select(0) && !composer.visible_choices && !composer.choices);
    assert(!prepare_search(&first));
    assert(compose_insert("か",false) && prepare_search(&first));
    search(&first,&result);apply_result(&result);
    assert(composer.choices && compose_insert("。な",false) && prepare_search(&current));
    assert(!composer.visible_choices && !composer.choices);
    compose_clear();search(&current,&result);apply_result(&result);
    assert(!composer.visible_choices && !composer.choices);
    free(dict);
    puts("PASS: candidate pixels held across delayed searches, stale taps and late replies ignored, new reading clears");
}
