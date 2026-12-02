#!/usr/bin/env python3
"""A picture as one of the game's icon files, for phone.app's icon and ui.texture.

Usage: python modkit/tools/icon.py <picture> <the game's romfs folder> <mod folder> <name>

Writes <mod folder>/romfs/Model/Layout_<name>.Nin_NX_NVN.zs: the game's file of one of its icons, with the picture (made
128x128) as BC3 in place of the ASTC one, whose blocks are as many and as large. Needs Pillow 11.2+ and zstandard.
"""
import io
import os
import struct
import sys

import zstandard
from PIL import Image

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "tools", "maxwell"))
import bntx  # noqa: E402

TEMPLATE = "Layout_NpcIcon_cat23.Nin_NX_NVN.zs"
SIZE, BLOCK, GOBS = 128, 16, 4  # GOBS: the texture's block height
BC3_SRGB = 0x1C06


def blocks_of(picture):
    """The BC3 blocks of a picture, a row after another."""
    made = io.BytesIO()
    picture.convert("RGBA").resize((SIZE, SIZE), Image.LANCZOS).save(made, "DDS", pixel_format="DXT5")
    return made.getvalue()[128:128 + SIZE // 4 * (SIZE // 4) * BLOCK]


def tiled(blocks):
    """As the GPU has them (docs/nvn/TILING.md)."""
    across = SIZE // 4
    out = bytearray(len(blocks))
    for y in range(across):
        for x in range(across):
            byte = x * BLOCK
            at = byte // 64 * GOBS * 512 + y // 8 * 512
            at += (byte % 64 // 32) << 8 | (y % 8 // 2) << 6 | (byte % 32 // 16) << 5 | (y % 2) << 4
            out[at:at + BLOCK] = blocks[(y * across + x) * BLOCK:][:BLOCK]
    return out


def main():
    if len(sys.argv) != 5:
        sys.exit(__doc__)
    picture, romfs, mod, name = sys.argv[1:]
    texture, = bntx.find_textures(os.path.join(romfs, "Model", TEMPLATE))
    if (texture.width, texture.height, texture.levels, texture.block_height_log2) != (SIZE, SIZE, 1, 2):
        sys.exit(f"{TEMPLATE} is not the game's")
    data = bytearray(texture.data)
    data[texture.mip_offsets[0]:texture.mip_offsets[0] + texture.image_size] = tiled(blocks_of(Image.open(picture)))
    struct.pack_into("<I", data, bytes(data).index(b"BRTI") + 0x1C, BC3_SRGB)
    path = os.path.join(mod, "romfs", "Model", f"Layout_{name}.Nin_NX_NVN.zs")
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(zstandard.ZstdCompressor(level=19).compress(bytes(data)))
    print(path)


if __name__ == "__main__":
    main()
