#!/usr/bin/env python3
"""The Project Dodo emblem, drawn from the numbers below, and every icon made of it.

A dodo on a dark green tile, an original drawing from what the real bird looked like: a round body, a big hooked beak, a
tiny wing, curly tail feathers and strong legs. No other picture is behind it. The menus draw the same shapes
(theme_emblem, runtime/src/ui/theme.cpp), from runtime/src/ui/emblem.inc, which this writes.

Writes assets/acnhrecomp.png (Linux, Discord Rich Presence), .ico (Windows, assets/acnhrecomp.rc), .icns (macOS,
ACNHRecomp.app), assets/logo.svg and logo-dark.svg (README.md), runtime/src/app_icon_rgba.inc (the windows' icon,
app_icon.cpp), runtime/src/ui/emblem.inc and android/res/mipmap-*/ic_launcher*.png.
The logo's name (tools/emblem_name.txt) is Noto Sans Bold (SIL Open Font License 1.1), as outlines at 170 px: "Project"
from (500, 225) on the first line, "Dodo" from (500, 405) on the second. Other words need another viewBox in logo().
Needs Pillow."""
import io
import os
import re
import struct

from PIL import Image, ImageDraw

TILE, CORAL, DEEP = (20, 69, 61), (255, 122, 92), (217, 87, 59)
CREAM, SHADE, RUST = (255, 243, 220), (235, 207, 159), (201, 74, 46)
# Back to front, on a 1024 px tile before FIT. fill: a closed path; line: a path this wide, with round ends; dot: a
# circle, as centre and radius.
SHAPES = (
    ('line', CORAL, 'M410 770L410 880', 38),
    ('line', CORAL, 'M372 884L480 884', 38),
    ('line', CORAL, 'M590 770L590 880', 38),
    ('line', CORAL, 'M552 884L660 884', 38),
    ('fill', SHADE, 'M330 640C210 650 140 590 150 512C156 462 214 446 236 486C246 506 232 526 216 522'
                    'C226 566 280 570 340 560Z', 0),
    ('fill', SHADE, 'M300 560C226 520 206 430 252 376C286 338 344 358 340 402C337 424 316 432 304 420'
                    'C282 450 300 490 350 520Z', 0),
    ('fill', CREAM, 'M262 590C270 470 380 420 480 432C545 440 562 400 552 330C540 235 600 160 690 168'
                    'C762 174 800 230 786 300C774 358 722 372 716 438C712 500 752 540 746 630'
                    'C738 750 630 806 500 806C350 806 254 720 262 590Z', 0),
    ('fill', SHADE, 'M392 566C466 520 588 536 622 604C632 634 606 654 576 646C576 678 540 696 510 680'
                    'C500 708 462 712 440 688C404 660 388 616 392 566Z', 0),
    ('fill', CORAL, 'M706 218C792 190 888 226 902 318C908 362 892 398 866 412C868 372 846 350 806 350'
                    'C764 352 728 344 712 316C700 290 698 246 706 218Z', 0),
    ('line', DEEP, 'M724 302C772 312 820 298 858 316', 13),
    ('dot', TILE, 'M640 262', 27),
    ('dot', CREAM, 'M649 253', 9),
)
FIT = 1.04, 525, 535  # scale, and the point that goes to the tile's centre


def points(path, steps):
    """The path's points on the 16 unit grid (the tile is 1 to 15), each curve in `steps` lines."""
    out = []
    for op, args in re.findall('([MLC])([^MLCZ]*)', path):
        n = [float(v) for v in args.split()]
        if op != 'C':
            out.append((n[0], n[1]))
            continue
        for x1, y1, x2, y2, x3, y3 in zip(*[iter(n)] * 6):
            x0, y0 = out[-1]
            for k in range(1, steps + 1):
                t, s = k / steps, 1 - k / steps
                out.append((s ** 3 * x0 + 3 * s * s * t * x1 + 3 * s * t * t * x2 + t ** 3 * x3,
                            s ** 3 * y0 + 3 * s * s * t * y1 + 3 * s * t * t * y2 + t ** 3 * y3))
    if path.endswith('Z') and out[0] == out[-1]:
        out.pop()
    k, cx, cy = FIT
    return [(8 + (x - cx) * k * 14 / 1024, 8 + (y - cy) * k * 14 / 1024) for x, y in out]


def draw(size, circle=False):
    """The emblem, size px square: the tile with round corners, or a disc (Android's round icon). Drawn large and
    reduced by a box filter."""
    n = size * (16 if size < 256 else 8)
    u = n / 16
    im = Image.new('RGBA', (n, n), TILE + (0,))
    d = ImageDraw.Draw(im)
    if circle:
        d.ellipse((u, u, 15 * u - 1, 15 * u - 1), fill=TILE + (255,))
    else:
        d.rounded_rectangle((u, u, 15 * u - 1, 15 * u - 1), radius=3 * u, fill=TILE + (255,))
    for kind, color, path, width in SHAPES:
        p = [(x * u, y * u) for x, y in points(path, 32)]
        r = width * FIT[0] * 14 / 1024 * u / (1 if kind == 'dot' else 2)
        if kind == 'fill':
            d.polygon(p, fill=color + (255,))
            continue
        if kind == 'line':
            d.line(p, fill=color + (255,), width=round(2 * r))
        for x, y in p:  # a line's ends and joints are round
            d.ellipse((x - r, y - r, x + r, y + r), fill=color + (255,))
    return im.resize((size, size), Image.BOX)


def svg_shapes():
    """The bird, on a 1024 px tile."""
    out = []
    for kind, color, path, width in SHAPES:
        c = '#%02X%02X%02X' % color
        if kind == 'fill':
            out.append(f'<path fill="{c}" d="{path}"/>')
        elif kind == 'line':
            out.append(f'<path fill="none" stroke="{c}" stroke-width="{width}" stroke-linecap="round" d="{path}"/>')
        else:
            x, y = path[1:].split()
            out.append(f'<circle cx="{x}" cy="{y}" r="{width}" fill="{c}"/>')
    k, cx, cy = FIT
    return f'<g transform="translate(512 512) scale({k}) translate({-cx} {-cy})">{"".join(out)}</g>'


def logo(project, dodo):
    """The tile and the name, in these colours."""
    with open('tools/emblem_name.txt') as f:
        names = f.read().split('\n')
    words = ''.join('<path fill="#%02X%02X%02X" d="%s"/>' % (*c, d) for c, d in ((project, names[0]), (dodo, names[1])))
    return ('<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1143 480" role="img" aria-label="Project Dodo">'
            '<title>Project Dodo</title><g transform="translate(40 40) scale(.39)">'
            '<rect width="1024" height="1024" rx="228" fill="#%02X%02X%02X"/>' % TILE + svg_shapes() + '</g>' + words +
            '</svg>\n')


def emblem_inc():
    """The shapes for theme_emblem, in the 16 unit grid."""
    pts, shapes = [], []
    for kind, color, path, width in SHAPES:
        p = points(path, 10)
        if kind == 'fill' and sum(a[0] * b[1] - b[0] * a[1] for a, b in zip(p, p[1:] + p[:1])) < 0:
            p.reverse()  # clockwise on the screen, for ImGui's smooth edges
        w = width * FIT[0] * 14 / 1024
        shapes.append("    {'%s', IM_COL32(%d, %d, %d, 255), %.4ff, %d, %d},  // %s\n" %
                      (kind[0], *color, w, len(pts), len(p), path[:12]))
        pts += p
    text = ('// The emblem (tools/make_emblem.py), on a grid of 16 units: f: a filled shape; l: a line this wide, with\n'
            '// round ends; d: a circle of this radius.\n'
            'constexpr ImU32 kEmblemTile = IM_COL32(%d, %d, %d, 255);\n'
            'constexpr float kEmblemPoints[][2] = {\n' % TILE)
    for i in range(0, len(pts), 8):
        text += '    ' + ' '.join('{%.3ff, %.3ff},' % p for p in pts[i:i + 8]) + '\n'
    return (text + '};\nconstexpr struct {\n    char kind;\n    ImU32 color;\n    float width;\n'
            '    int first, count;\n} kEmblemShapes[] = {\n' + ''.join(shapes) + '};\n')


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
    for name, colors in (('logo', (TILE, RUST)), ('logo-dark', (CREAM, CORAL))):
        with open(f'assets/{name}.svg', 'w') as f:
            f.write(logo(*colors))
    with open('runtime/src/ui/emblem.inc', 'w') as f:
        f.write(emblem_inc())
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
