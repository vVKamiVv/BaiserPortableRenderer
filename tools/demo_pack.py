#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
"""Makes a texture pack for bpr_demo from its own sharper textures.

    bpr_demo <frames> --frames 1 --dump <dump>     the textures as the renderer names them
    bpr_demo --textures <textures>                 NAME_lo.pam and NAME_hi.pam
    python tools/demo_pack.py <dump> <textures> <pack>

Each dumped PNG is matched to the scene texture with the same texels (NAME_lo.pam), and
NAME_hi.pam, eight times larger, is saved into <pack> under the dumped name: a pack in
PPSSPP's format with no textures.ini, its images named by hash. Needs Pillow.
"""
import os
import sys

from PIL import Image


def read_pam(path):
    """An RGBA PAM file as bpr_demo writes it (Pillow reads no PAM)."""
    with open(path, "rb") as f:
        data = f.read()
    head, _, body = data.partition(b"ENDHDR\n")
    fields = dict(line.split(b" ", 1) for line in head.splitlines()[1:] if b" " in line)
    size = (int(fields[b"WIDTH"]), int(fields[b"HEIGHT"]))
    return Image.frombytes("RGBA", size, body[:size[0] * size[1] * 4])


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    dump, textures, pack = sys.argv[1:]
    os.makedirs(pack, exist_ok=True)
    lows = {}
    for name in os.listdir(textures):
        if name.endswith("_lo.pam"):
            lows[name[:-7]] = read_pam(os.path.join(textures, name)).tobytes()
    found = 0
    for png in sorted(os.listdir(dump)):
        if not png.endswith(".png"):
            continue
        texels = Image.open(os.path.join(dump, png)).convert("RGBA").tobytes()
        match = next((k for k, v in lows.items() if v == texels), None)
        if match is None:
            print(f"demo_pack: {png} matches no scene texture, left out")
            continue
        read_pam(os.path.join(textures, match + "_hi.pam")).save(os.path.join(pack, png))
        print(f"demo_pack: {png} <- {match}_hi.pam")
        found += 1
    if not found:
        sys.exit("demo_pack: no dumped texture matched")


if __name__ == "__main__":
    main()
