"""Build the 720px UI as shared RLE rows and a small set of grayscale glyphs."""
from argparse import ArgumentParser
from functools import lru_cache
from pathlib import Path
import struct
import re
import subprocess
import tempfile

from PIL import Image, ImageDraw, ImageFont
from ui_font import FONT

ROOT = Path(__file__).resolve().parents[1]
def read_layout():
    # Ask the native compiler for the same derived dimensions used by touch and LCD.
    header = (ROOT/'main/ui_layout.h').read_text()
    names = re.findall(r'\bUI_(\w+)\s*=', header.split('};', 1)[0])
    lines = [f'printf("%d\\n", UI_{name});' for name in names]
    program = '#include <stdio.h>\n#include "ui_layout.h"\nint main(void){\n' + '\n'.join(lines) + '\n}\n'
    build = ROOT/'build'
    build.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=build) as work:
        exe = Path(work)/'layout'
        subprocess.run(['cc', '-std=c11', '-I', str(ROOT/'main'), '-x', 'c', '-', '-o', str(exe)],
                       input=program, text=True, check=True)
        values = subprocess.check_output([exe], text=True).splitlines()
    return dict(zip(names, map(int, values), strict=True))


LAYOUT = read_layout()
SIZE, SCALE = LAYOUT['SIZE'], 3
# Average only the samples inside each output pixel to avoid light rings at edges.
EDGE_FILTER = Image.Resampling.BOX
BG, FIELD, BOARD, KEY, PAD, ACTIVE, WHITE, SOFT = 17, 33, 26, 62, 40, 214, 244, 183
KANA = '→ あ か さ 削除 ↶ た な は 空白 ABC ま や ら 改行 123 小゛゜ わ 、。?!'.split()
ENGLISH = ('→', '@#/&_', 'ABC', 'DEF', '削除',
           '↶', 'GHI', 'JKL', 'MNO', '空白',
           '☆123', 'PQRS', 'TUV', 'WXYZ', '改行',
           'かな', 'a/A', '’”()', '.,?!', '')
DIGITS = ('← 1 2 3 削除 → 4 5 6 空白 ABC 7 8 9 改行 かな − 0 . /').split()
UP = dict(zip('1234567890−./', '!@#$%&+*()_:?'))


@lru_cache(maxsize=None)
def font(size):
    return ImageFont.truetype(str(FONT), size)


def text(draw, xy, value, size, color):
    face = font(size)
    box = draw.textbbox((0, 0), value, font=face)
    x = round(xy[0] - (box[2] + box[0]) / 2)
    y = round(xy[1] - (box[3] + box[1]) / 2)
    draw.text((x, y), value, font=face, fill=color)


def page(mode, shift=False, dragging=False, layout=None):
    im = Image.new('L', (SIZE*SCALE, SIZE*SCALE), BG)
    d = ImageDraw.Draw(im)

    def box(bounds, radius, fill=None, outline=None, width=1):
        return d.rounded_rectangle(tuple(i*SCALE for i in bounds), radius=radius*SCALE,
                                   fill=fill, outline=outline, width=width*SCALE)

    def line(points, width=3, ink=WHITE):
        d.line([(int(x*SCALE), int(y*SCALE)) for x, y in points], fill=ink,
               width=round(width*SCALE), joint='curve')

    def label(x, y, value, size, ink=WHITE):
        text(d, (x*SCALE,y*SCALE), value, size*SCALE, ink)

    def cursor(x, y, direction):
        tip = x + direction*21
        line([(x-21,y),(x+21,y)])
        line([(tip-direction*10,y-10),(tip,y),(tip-direction*10,y+10)])

    def delete(x,y):
        line([(x-12,y-14),(x+21,y-14),(x+24,y-11),(x+24,y+11),
              (x+21,y+14),(x-12,y+14),(x-26,y),(x-12,y-14)],3)
        line([(x-5,y-6),(x+7,y+6)],3)
        line([(x+7,y-6),(x-5,y+6)],3)

    def enter(x, y):
        line([(x+19,y-16),(x+19,y+7),(x+16,y+10),(x-20,y+10)])
        line([(x-9,y-1),(x-20,y+10),(x-9,y+21)])

    status_cy = LAYOUT['STATUS_CY']
    edge, right, gap = (LAYOUT[k] for k in ('MARGIN','RIGHT','GAP'))
    if mode == 2 and layout:
        width = LAYOUT['LAYOUT_OPTION_W']
        for i, option in enumerate(('JIS', 'US')):
            left = edge + i*(width+gap)
            box((left,edge,left+width-1,LAYOUT['STATUS_H']-1),12,KEY if option==layout else FIELD)
            label(left+width//2,status_cy,option,21,WHITE if option==layout else SOFT)
    if mode == 3:
        gap = LAYOUT['PAD_GAP']
        top, bottom = LAYOUT['STATUS_H']+gap, LAYOUT['PAD_BUTTON_TOP']-gap//2
        left, width = LAYOUT['PAD_LEFT'], LAYOUT['PAD_RIGHT']-LAYOUT['PAD_LEFT']
        box((edge,top,right-1,bottom-1),16,PAD)
        cy = (top+bottom)//2
        label(360,cy-16,'指でポインターを移動',25,WHITE)
        label(360,cy+22,'タップでクリック',20,SOFT)
        for n, name in enumerate(('左クリック', 'ドラッグ中' if dragging else 'ドラッグ', '右クリック')):
            x=left+n*width//3
            end=left+(n+1)*width//3
            active=n==1 and dragging
            box((x+gap//2,bottom+gap,end-gap//2-1,right-1),13,ACTIVE if active else KEY)
            label((x+end)//2,(bottom+gap+right)//2,name,24,BG if active else WHITE)
        return im.resize((SIZE,SIZE),EDGE_FILTER)

    editor_y = LAYOUT['CANDIDATE_Y']
    editor_bottom = editor_y + LAYOUT['CONTEXT_H']
    box((edge,editor_y,right-1,editor_bottom-1),24,FIELD)
    # Keep the single prediction row as wide as the editor.
    box((edge,LAYOUT['CHOICES_Y'],right-1,LAYOUT['CANDIDATE_HIT_BOTTOM']-1),16,BOARD)
    edges = [LAYOUT['KEY_LEFT'] + col*LAYOUT['KEY_W'] for col in range(6)]
    inset = LAYOUT['KEY_INSET']
    for n, name in enumerate((KANA, ENGLISH, DIGITS)[mode]):
        if not name:
            continue
        col, row = n%5, n//5
        x, right = edges[col], edges[col+1]
        y = LAYOUT['KEY_TOP'] + row*LAYOUT['ROW_H']
        height = LAYOUT['ROW_H'] * (2 if mode in (0,1) and n == 14 else 1)
        cx, cy = (x+right)//2, y + height//2
        bounds = (x+inset, y+inset, right-inset-1, y+height-inset-1)
        box(bounds,13,KEY)
        if mode in (0,1) and n == 0:
            cursor(cx,cy,1)
        elif mode in (0,1) and n == 5:
            bounds = tuple(i*SCALE for i in (cx-15,cy-14,cx+15,cy+16))
            d.arc(bounds,270,530,fill=WHITE,width=3*SCALE)
            line([(cx+6,cy-21),(cx-2,cy-14),(cx+6,cy-7)],3)
        elif n in (0,5):
            cursor(cx,cy,-1 if n==0 else 1)
        elif n==4:
            delete(cx,cy)
        elif n==14:
            enter(cx,cy-2)
        elif mode==2 and name in UP:
            label(cx,cy-21,UP[name],17,SOFT)
            label(cx,cy+10,name,39)
        elif mode==0 and n==16:
            label(cx-18,cy,'小',28,WHITE)
            for dx in (2,9):
                line([(cx+dx,cy-6),(cx+dx+4,cy-1)],2,SOFT)
            d.ellipse(tuple(i*SCALE for i in (cx+21,cy-7,cx+29,cy+1)),outline=SOFT,width=2*SCALE)
        else:
            size = (44 if mode==0 and n in (1,2,3,6,7,8,11,12,13,17) else
                    39 if len(name)==1 else 26 if name in ('空白','改行') else
                    29 if mode==1 and n in (2,3,6,7,8,11,12,13) else 24 if len(name)>=4 else 27)
            label(cx,cy,name,size)
        if mode==1 and n==16 and shift:
            box((cx-19,cy+24,cx+19,cy+27),2,WHITE)
    return im.resize((SIZE,SIZE),EDGE_FILTER)


def battery_icon(percent):
    width, height = LAYOUT['BATTERY_W'], 30
    icon = Image.new('L', (width*SCALE, height*SCALE), BG)
    d = ImageDraw.Draw(icon)
    body = (0, SCALE, (width-6)*SCALE-1, (height-1)*SCALE-1)
    d.rounded_rectangle(body, radius=8*SCALE, fill=145)
    if percent > 0:
        filled = icon.copy()
        ImageDraw.Draw(filled).rounded_rectangle(body, radius=8*SCALE, fill=WHITE)
        end = round((width-6)*SCALE*percent/100)
        icon.paste(filled.crop((0,0,end,height*SCALE)), (0,0))
    d.rounded_rectangle(((width-4)*SCALE,10*SCALE,(width-1)*SCALE,20*SCALE),radius=SCALE,fill=SOFT)
    value = f'{percent}%' if percent >= 0 else '−'
    face = font(24*SCALE)
    left,top,right,bottom = d.textbbox((0,0),value,font=face,stroke_width=1)
    # Keep a four-pixel inset at either end, including the widest label, 100%.
    max_width = (width-6-8)*SCALE
    if right-left > max_width:
        face = font(24*SCALE * max_width // (right-left))
        left,top,right,bottom = d.textbbox((0,0),value,font=face,stroke_width=1)
    xy = (((width-6)*SCALE-left-right)//2, (height*SCALE-top-bottom)//2)
    d.text(xy,value,font=face,fill=BG,stroke_width=1,stroke_fill=BG)
    return icon.resize((width,height),EDGE_FILTER)


def pack(data):
    """PackBits variant. High bit is run/literal; seven low bits store count-1."""
    out = bytearray()
    i = 0
    while i < len(data):
        end = i + 1
        while end < min(i+128, len(data)) and data[end] == data[i]:
            end += 1
        if end-i >= 3:
            out.extend((128+end-i-1, data[i]))
            i = end
        else:
            start = i
            i += 1
            while i < min(start+128, len(data)):
                if data[i:i+3] == bytes((data[i],))*3:
                    break
                i += 1
            out.append(i-start-1)
            out.extend(data[start:i])
    return bytes(out)


def mask(value, size):
    base = Image.new('L', (200, 96))
    text(ImageDraw.Draw(base), (100,48), value, size, 255)
    return base.crop(base.getbbox())


def unpack(blob, offset, size):
    out = bytearray()
    while len(out) < size:
        op = blob[offset]; offset += 1
        count = (op & 127) + 1
        if op & 128:
            out.extend((blob[offset],)*count); offset += 1
        else:
            out.extend(blob[offset:offset+count]); offset += count
    assert len(out) == size
    return out


def build(preview):
    pages = [page(0), page(1), page(1, shift=True), page(2), page(2, layout="JIS"), page(2, layout="US"), page(3), page(3, dragging=True)]
    # UTF-8 UI messages come from the input engine. Only single-glyph kana and ASCII
    # hints are needed, plus the connection-state badges in the active tab.
    alphabet = ''.join(chr(v) for v in range(0x3041, 0x3097)) + '、。？！・ー' + ''.join(chr(v) for v in range(33,127))
    glyphs = {ord(c): mask(c, 40) for c in sorted(set(alphabet))}
    for i,name in enumerate(('未接続', 'USB', 'BLE', '接続待ち')):
        ink = mask(name,18)
        badge = Image.new('L',(LAYOUT['ROUTE_W'],ink.height))
        badge.paste(ink,(badge.width-ink.width,0))
        glyphs[0x110000+i] = badge
    glyphs.update({0x110004: mask('小゛゜', 28)})
    glyphs.update({0x120000 + ord(c): mask(c, 28) for c in sorted(set(alphabet))})
    glyphs.update({0x130000+i: mask(name,18 if i<4 or i==7 else 26)
                   for i,name in enumerate(('未送信','送信待ち','確定','戻す','送信','検索','›'), start=2)})
    for i,label in enumerate(('受信アプリを確認','PCの入力欄を選択','↑ で本文を反映','入力先が変わりました'),start=10):
        ink = mask(label,18)
        assert ink.width < 200
        badge = Image.new('L',(200,ink.height))
        badge.paste(ink,(0,0))
        glyphs[0x130000+i] = badge
    diameter = LAYOUT['SEND_SIZE']
    side = 50*SCALE
    send = Image.new('L', (side,side))
    pen = ImageDraw.Draw(send)
    pen.ellipse((0,0,side-1,side-1), fill=255)
    # A single mask keeps the arrow and its round caps dark in both press states.
    points = [(16,24),(25,15),(34,24),(25,15),(25,36)]
    stroke = 3*SCALE
    pen.line([(x*SCALE,y*SCALE) for x,y in points], fill=0, width=stroke)
    for x,y in points:
        r=stroke//2
        pen.ellipse((x*SCALE-r,y*SCALE-r,x*SCALE+r,y*SCALE+r), fill=0)
    # Both sending and recovering a draft repaint the same footprint in one pass.
    send_face = send.resize((diameter,diameter),EDGE_FILTER)
    restore = glyphs[0x130005]
    restore.thumbnail((diameter,diameter),EDGE_FILTER)
    size = (diameter,diameter)
    for code,icon in ((0x130005,restore),(0x130009,send_face)):
        surface = Image.new('L',size)
        surface.paste(icon,(size[0]//2-icon.width//2,size[1]//2-icon.height//2))
        glyphs[code] = surface
    bolt = Image.new('L',(15*SCALE,22*SCALE))
    ImageDraw.Draw(bolt).polygon([(x*SCALE,y*SCALE) for x,y in
        ((9,0),(1,12),(6,12),(4,21),(14,8),(8,8))],fill=255)
    glyphs[0x110005] = bolt.resize((15,22),EDGE_FILTER)
    glyphs[0x110010] = battery_icon(-1)
    glyphs.update({0x110011+i: battery_icon(i*5) for i in range(21)})
    glyph_records = sorted(glyphs.items())
    base = 8 + len(pages)*SIZE*4 + len(glyphs)*12
    body = bytearray()
    positions = {}

    def store_pixels(data):
        if data not in positions:
            positions[data] = base + len(body)
            body.extend(pack(data))
        return positions[data]

    indices = bytearray()
    for im in pages:
        pixels = im.tobytes()
        for y in range(SIZE):
            indices.extend(struct.pack('<I', store_pixels(pixels[y*SIZE:(y+1)*SIZE])))
    sprites = bytearray()
    for code, im in glyph_records:
        sprites.extend(struct.pack('<IHHI', code, *im.size, store_pixels(im.tobytes())))
    blob = struct.pack('<4sHH', b'FKU1', len(pages), len(glyphs)) + indices + sprites + body
    # Verify every emitted row and glyph, including shared offsets, before writing.
    for data, offset in positions.items():
        assert unpack(blob, offset, len(data)) == data
    (ROOT/'main/keyboard.rle').write_bytes(blob)
    if preview:
        import sys
        subprocess.run([sys.executable, str(ROOT/'tests/display_candidates_test.py'),
                        '--preview', str(preview.resolve())], check=True)
    print(f'{len(blob):,} bytes, {len(positions):,} unique rows/sprites')


if __name__ == '__main__':
    parser = ArgumentParser(description=__doc__)
    parser.add_argument('--preview', type=Path, help='optional PNGs showing the BLE state')
    args = parser.parse_args()
    build(args.preview)
