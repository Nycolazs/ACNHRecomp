#!/bin/bash
# The app's icon for the computers, from android/icon_512.png (tools/make_android_icon.py): assets/acnhrecomp.png
# (Linux), .ico (Windows, assets/acnhrecomp.rc), .icns (macOS, ACNHRecomp.app) and runtime/src/app_icon_rgba.inc
# (the windows' icon, app_icon.cpp).
# Needs Python with Pillow ($PYTHON, python3 by default).
cd "$(dirname "$0")/.." || exit 1
set -e
"${PYTHON:-python3}" - <<'PY'
import io
import struct

from PIL import Image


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


def icns(im):
    """What iconutil makes of 16 to 512 px and their @2x: PNGs, and 16 and 32 px as ARGB (a PNG there is not shown
    as an app's icon)."""
    out = b''
    for kind, size in (('ic04', 16), ('ic05', 32), ('ic11', 32), ('ic12', 64), ('ic07', 128), ('ic13', 256),
                       ('ic08', 256), ('ic14', 512), ('ic09', 512)):
        px = im if size == im.width else im.resize((size, size), Image.LANCZOS)
        if kind in ('ic04', 'ic05'):
            r, g, b, a = (c.tobytes() for c in px.split())
            data = b'ARGB' + b''.join(rle(c) for c in (a, r, g, b))
        else:
            f = io.BytesIO()
            px.save(f, 'PNG', optimize=True)
            data = f.getvalue()
        out += kind.encode() + struct.pack('>I', len(data) + 8) + data
    return b'icns' + struct.pack('>I', len(out) + 8) + out


im = Image.open('android/icon_512.png').convert('RGBA')
im.save('assets/acnhrecomp.png')
im.save('assets/acnhrecomp.ico', sizes=[(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)])
with open('assets/acnhrecomp.icns', 'wb') as f:
    f.write(icns(im))
px = im.resize((128, 128), Image.LANCZOS).tobytes()
with open('runtime/src/app_icon_rgba.inc', 'w') as f:
    f.write('// 128x128 RGBA, from assets/acnhrecomp.png (tools/make_icons.sh)\n')
    for i in range(0, len(px), 32):
        f.write(','.join(str(b) for b in px[i:i + 32]) + ',\n')
PY
ls -la assets runtime/src/app_icon_rgba.inc
