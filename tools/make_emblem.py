#!/usr/bin/env python3
"""Every icon of Project Dodo, from its artwork: artwork/iconRounded.png, and artwork/iconCircular.png for Android's
round icon.

Writes assets/acnhrecomp.png (Linux, README.md), .ico (Windows, assets/acnhrecomp.rc), .icns (macOS, ACNHRecomp.app),
runtime/src/app_icon_rgba.inc (the windows' icon, app_icon.cpp) and android/res/mipmap-*/ic_launcher*.png.
Needs Pillow."""
import io
import os
import struct

from PIL import Image


def draw(size, circle=False):
    """The icon, size px square: the rounded one, or the round one (Android's round icon). The artwork is a pixel or
    two off square, so it is centred on a transparent square first."""
    im = Image.open('artwork/iconCircular.png' if circle else 'artwork/iconRounded.png').convert('RGBA')
    side = max(im.size)
    sq = Image.new('RGBA', (side, side))
    sq.paste(im, ((side - im.width) // 2, (side - im.height) // 2))
    return sq.resize((size, size), Image.LANCZOS)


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
        f.write('// 128x128 RGBA: the icon (tools/make_emblem.py)\n')
        for i in range(0, len(px), 32):
            f.write(','.join(str(b) for b in px[i:i + 32]) + ',\n')
    for name, size in (('mdpi', 48), ('hdpi', 72), ('xhdpi', 96), ('xxhdpi', 144), ('xxxhdpi', 192)):
        folder = f'android/res/mipmap-{name}'
        os.makedirs(folder, exist_ok=True)
        draw(size).save(f'{folder}/ic_launcher.png', optimize=True)
        draw(size, circle=True).save(f'{folder}/ic_launcher_round.png', optimize=True)


if __name__ == '__main__':
    main()
