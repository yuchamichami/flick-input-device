"""Exercise the candidate overlay in the actual C renderer on a 720×720 framebuffer."""
from pathlib import Path
import argparse
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
source = (root / "main/display.c").read_text()
header = (root / "main/display.h").read_text()
# The board's LCD allocation, GPIO and IRQs are replaced by the host framebuffer.
# Compile the renderer verbatim so that dirty-region/cached overlay bugs are observable.
defines = header[header.index("enum { DISPLAY_CANDIDATE_W"):header.index("unsigned display_frames(")]
palette = source[source.index("enum { BG_GRAY"):source.index("static int page_on_screen")]
renderer = source[source.index("enum { HEADER_BYTES"):]
shim = '''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "flick.h"
#include "composer.h"
#include "candidate_strip.h"
#include "phrase.h"
#include "ui_layout.h"
#define EXT_RAM_BSS_ATTR
#define LCD_HRES 720
#define LCD_VRES 720
static unsigned route;
static bool charging, have_candidates, have_host_choices;
static int battery_percent = -1;
static int page_on_screen = -1;
static uint16_t *fb;
static uint8_t *keyboard_rle;
static bool no_choices;
const char *flick_choice(unsigned i) {
    const char *choices[] = {"か","き","く","け","こ"};
    return no_choices ? "" : choices[i];
}
'''
cases = '''
static void save_frame(const char *folder,const char *name)
{
    char path[1024];
    assert(snprintf(path,sizeof(path),"%s/%s.raw",folder,name)<(int)sizeof(path));
    FILE *file=fopen(path,"wb");
    assert(file && fwrite(fb,sizeof(*fb),720*720,file)==720*720);
    fclose(file);
}
uint32_t device_link_field(void) { return 0; }
bool device_link_enqueue(uint32_t field,const char *text) {(void)field;(void)text;return false;}
static void previews(const char *folder)
{
    flick_view_t view={.mode=FLICK_KANA,.selected=-1};
    initial_page();
    display_set_route(2);display_set_charging(false);display_set_battery_percent(75);
    display_local_state(true,false,false,false,false,LINK_READY);display_ui(&view);
    save_frame(folder,"kana");
    FILE *f=fopen("build/device-dictionary.bin","rb");
    assert(f && !fseek(f,0,SEEK_END));
    size_t len=ftell(f);rewind(f);
    uint8_t *dict=malloc(len);
    assert(dict && fread(dict,1,len,f)==len && device_dict_open(dict,len));fclose(f);
    f=fopen("build/phrase-pack.bin","rb");assert(f && !fseek(f,0,SEEK_END));
    len=ftell(f);rewind(f);uint8_t *pack=malloc(len);
    assert(pack && fread(pack,1,len,f)==len && phrase_open(pack,len));fclose(f);
    assert(compose_insert("きょうはがっこうにいく",false));compose_candidates();assert(composer.choices);
    uint8_t strip[DISPLAY_CANDIDATE_BYTES],low[DISPLAY_CANDIDATE_BYTES];compose_render(strip,low,NULL,0);
    assert(memcmp(strip,low,sizeof strip));
    display_local_state(true,true,false,false,false,LINK_READY);display_local_candidates(strip,low,true);
    view.confirm_reading=compose_has_reading();display_ui(&view);
    save_frame(folder,"kana_candidates_example");
    display_local_state(true,true,false,false,false,LINK_NO_RECEIVER);
    save_frame(folder,"receiver_help");
    display_local_state(true,true,false,false,false,LINK_READY);
    compose_clear();assert(compose_insert("こうしょう",false));compose_candidates();
    assert(compose_current_page().columns>=4);
    compose_render(strip,low,NULL,0);display_local_candidates(strip,low,true);
    save_frame(folder,"kana_short_candidates");
    view.confirm_reading=false;
    display_set_candidates(NULL,false);display_local_state(true,false,false,false,false,LINK_READY);
    view.mode=FLICK_ENGLISH;display_ui(&view);save_frame(folder,"english");
    view.shift=true;display_ui(&view);save_frame(folder,"shift");
    view.mode=FLICK_NUMBERS;display_ui(&view);save_frame(folder,"numbers");
    view.layout_menu=true;view.us_layout=true;display_ui(&view);save_frame(folder,"numbers_us");
    view.layout_menu=false;
    view.mode=FLICK_PAD;display_ui(&view);save_frame(folder,"pad");
    view.drag=true;display_ui(&view);save_frame(folder,"drag");
    free(dict);
}
int main(int argc,char **argv) {
    const size_t size = 720*720*sizeof(uint16_t);
    FILE *f = fopen("main/keyboard.rle","rb");
    assert(f && !fseek(f,0,SEEK_END));
    long len=ftell(f); assert(len>0); rewind(f);
    keyboard_rle=malloc((size_t)len);
    assert(fread(keyboard_rle,1,(size_t)len,f)==(size_t)len);
    fclose(f);
    fb=malloc(size);
    init_palettes();
    for(unsigned v=0;v<256;++v) {
        unsigned color=shades[v], red=color>>11, green=(color>>5)&63, blue=color&31;
        assert(red == blue && green == ((red<<1) | (red>>4)));
        if(v) assert(color >= shades[v-1]);
    }
    uint8_t bits[DISPLAY_CANDIDATE_BYTES]={0};
    bits[0]=0x80; bits[1]=0x01; bits[DISPLAY_CANDIDATE_W/8]=0x10; bits[sizeof(bits)-1]=0x01;
    assert(UI_CANDIDATE_Y-UI_STATUS_H==UI_GAP);
    assert(UI_CHOICES_Y-(UI_CANDIDATE_Y+UI_CONTEXT_H)==UI_GAP);
    assert(UI_KEY_TOP+UI_KEY_INSET-UI_CANDIDATE_HIT_BOTTOM==UI_GAP);
    // Screen pixels recovered from the compact firmware: all five centers and four rows.
    assert(ui_col_edge(0)+UI_KEY_INSET==57 && ui_col_edge(5)-UI_KEY_INSET==663);
    assert(UI_KEY_TOP+UI_KEY_INSET==321 && UI_KEY_BOTTOM-UI_KEY_INSET==675);
    assert(UI_KEY_W==124 && UI_ROW_H==92 && UI_KEY_INSET==7);
    assert(UI_KEY_W-2*UI_KEY_INSET==110 && UI_ROW_H-2*UI_KEY_INSET==78);
    const int first=UI_CANDIDATE_Y*720+UI_CANDIDATE_X;
    const int first_ink=first+strip_screen_row(0)*720;
    flick_view_t view={.mode=FLICK_KANA,.selected=-1};
    initial_page();
    for(int row=0;row<4;++row) {
        int face_y=UI_KEY_TOP+row*UI_ROW_H+UI_KEY_INSET;
        for(int col=0;col<5;++col) {
            if(col==4 && row==3) continue; // Return spans two rows.
            int face_x=ui_col_edge(col)+UI_KEY_INSET;
            int sample_x=face_x+2*UI_GAP, sample_y=face_y+2*UI_GAP;
            assert(fb[face_y*720+sample_x]==shades[KEY_GRAY]);
            assert(fb[sample_y*720+face_x]==shades[KEY_GRAY]);
            for(int n=1;n<=UI_GAP;++n) {
                assert(fb[(face_y-n)*720+sample_x]==shades[BG_GRAY]);
                assert(fb[sample_y*720+face_x-n]==shades[BG_GRAY]);
            }
        }
    }
    int send_x=UI_SEND_CX, send_y=UI_CANDIDATE_Y+UI_CONTEXT_H/2;
    int disk=send_y*720+send_x-15, shaft=send_y*720+send_x;
    assert(fb[disk]==shades[255] && fb[shaft]==shades[FIELD_GRAY]);
    view.send_pressed=true; display_ui(&view);
    assert(fb[disk]==shades[HINT_GRAY] && fb[shaft]==shades[FIELD_GRAY]);
    view.send_pressed=false; display_ui(&view);
    assert(fb[disk]==shades[255]);
    uint16_t normal_send[50][UI_SEND_RIGHT-UI_SEND_LEFT];
    for(int y=0;y<50;++y) memcpy(normal_send[y],fb+(send_y-25+y)*720+UI_SEND_LEFT,sizeof normal_send[y]);
    display_local_state(true,false,true,true,false,LINK_OFFLINE);
    display_local_state(false,false,false,false,false,LINK_OFFLINE);
    uint16_t *before_hint=malloc(size);assert(before_hint);
    display_local_state(true,true,false,false,false,LINK_READY);
    memcpy(before_hint,fb,size);
    device_link_state_t hints[]={LINK_NO_RECEIVER,LINK_NO_TARGET,LINK_MANUAL,LINK_CHANGED};
    for(unsigned k=0;k<4;k++) {
        display_local_state(true,true,false,false,false,hints[k]);
        assert(memcmp(before_hint,fb,UI_STATUS_H*720*2));
        assert(!memcmp(before_hint+UI_STATUS_H*720,fb+UI_STATUS_H*720,size-UI_STATUS_H*720*2));
        display_local_state(true,true,false,false,false,LINK_READY);
        assert(!memcmp(before_hint,fb,size));
    }
    free(before_hint);
    display_local_state(false,false,false,false,false,LINK_OFFLINE);
    for(int y=0;y<50;++y) assert(!memcmp(normal_send[y],fb+(send_y-25+y)*720+UI_SEND_LEFT,sizeof normal_send[y]));
    display_set_route(1);
    display_set_candidates(bits,true);
    for(int row=0;row<DISPLAY_CANDIDATE_H;++row) for(int x=0;x<UI_CANDIDATE_W;++x) {
        int y=strip_screen_row(row);
        bool on=(y==strip_screen_row(0) && (x==0 || x==15)) || (y==strip_screen_row(1) && x==3) ||
                (y==strip_screen_row(DISPLAY_CANDIDATE_H-1) && x==UI_CANDIDATE_W-1);
        assert(fb[first+y*720+x]==shades[on ? TEXT_GRAY : row<CANDIDATE_CONTEXT_HEIGHT ? FIELD_GRAY : BOARD_GRAY]);
    }
    assert(fb[UI_CANDIDATE_Y*720+UI_MARGIN-1]==shades[BG_GRAY]);
    no_choices=true; view.selected=4; display_ui(&view);
    assert(fb[first+strip_screen_row(DISPLAY_CANDIDATE_H-1)*720+UI_CANDIDATE_W-1]==shades[TEXT_GRAY]);
    no_choices=false; view.selected=2;display_ui(&view);
    assert(fb[first_ink]==shades[TEXT_GRAY]); // Context remains visible while choosing a flick.
    // USB held kana must preserve the candidate row through touch down and motion.
    const int bottom=first+strip_screen_row(DISPLAY_CANDIDATE_H-1)*720+UI_CANDIDATE_W-1;
    assert(fb[bottom]==shades[TEXT_GRAY]);
    view.direction=1; display_ui(&view);
    assert(fb[bottom]==shades[TEXT_GRAY]);
    display_set_candidates(bits,false);
    assert(fb[bottom]==shades[BOARD_GRAY]);
    display_set_candidates(bits,true);
    assert(fb[bottom]==shades[TEXT_GRAY]);
    bits[0]=0x40;display_set_candidates(bits,true);
    assert(fb[first_ink+1]==shades[TEXT_GRAY]); // New text reaches the upper row even during a flick.
    view.selected=-1;display_ui(&view);
    assert(fb[first_ink]==shades[FIELD_GRAY] && fb[first_ink+1]==shades[TEXT_GRAY]);
    view.mode=FLICK_ENGLISH;display_ui(&view);display_set_candidates(bits,true);
    assert(have_candidates && fb[first_ink+1]==shades[TEXT_GRAY]);
    int last=first+strip_screen_row(DISPLAY_CANDIDATE_H-1)*720+DISPLAY_CANDIDATE_W-1;
    assert(fb[last]==shades[BOARD_GRAY]); // Candidate row is exclusive to kana.
    view.mode=FLICK_NUMBERS;display_ui(&view);
    assert(fb[first_ink+1]==shades[TEXT_GRAY] && fb[last]==shades[BOARD_GRAY]);
    view.mode=FLICK_KANA;display_ui(&view);
    assert(have_candidates && fb[last]==shades[TEXT_GRAY]);
    display_set_candidates(bits,true);display_set_route(2);
    assert(!have_candidates && fb[first_ink+1]==shades[FIELD_GRAY]);
    display_set_candidates(bits,true);
    view.selected=2; display_ui(&view);
    assert(fb[last]==shades[TEXT_GRAY] && fb[first_ink+1]==shades[TEXT_GRAY]);
    view.selected=-1; display_ui(&view);
    assert(fb[last]==shades[TEXT_GRAY]);
    display_set_candidates(NULL,false);
    assert(!have_candidates && fb[first_ink+1]==shades[FIELD_GRAY]);
    display_set_candidates(bits,true);initial_page();
    assert(!have_candidates && fb[first_ink+1]==shades[FIELD_GRAY]);
    // Local modifier feedback must repaint for a changed editable kana even if
    // the selected cell and the host bitmap stay unchanged.
    view.mode=FLICK_KANA;view.selected=-1;view.pending="か";display_ui(&view);
    rect_t mod;assert(cell_bounds(16,&mod));
    uint16_t before[UI_KEY_W*UI_ROW_H];
    for(int y=0;y<mod.h;y++) memcpy(before+y*mod.w,fb+(mod.y+y)*720+mod.x,mod.w*sizeof(*fb));
    view.pending="が";display_ui(&view);
    bool changed=false;
    for(int y=0;y<mod.h;y++) changed |= !!memcmp(before+y*mod.w,fb+(mod.y+y)*720+mod.x,mod.w*sizeof(*fb));
    assert(changed && editable_glyph==glyph_id("が"));
    view.pending="";display_ui(&view);assert(!editable_glyph);
    rect_t enter;assert(cell_bounds(14,&enter));
    uint16_t idle[48][68];
    int cx=enter.x+enter.w/2-34,cy=enter.y+enter.h/2-24;
    for(int y=0;y<48;y++) memcpy(idle[y],fb+(cy+y)*720+cx,sizeof(idle[y]));
    view.confirm_reading=true; display_ui(&view);
    bool confirm_diff=false;
    for(int y=0;y<48;y++) confirm_diff |= !!memcmp(idle[y],fb+(cy+y)*720+cx,sizeof(idle[y]));
    assert(confirm_diff);
    view.confirm_reading=false; display_ui(&view);
    for(int y=0;y<48;y++) assert(!memcmp(idle[y],fb+(cy+y)*720+cx,sizeof(idle[y])));
    for(int i=0;i<20;++i) {
        rect_t r;
        assert(cell_bounds(i,&r));
        assert(r.w==UI_KEY_W);
        assert(ui_key_cell(r.x,r.y)==(i==19?14:i));
        assert(ui_key_cell(r.x+r.w-1,r.y+r.h-1)==(i==14?19:i));
        paint_cell(i,true); paint_cell(i,false);
    }
    assert(ui_candidate_slot(225,3)==0 && ui_candidate_slot(232,3)==-1 && ui_candidate_slot(238,3)==1 &&
           ui_candidate_slot(433,3)==1 && ui_candidate_slot(440,3)==-1 && ui_candidate_slot(446,3)==2);
    memset(bits,0,sizeof(bits));
    bits[(CANDIDATE_CONTEXT_HEIGHT+27)*(DISPLAY_CANDIDATE_W/8)+13]=1;
    display_set_candidates(bits,true);
    int center=(UI_CHOICES_Y+32)*720+UI_CANDIDATE_X;
    assert(fb[center+90]==shades[BOARD_GRAY] && fb[center+208+90]==shades[BOARD_GRAY]);
    assert(fb[center+206]==shades[BOARD_GRAY]);
    display_set_route(2);display_set_charging(false);
    uint16_t status[28][108];
    int rightmost=0;
    for(int y=0;y<28;++y) {
        const uint16_t *row=fb+(UI_STATUS_CY-14+y)*720;
        for(int x=310;x<410;++x) assert(row[x]==shades[BG_GRAY]);
        memcpy(status[y],row+UI_BATTERY_X-108,sizeof status[y]);
        for(int x=UI_BATTERY_X-108;x<UI_BATTERY_X;++x)
            if(row[x]!=shades[BG_GRAY] && x>rightmost) rightmost=x;
    }
    assert(rightmost>=UI_BATTERY_X-13 && rightmost<=UI_BATTERY_X-7);
    display_set_charging(true);display_set_charging(false);
    for(int y=0;y<28;++y)
        assert(!memcmp(status[y],fb+(UI_STATUS_CY-14+y)*720+UI_BATTERY_X-108,sizeof status[y]));
    display_set_battery_percent(100);
    assert(fb[(UI_STATUS_CY)*720+UI_BATTERY_X+58]==shades[TEXT_GRAY]);
    display_set_battery_percent(5);
    assert(fb[(UI_STATUS_CY)*720+UI_BATTERY_X+58]==shades[145]);
    for(int i=-1;i<=101;++i) { display_set_charging(i%2==0); display_set_battery_percent(i); }
    display_local_state(true,true,false,false,false,LINK_READY);
    uint16_t header[UI_CANDIDATE_H][UI_CANDIDATE_W];
    for(int y=0;y<UI_CANDIDATE_H;++y) memcpy(header[y],fb+first+y*720,sizeof(header[y]));
    view.selected=2; view.direction=0; display_ui(&view);
    view.direction=1; display_ui(&view);
    for(int y=0;y<UI_CANDIDATE_H;++y) assert(!memcmp(header[y],fb+first+y*720,sizeof(header[y])));
    view.selected=-1;
    view.mode=FLICK_PAD; display_ui(&view);
    assert(fb[120*720+UI_MARGIN+24]==shades[PAD_GRAY]);
    assert(fb[120*720+UI_SIZE-UI_MARGIN-24]==fb[120*720+350]); // Single pad reaching the right edge.
    for(int mode=FLICK_KANA;mode<=FLICK_PAD;++mode) {
        view.mode=mode;view.layout_menu=false;display_ui(&view);
        for(int y=0;y<UI_STATUS_H;++y)
            for(int x=0;x<310;++x) assert(fb[y*720+x]==shades[BG_GRAY]);
    }
    if(argc==2) previews(argv[1]);
    free(fb);free(keyboard_rle);
    puts("PASS: 624x104 editor context and candidates, held flick, disconnect, cell geometry, battery %, full-width pad");
}
'''
parser = argparse.ArgumentParser()
parser.add_argument('--preview',type=Path)
args = parser.parse_args()
tempdir = root / "build/host-test"
tempdir.mkdir(parents=True, exist_ok=True)
with tempfile.TemporaryDirectory(dir=tempdir) as work:
    path = Path(work)
    (path / "render.c").write_text(shim + defines + "\nstatic uint8_t candidate_bits[DISPLAY_CANDIDATE_BYTES];\n" + palette + renderer + cases)
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                    "-I", str(root / "main"), str(path / "render.c"), str(root/"main/composer.c"), str(root/"main/device_dict.c"), str(root/"main/phrase.c"), str(root/"main/mobile_predictions.c"), "-lz", "-o", str(path / "render")], check=True)
    subprocess.run([str(path / "render")] + ([str(path)] if args.preview else []), cwd=root, check=True)
    if args.preview:
        from PIL import Image
        from array import array
        args.preview.mkdir(parents=True, exist_ok=True)
        palette = [(((i>>11)&31)*255//31, ((i>>5)&63)*255//63, (i&31)*255//31) for i in range(65536)]
        for raw in path.glob("*.raw"):
            pixels = array("H",raw.read_bytes())
            image = Image.new("RGB",(720,720))
            image.putdata([palette[v] for v in pixels])
            image.save(args.preview / (raw.stem+".png"))
        overview=Image.new("RGB",(1380,1380),(232,232,232))
        for i,name in enumerate(("kana_candidates_example","english","numbers","pad")):
            thumb=Image.open(args.preview/(name+".png")).resize((660,660),Image.Resampling.LANCZOS)
            overview.paste(thumb,(20+(i%2)*680,20+(i//2)*680))
        overview.save(args.preview/"overview.png")
