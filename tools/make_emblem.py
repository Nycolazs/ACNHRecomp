#!/usr/bin/env python3
"""The Project Dodo emblem, drawn from the numbers below, and every icon made of it.

Two stepped blocks on a dark tile, each the other turned half way round: the game's code and its recompiled form. Only
rectangles on a grid of 16 units, an original drawing with no other picture behind it. The menus draw the same
rectangles (theme_emblem, runtime/src/ui/theme.cpp): change both together.

Writes assets/acnhrecomp.png (Linux, README.md), .ico (Windows, assets/acnhrecomp.rc), .icns (macOS, ACNHRecomp.app),
runtime/src/app_icon_rgba.inc (the windows' icon, app_icon.cpp) and android/res/mipmap-*/ic_launcher*.png.
Needs Pillow."""
import io
import os
import struct

from PIL import Image, ImageDraw

TILE, FIRST, SECOND = (52, 38, 74), (255, 128, 92), (126, 226, 196)
BLOCK = ((3, 3, 10, 6), (3, 6, 7, 9))  # the first block, x0 y0 x1 y1 in units; the second: turned about (8, 8)


def draw(size, circle=False):
    """The emblem, size px square: the tile with round corners, or a disc with the blocks smaller (Android's round
    icon). Drawn large and reduced by a box filter, so whole units are whole pixels at 16, 32, 48, ... px."""
    n = size * (16 if size < 256 else 8)
    u, k = n / 16, 0.75 if circle else 1.0
    im = Image.new('RGBA', (n, n), TILE + (0,))
    d = ImageDraw.Draw(im)
    if circle:
        d.ellipse((u, u, 15 * u - 1, 15 * u - 1), fill=TILE + (255,))
    else:
        d.rounded_rectangle((u, u, 15 * u - 1, 15 * u - 1), radius=3 * u, fill=TILE + (255,))
    for turn, color in ((1, FIRST), (-1, SECOND)):
        for x0, y0, x1, y1 in BLOCK:
            xs = sorted((8 + turn * k * (x - 8)) * u for x in (x0, x1))
            ys = sorted((8 + turn * k * (y - 8)) * u for y in (y0, y1))
            d.rectangle((xs[0], ys[0], xs[1] - 1, ys[1] - 1), fill=color + (255,))
    return im.resize((size, size), Image.BOX)


def rle(data):
    """The .icns run-length coding: 0-127: n + 1 bytes as they are; 128-255: the next byte n - 125 times."""
    out, lit, i = bytearray(), bytearray(), 0

    def flush():
        for k in range(0, len(lit), 128):
            out.append(len(lit[k:k + 128]) - 1)
            out.extend(lit[k:k + 128])
        lit.clear()

    while i < len(data):
        n = 1
        while i + n < len(data) and n < 130 and data[i + n] == data[i]:
            n += 1
        if n >= 3:
            flush()
            out += bytes((n + 125, data[i]))
        else:
            lit.extend(data[i:i + n])
        i += n
    flush()
    return bytes(out)


def png(im):
    f = io.BytesIO()
    im.save(f, 'PNG', optimize=True)
    return f.getvalue()


def icns():
    """What iconutil makes of 16 to 512 px and their @2x: PNGs, and 16 and 32 px as ARGB (a PNG there is not shown
    as an app's icon)."""
    out = b''
    for kind, size in (('ic04', 16), ('ic05', 32), ('ic11', 32), ('ic12', 64), ('ic07', 128), ('ic13', 256),
                       ('ic08', 256), ('ic14', 512), ('ic09', 512)):
        im = draw(size)
        if kind in ('ic04', 'ic05'):
            r, g, b, a = (c.tobytes() for c in im.split())
            data = b'ARGB' + b''.join(rle(c) for c in (a, r, g, b))
        else:
            data = png(im)
        out += kind.encode() + struct.pack('>I', len(data) + 8) + data
    return b'icns' + struct.pack('>I', len(out) + 8) + out


def main():
    os.chdir(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
    draw(512).save('assets/acnhrecomp.png', optimize=True)
    sizes = [16, 24, 32, 48, 64, 128, 256]
    draw(256).save('assets/acnhrecomp.ico', sizes=[(s, s) for s in sizes], append_images=[draw(s) for s in sizes[:-1]])
    with open('assets/acnhrecomp.icns', 'wb') as f:
        f.write(icns())
    px = draw(128).tobytes()
    with open('runtime/src/app_icon_rgba.inc', 'w') as f:
        f.write('// 128x128 RGBA: the emblem (tools/make_emblem.py)\n')
        for i in range(0, len(px), 32):
            f.write(','.join(str(b) for b in px[i:i + 32]) + ',\n')
    for name, size in (('mdpi', 48), ('hdpi', 72), ('xhdpi', 96), ('xxhdpi', 144), ('xxxhdpi', 192)):
        folder = f'android/res/mipmap-{name}'
        os.makedirs(folder, exist_ok=True)
        draw(size).save(f'{folder}/ic_launcher.png', optimize=True)
        draw(size, circle=True).save(f'{folder}/ic_launcher_round.png', optimize=True)


if __name__ == '__main__':
    main()
