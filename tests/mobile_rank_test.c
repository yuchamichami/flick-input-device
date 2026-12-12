#include "../main/composer.h"
#include "../main/mobile_predictions.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint32_t device_link_field(void) { return 23; }
static char sent[DEVICE_TEXT_MAX+1];
static unsigned sends;
bool device_link_enqueue(uint32_t field,const char *text)
{
    assert(field==23); strcpy(sent,text); ++sends; return true;
}

static uint8_t *image(const char *path,size_t *size)
{
    FILE *f=fopen(path,"rb"); assert(f && !fseek(f,0,SEEK_END));
    *size=(size_t)ftell(f);
    rewind(f); uint8_t *p=malloc(*size);
    assert(p && fread(p,1,*size,f)==*size);
    fclose(f); return p;
}
static unsigned lookup(const char *word)
{
    for (unsigned i=0;i<composer.choices;++i)
        if (!strcmp(composer.words[i],word)) return i;
    return composer.choices;
}
static void choose(const char *word)
{
    unsigned i=lookup(word);assert(i<composer.choices);
    assert(compose_select_index(i));
}
static void type(const char *reading)
{
    assert(compose_insert(reading,false));
    compose_candidates();
}

// In both bit planes, the choices band contains just one line.
static void check_choice_band(void)
{
    uint8_t planes[2][CANDIDATE_STRIP_BYTES];
    compose_render(planes[0],planes[1],NULL,0);
    unsigned ink=0;
    for (unsigned plane=0;plane<2;++plane) {
        for (int y=CANDIDATE_CONTEXT_HEIGHT;y<CANDIDATE_STRIP_HEIGHT;++y) {
            for (int byte=0;byte<CANDIDATE_STRIP_WIDTH/8;++byte) {
                uint8_t b=planes[plane][y*(CANDIDATE_STRIP_WIDTH/8)+byte];
                if (y>=57 && y<85) ink+=!!b;
                else assert(!b);
            }
        }
    }
    assert(ink);
}
static void check_long_candidate(void)
{
    const char *reading="これでかなりよさそう";
    char step[4]={0};
    for (size_t i=0;reading[i];i+=3) {
        memcpy(step,reading+i,3);type(step);
        assert(strlen(composer.text)==i+3 && !memcmp(composer.text,reading,i+3));
    }
    assert(!strcmp(composer.words[0],reading) && compose_current_page().columns<=2);
    unsigned seen=0;
    do {
        choice_page_t page=compose_current_page();
        assert(page.first==seen && page.columns>=1 && page.columns<=8);
        check_choice_band();
        seen+=page.columns;
        compose_page(1);
    } while (composer.page);
    assert(seen==composer.choices);
    assert(compose_select(0) && !strcmp(composer.text,reading));
    assert(compose_commit(false) && sends==1 && !strcmp(sent,reading));
    // A candidate wider than the panel is elided in the label, delivered in full.
    const char *long_word="abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyz";
    type(long_word);
    assert(compose_current_page().columns==1 && !compose_select(1));
    check_choice_band();
    assert(compose_select(0));
    assert(!strcmp(composer.text,"ABCDEFGHIJKLMNOPQRSTUVWXYZABCDEFGHIJKLMNOPQRSTUVWXYZ"));
    compose_clear();
}

static void check_edits_against_cold(const uint8_t *pack,size_t size)
{
    // Includes a word crossing the preserved prefix, replacement, deletion and
    // growing beyond the 24-kana maximum dictionary span.
    const char *edits[]={"きょう","きょうは","きょうはが","きょうはがっこうにいく",
        "きょうはがっこうにいった","きょうはがっこうに","きょうはかっこう",
        "おせわになっております","おせわになっておりました",
        "こんにちはきょうはがっこうにいってからともだちにあいます",
        "こんにちはきょうはがっこうにいってからともだちにあいました"};
    char warm[PHRASE_CHOICES][DEVICE_TEXT_MAX+1],cold[PHRASE_CHOICES][DEVICE_TEXT_MAX+1];
    for (unsigned i=0;i<sizeof(edits)/sizeof(edits[0]);++i) {
        unsigned n=phrase_candidates(edits[i],warm);
        assert(phrase_open(pack,size)); // Drop every cached path.
        assert(n && n==phrase_candidates(edits[i],cold));
        for (unsigned j=0;j<n;++j) assert(!strcmp(warm[j],cold[j]));
    }
}

int main(void)
{
    size_t size,phrase_size;
    uint8_t *dict=image("build/device-dictionary.bin",&size); assert(device_dict_open(dict,size));
    uint8_t *extra=image("main/homophones.z",&size); assert(device_homophones_open(extra,size));
    uint8_t *pack=image("build/phrase-pack.bin",&phrase_size);assert(phrase_open(pack,phrase_size));
    uint8_t *mobile=image("build/mobile-predictions.bin",&size);
    assert(!mobile_open(mobile,size-1));mobile[24]^=1;assert(!mobile_open(mobile,size));
    mobile[24]^=1;assert(mobile_open(mobile,size));
    check_edits_against_cold(pack,phrase_size);
    check_long_candidate();
    // Form compounds from dictionary paths across the existing prefix as typing advances.
    type("ふりっく"); type("にゅう"); type("りょく");
    assert(lookup("フリック入力")==0);
    choose("フリック入力");
    assert(compose_commit(false) && !strcmp(sent,"フリック入力"));
    type("ふりっくそうさ");assert(lookup("フリック操作")==0);compose_clear();
    type("ふりっくにゅうりょくする");assert(lookup("フリック入力する")==0);compose_clear();
    type("きょうは"); assert(lookup("今日は")==0);
    compose_clear(); type("よろしくお");assert(lookup("よろしくお願いします")<3);
    compose_clear(); type("おせわになっております");assert(lookup("お世話になっております")==0);
    compose_clear(); type("あしたもよろしくお");assert(lookup("明日もよろしくお願いします")<3);
    choose("明日もよろしくお願いします");assert(!strcmp(composer.text,"明日もよろしくお願いします"));
    compose_clear(); type("きょうはがっこうにいく");assert(lookup("今日は学校に行く")==0);
    assert(lookup("今日は学校にいくらですか") == composer.choices);
    compose_clear(); type("はじめ");choose("初め");type("ま");
    assert(lookup("まして")<3); choose("まして");assert(!strcmp(composer.text,"初めまして"));
    compose_enable_learning();compose_clear(); type("きょう");
    choose("共");compose_clear();type("きょう");assert(lookup("共")==0);
    assert(lookup("きょう")<composer.choices && lookup("キョウ")<composer.choices);
    compose_clear(); type("きょうは");assert(lookup("今日は")==0);
    free(mobile);free(pack);free(extra);free(dict);
    puts("PASS: on-device predictions, contextual suffix selection, session learning, literals, incremental vs cold");
}
