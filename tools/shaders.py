#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
"""Compiles shaders/ge.hlsl and shaders/texels.hlsl into C headers the backend embeds, and
shaders/post.hlsl into the window's (src/post.c).

    python tools/shaders.py dxil  [--dxc PATH]        -> src/shaders/{ge,post}_dxil.h   (Direct3D 12)
    python tools/shaders.py spirv [--glslang PATH]    -> src/shaders/{ge,post}_spirv.h  (Vulkan)
    python tools/shaders.py msl   [--glslang PATH] [--spirv-cross PATH]
                                                      -> src/shaders/{ge,post}_msl.h    (Metal)

DXIL needs DXC (the Windows SDK has dxc.exe); SPIR-V needs glslangValidator
(glslang-tools on Linux; newer glslang releases name it glslang); MSL needs glslang and
SPIRV-Cross's spirv-cross. The headers are committed, so building the library needs none of
them; run this after changing the shader.

    python tools/shaders.py check                     -> exit 1 if a header is older than its sources

Each header records a hash of the sources it was made from, which check (run by CI) compares.
"""
import argparse
import hashlib
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GE = os.path.join(ROOT, "shaders", "ge.hlsl")
TEXELS = os.path.join(ROOT, "shaders", "texels.hlsl")
POST = os.path.join(ROOT, "shaders", "post.hlsl")
OUT = os.path.join(ROOT, "src", "shaders")
STAGES = [("vs", "vs_main", "vs_6_0", "vert", GE), ("ps", "ps_main", "ps_6_0", "frag", GE),
          ("pz", "ps_depth", "ps_6_0", "frag", GE), ("pm", "ps_msaa", "ps_6_0", "frag", GE),
          ("ck", "cs_pack", "cs_6_0", "comp", TEXELS), ("cd", "cs_decode", "cs_6_0", "comp", TEXELS),
          ("cz", "cs_zpack", "cs_6_0", "comp", TEXELS)]
POST_STAGES = [("vs", "vs_post", "vs_6_0", "vert", POST), ("fxaa", "ps_fxaa", "ps_6_0", "frag", POST),
               ("ps", "ps_post", "ps_6_0", "frag", POST)]
HEADERS = (("ge", "ge.hlsl and texels.hlsl", STAGES), ("post", "post.hlsl", POST_STAGES))
KINDS = ("dxil", "spirv", "msl")


def sources_line(stages):
    """The header line naming the hash of the stages' sources (line endings as LF, as a checkout may differ)."""
    h = hashlib.sha256()
    for src in sorted({s[4] for s in stages}):
        with open(src, "rb") as f:
            h.update(f.read().replace(b"\r\n", b"\n"))
    return f"/* Sources: sha256 {h.hexdigest()} */"


def check():
    stale = 0
    for name, _, stages in HEADERS:
        want = sources_line(stages)
        for kind in KINDS:
            path = os.path.join(OUT, f"{name}_{kind}.h")
            with open(path, encoding="utf-8") as f:
                head = f.read(4096)
            if want not in head:
                print(f"shaders: src/shaders/{name}_{kind}.h is not made from the shaders as they are: "
                      f"run tools/shaders.py {kind}")
                stale += 1
    if not stale:
        print("shaders: every header matches its sources")
    return 1 if stale else 0


def find(given, *tools):
    path = given or next((p for p in map(shutil.which, tools) if p), None)
    if not path:
        sys.exit(f"shaders: {tools[0]} not found; pass its path")
    return path


# SDL_GPU's Metal slots, from its SPIR-V sets: [[buffer]] takes the uniform buffers first, then
# the storage buffers; a sampled texture and its sampler share an index. As
# --msl-resource-binding's set, binding, buffer, texture, sampler.
MSL_SLOTS = {
    "vert": [],
    "frag": [(2, 0, 0, 0, 0), (2, 1, 1, 0, 0), (3, 0, 0, 0, 0)],                   # D, T; U
    "comp": [(0, 0, 0, 0, 0), (1, 0, 1, 0, 0), (1, 1, 2, 0, 0), (2, 0, 0, 0, 0)],  # P; S, T; C
}


def run(cmd, stage):
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit(f"shaders: {stage} failed:\n{r.stdout}{r.stderr}")


def compile_one(kind, tool, stage, entry, profile, glstage, src, out, cross=None):
    if kind == "dxil":
        run([tool, "-nologo", "-Wno-ignored-attributes", "-T", profile, "-E", entry, src, "-Fo", out], stage)
    else:
        run([tool, "-D", "-V", "-S", glstage, "-e", entry, src, "-o", out], stage)
    if kind == "msl":      # SPIR-V on to Metal's language, as source text
        cmd = [cross, out, "--msl", "--msl-version", "20100", "--entry", entry, "--output", out + ".metal"]
        for slot in MSL_SLOTS[glstage]:
            cmd += ["--msl-resource-binding"] + [str(v) for v in slot]
        run(cmd, stage)
        out += ".metal"
    with open(out, "rb") as f:
        return f.read()


def c_array(name, data):
    lines = [f"static const unsigned char {name}[{len(data)}] = {{"]
    for i in range(0, len(data), 16):
        lines.append("    " + ", ".join(f"0x{b:02x}" for b in data[i:i + 16]) + ",")
    lines.append("};")
    return "\n".join(lines)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("kind", choices=[*KINDS, "check"])
    ap.add_argument("--dxc")
    ap.add_argument("--glslang")
    ap.add_argument("--spirv-cross")
    a = ap.parse_args()
    if a.kind == "check":
        sys.exit(check())
    tool = find(a.dxc, "dxc") if a.kind == "dxil" else find(a.glslang, "glslangValidator", "glslang")
    cross = find(a.spirv_cross, "spirv-cross") if a.kind == "msl" else None
    os.makedirs(OUT, exist_ok=True)
    for name, files, stages in HEADERS:
        parts = ["/* SPDX-License-Identifier: MPL-2.0 */\n" f"/* Generated by tools/shaders.py from shaders/{files} ({a.kind}). Do not edit. */\n"
                 + sources_line(stages)]
        with tempfile.TemporaryDirectory() as tmp:
            for stage, entry, profile, glstage, src in stages:
                data = compile_one(a.kind, tool, stage, entry, profile, glstage, src, os.path.join(tmp, stage), cross)
                parts.append(c_array(f"{name}_{stage}_{a.kind}", data))
        with open(os.path.join(OUT, f"{name}_{a.kind}.h"), "w", newline="\n") as f:
            f.write("\n\n".join(parts) + "\n")
        print(f"shaders: wrote src/shaders/{name}_{a.kind}.h")


if __name__ == "__main__":
    main()
