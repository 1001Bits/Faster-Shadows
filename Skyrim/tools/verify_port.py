# Copyright (c) 2026 Asciimov. SPDX-License-Identifier: MIT
"""Static check of Faster Shadows' patch sites against the analysed game programs in Ghidra's Combined project.

For every runtime it maps the plugin's Address Library IDs to addresses, then reads the bytes the plugin checks before
it patches, and the callers' call sites the design relies on, from the read-only Combined program (never imported or
re-analysed). A mismatch means the plugin switches that feature off on that runtime.

usage: python -I tools/verify_port.py [--runtimes se,ae,ae17] [--ghidra DIR] [--project DIR]
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ADDRESS_LIBRARY = Path(r"C:\Development\Tools\BethesdaGhidraScripts\addresslibrary\sse")
GHIDRA = Path(r"C:\Development\Tools\ghidra_12.0.4_PUBLIC")
PROJECT = Path(r"C:\GhidraProjects")
PROGRAMS = {
    "se": ("SkyrimSE_1_5_97.exe", "version-1-5-97-0.bin", False),
    "ae": ("SkyrimAE_1_6_1170.exe", "versionlib-1-6-1170-0.bin", True),
    "ae17": ("SkyrimAE_1_7_104.exe", "versionlib-1-7-104-0.bin", True),
    "vr": ("SkyrimVR_1_4_15.exe", "version-1-4-15-0.csv", False),
}
# VR 1.4.15 (SE IDs in its own database): other offsets inside RenderMap and Accumulate, which has no ID there and is
# read from BSShadowDirectionalLight's vtable (slot 9).
VR_VTABLE = 0x1908B20
VR = {"release": 0x7F, "increment": 0xC9, "accumulate call": 0x140, "volumetric call": 0x9D, "cascade call": 0xF6}
# (SE ID, AE ID) of the hooked functions and their callers.
CULL, RENDER = (100818, 107602), (100820, 107604)
ACCUMULATE, SUN_RENDER = (101494, 108488), (101495, 108489)
# The callers' call sites: Accumulate's per-cascade cull (hooked there), Render's volumetric-light and cascade renders.
CALL_SITES = {"Accumulate cascade cull": (ACCUMULATE, {False: 0xB2, True: 0xA8}, CULL),
              "Render volumetric map": (SUN_RENDER, {False: 0x6F, True: 0x6F}, RENDER),
              "Render cascade map": (SUN_RENDER, {False: 0xC6, True: 0xC6}, RENDER)}
INCREMENT = {False: 0xAD, True: 0xAF}
# Lamp shadow reuse (src/LampShadows.cpp): RenderMap's draw of the accumulator and the batch renderer's per-pass draw.
MAP_DRAW, MAP_DRAW_SITE, PASS_DRAW = (99789, 106436), 0x167, (100854, 107644)
# The batch renderer's two calls that draw shadow-map passes (hooked; the pass draw's entry is only a backstop, since SSE
# Engine Fixes detours it): BSBatchRenderer 100852 +0x29E / AE 107642 +0x28F and 100877 +0x1E5 / AE 107667 +0xED.
# Lamp slot pinning: RenderMap's free-slice mask read (mov ecx, [rip+x]) and its depth target call.
PIN_MASK, PIN_CALL = {False: 0xBE, True: 0xC0}, {False: 0x12B, True: 0x12D}
# Sun worker (src/SunWorker.cpp): CalculateActiveShadowCasterLights' call inside CalculateAndDrawShadowCasterLights.
CALCULATE_AND_DRAW, CALCULATE = (100414, 107132), (100419, 107137)
PASS_SITES = {"lamp pass draw call 1": ((100852, 107642), {False: 0x29E, True: 0x28F}),
              "lamp pass draw call 2": ((100877, 107667), {False: 0x1E5, True: 0xED})}
# Rain occlusion slicing (src/RainOcclusion.cpp): (SE, AE) IDs of Main::Precipitation::RenderOcclusion, SetupMask and RenderMask.
OCCLUSION, SETUP, RENDER_MASK = (25634, 26175), (25641, 26183), (25642, 26184)
RAIN_SE = {"setup call": (0xC0, None), "render call": (0xCB, None), "camera load": (0x48, "488B05"), "camera field": (0x4F, "488B9828010000"),
           "matrix store": (0xE7, "0F2987D00E0000"), "identity rows": (0x9B, "0F2805")}
RAIN_AE = {"precipitation to rcx": (0xB8, "488BCD"), "setup call": (0xBB, None), "camera load": (0xE2, "488B05"),
           "camera field": (0xE9, "488BB828010000"), "matrix store": (0x17B, "0F1183D00E0000"), "row 0": (0x135, "0F2805"),
           "row 1": (0x141, "0F280D"), "row 2": (0x14D, "0F2815"), "closing jump": (0x21C, "E9")}

JYTHON = r'''# @runtime Jython
import json
args = getScriptArgs()
queries = json.load(open(args[0]))
base = currentProgram.getImageBase()
mem = currentProgram.getMemory()
import jarray
out = {}
for key, (rva, length) in queries.items():
    buf = jarray.zeros(length, "b")
    mem.getBytes(base.add(rva), buf)
    out[key] = " ".join("%02X" % (b & 0xFF) for b in buf)
json.dump(out, open(args[1], "w"))
'''


def load_bin(path: Path) -> dict[int, int]:
    """The Address Library database (v1 SE format and v2 AE format, both delta-encoded)."""
    data = path.read_bytes()
    pos = 0

    def read(fmt_size, signed=False):
        nonlocal pos
        value = int.from_bytes(data[pos:pos + fmt_size], "little", signed=signed)
        pos += fmt_size
        return value

    fmt = read(4, True)
    if fmt not in (1, 2):
        return load_with_scripts(path)
    for _ in range(4):
        read(4)
    name_len = read(4)
    pos += name_len
    pointer_size = read(4)
    count = read(4)
    table, prev_id, prev_offset = {}, 0, 0
    for _ in range(count):
        kind = data[pos]
        pos += 1
        low, high = kind & 0xF, kind >> 4
        if low == 0: id_ = read(8)
        elif low == 1: id_ = prev_id + 1
        elif low == 2: id_ = prev_id + data[pos]; pos += 1
        elif low == 3: id_ = prev_id - data[pos]; pos += 1
        elif low == 4: id_ = prev_id + read(2)
        elif low == 5: id_ = prev_id - read(2)
        elif low == 6: id_ = read(2)
        elif low == 7: id_ = read(4)
        else: raise ValueError("bad id encoding")
        scaled = high & 8
        tmp = prev_offset // pointer_size if scaled else prev_offset
        mode = high & 7
        if mode == 0: offset = read(8)
        elif mode == 1: offset = tmp + 1
        elif mode == 2: offset = tmp + data[pos]; pos += 1
        elif mode == 3: offset = tmp - data[pos]; pos += 1
        elif mode == 4: offset = tmp + read(2)
        elif mode == 5: offset = tmp - read(2)
        elif mode == 6: offset = read(2)
        elif mode == 7: offset = read(4)
        if scaled:
            offset *= pointer_size
        table[id_] = offset
        prev_id, prev_offset = id_, offset
    return table


def load_with_scripts(path: Path) -> dict[int, int]:
    """Newer database formats (1.7.104 ships format 5): BethesdaGhidraScripts' reader."""
    import importlib.util
    scripts = Path(r"C:\Development\Tools\BethesdaGhidraScripts\scripts")
    sys.path.insert(0, str(scripts / "core"))
    spec = importlib.util.spec_from_file_location("sse_al", scripts / "commonlibsse" / "address_library.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module.AddressLibrary().load_bin(str(path))


def load_csv(path: Path) -> dict[int, int]:
    table = {}
    for line in path.read_text().splitlines()[2:]:
        id_, offset = line.split(",")[:2]
        table[int(id_)] = int(offset, 16)
    return table


def source_bytes(name: str, file: str = "SunCascades.cpp") -> bytes:
    text = (ROOT / "src" / file).read_text(encoding="utf-8")
    match = re.search(rf"constexpr std::uint8_t {name}\[\]\{{([^}}]*)\}}", text)
    if not match:
        raise SystemExit(f"{name} not found in src/{file}")
    return bytes(int(v, 16) for v in re.findall(r"0x([0-9A-Fa-f]{2})", match.group(1)))


def read_program(program: str, queries: dict, ghidra: Path, project: Path) -> dict[str, str]:
    with tempfile.TemporaryDirectory(prefix="fssverify") as work:
        work = Path(work)
        (work / "fssread.py").write_text(JYTHON)
        (work / "q.json").write_text(json.dumps(queries))
        out = work / "out.json"
        command = [str(ghidra / "support" / "analyzeHeadless.bat"), str(project), "Combined/Skyrim", "-process", program, "-noanalysis",
                   "-readOnly", "-scriptPath", str(work), "-postScript", "fssread.py", str(work / "q.json"), str(out)]
        result = subprocess.run(command, stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=1200)
        if not out.exists():
            raise SystemExit(f"{program}: Ghidra produced no output\n{result.stdout[-2000:]}\n{result.stderr[-2000:]}")
        return json.loads(out.read_text())


def verify_vr(program, ids, expected, args) -> int:
    cull, render, sun_render = ids[CULL[0]], ids[RENDER[0]], ids[SUN_RENDER[0]]
    first = read_program(program, {"vtable slot 9": (VR_VTABLE + 9 * 8, 8)}, args.ghidra, args.project)
    accumulate = int.from_bytes(bytes.fromhex(first["vtable slot 9"]), "little") - 0x140000000
    queries = {"cull prologue": (cull, len(expected["cull prologue"])), "render prologue": (render, len(expected["render prologue"])),
               "render array release": (render + VR["release"], len(expected["render array release"])),
               "render increment": (render + VR["increment"], len(expected["render increment"])),
               "Accumulate cascade cull": (accumulate + VR["accumulate call"], 5),
               "Render volumetric map": (sun_render + VR["volumetric call"], 5), "Render cascade map": (sun_render + VR["cascade call"], 5)}
    found = read_program(program, queries, args.ghidra, args.project)
    print(f"vr ({program}): cull 0x{cull:X}, render 0x{render:X}, Accumulate (vtable) 0x{accumulate:X}")
    failures = 0
    for name, want in expected.items():
        ok = bytes.fromhex(found[name]) == want
        failures += not ok
        print(f"  {'ok  ' if ok else 'FAIL'} {name}: {found[name]}")
    for name, site, target in (("Accumulate cascade cull", accumulate + VR["accumulate call"], cull),
                               ("Render volumetric map", sun_render + VR["volumetric call"], render),
                               ("Render cascade map", sun_render + VR["cascade call"], render)):
        got = bytes.fromhex(found[name])
        ok = got[0] == 0xE8 and site + 5 + int.from_bytes(got[1:5], "little", signed=True) == target
        failures += not ok
        print(f"  {'ok  ' if ok else 'FAIL'} {name} at 0x{site:X} calls 0x{target:X}: {found[name]}")
    return failures


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--runtimes", default=",".join(PROGRAMS))
    parser.add_argument("--ghidra", type=Path, default=GHIDRA)
    parser.add_argument("--project", type=Path, default=PROJECT)
    args = parser.parse_args()
    expected = {"cull prologue": source_bytes("cullPrologue"), "render prologue": source_bytes("renderPrologue"),
                "render array release": source_bytes("renderReleaseArray"), "render increment": source_bytes("renderIncrement")}
    failures = 0
    vr_expected = {"cull prologue": source_bytes("vrCullPrologue"), "render prologue": source_bytes("vrRenderPrologue"),
                   "render array release": source_bytes("vrRenderReleaseArray"), "render increment": source_bytes("renderIncrement")}
    for key in args.runtimes.split(","):
        program, library, ae = PROGRAMS[key]
        if key == "vr":
            failures += verify_vr(program, load_csv(ADDRESS_LIBRARY / library), vr_expected, args)
            continue
        ids = load_bin(ADDRESS_LIBRARY / library)
        pick = (lambda pair: ids[pair[1] if ae else pair[0]])
        cull, render = pick(CULL), pick(RENDER)
        queries = {"cull prologue": (cull, len(expected["cull prologue"])),
                   "render prologue": (render, len(expected["render prologue"])),
                   "render array release": (render + 0x61, len(expected["render array release"])),
                   "render increment": (render + INCREMENT[ae], len(expected["render increment"]))}
        for name, (caller, offsets, _) in CALL_SITES.items():
            queries[name] = (pick(caller) + offsets[ae], 5)
        lamp_prologue = source_bytes("passPrologueAE" if ae else "passPrologueSE", "LampShadows.cpp")
        queries["lamp pass draw prologue"] = (pick(PASS_DRAW), len(lamp_prologue))
        queries["lamp map draw"] = (render + MAP_DRAW_SITE, 5)
        for name, (caller, offsets) in PASS_SITES.items():
            queries[name] = (pick(caller) + offsets[ae], 5)
        queries["pin mask read"] = (render + PIN_MASK[ae], 2)
        queries["pin depth call"] = (render + PIN_CALL[ae], 1)
        queries["worker caller"] = (pick(CALCULATE_AND_DRAW), 0x600)
        occlusion, setup, mask = pick(OCCLUSION), pick(SETUP), pick(RENDER_MASK)
        rain = RAIN_AE if ae else RAIN_SE
        for name, (offset, _) in rain.items():
            base = occlusion if (ae or name in ("setup call", "render call")) else mask
            queries["rain " + name] = (base + offset, 7)
        found = read_program(program, queries, args.ghidra, args.project)
        print(f"{key} ({program}): cull 0x{cull:X}, render 0x{render:X}")
        for name, want in expected.items():
            got = bytes.fromhex(found[name])
            ok = got == want
            failures += not ok
            print(f"  {'ok  ' if ok else 'FAIL'} {name}: {found[name]}")
        for name, (caller, offsets, target) in CALL_SITES.items():
            got = bytes.fromhex(found[name])
            site = pick(caller) + offsets[ae]
            ok = got[0] == 0xE8 and site + 5 + int.from_bytes(got[1:5], "little", signed=True) == pick(target)
            failures += not ok
            print(f"  {'ok  ' if ok else 'FAIL'} {name} at 0x{site:X} calls 0x{pick(target):X}: {found[name]}")
        got = bytes.fromhex(found["lamp pass draw prologue"])
        ok = got == lamp_prologue
        failures += not ok
        print(f"  {'ok  ' if ok else 'FAIL'} lamp pass draw prologue at 0x{pick(PASS_DRAW):X}: {found['lamp pass draw prologue']}")
        got = bytes.fromhex(found["lamp map draw"])
        site = render + MAP_DRAW_SITE
        ok = got[0] == 0xE8 and site + 5 + int.from_bytes(got[1:5], "little", signed=True) == pick(MAP_DRAW)
        failures += not ok
        print(f"  {'ok  ' if ok else 'FAIL'} lamp map draw at 0x{site:X} calls 0x{pick(MAP_DRAW):X}: {found['lamp map draw']}")
        for name, (caller, offsets) in PASS_SITES.items():
            got = bytes.fromhex(found[name])
            site = pick(caller) + offsets[ae]
            ok = got[0] == 0xE8 and site + 5 + int.from_bytes(got[1:5], "little", signed=True) == pick(PASS_DRAW)
            failures += not ok
            print(f"  {'ok  ' if ok else 'FAIL'} {name} at 0x{site:X} calls 0x{pick(PASS_DRAW):X}: {found[name]}")
        ok = bytes.fromhex(found["pin mask read"]) == b"\x8b\x0d" and bytes.fromhex(found["pin depth call"]) == b"\xe8"
        failures += not ok
        print(f"  {'ok  ' if ok else 'FAIL'} lamp slot pinning: mask read {found['pin mask read']}, depth call {found['pin depth call']}")
        caller, code = pick(CALCULATE_AND_DRAW), bytes.fromhex(found["worker caller"])
        sites = [caller + i for i in range(len(code) - 5) if code[i] == 0xE8 and
                 caller + i + 5 + int.from_bytes(code[i + 1:i + 5], "little", signed=True) == pick(CALCULATE)]
        ok = len(sites) == 1
        failures += not ok
        print(f"  {'ok  ' if ok else 'FAIL'} sun worker join call: {', '.join(f'0x{x:X}' for x in sites) or 'none'} calls 0x{pick(CALCULATE):X}")
        for name, (offset, want) in rain.items():
            got = bytes.fromhex(found["rain " + name])
            if want is None:
                site = occlusion + offset
                target = setup if name == "setup call" else mask
                ok = got[0] == 0xE8 and site + 5 + int.from_bytes(got[1:5], "little", signed=True) == target
            else:
                ok = got.startswith(bytes.fromhex(want))
            failures += not ok
            print(f"  {'ok  ' if ok else 'FAIL'} rain {name}: {found['rain ' + name]}")
    print("all sites verified" if not failures else f"{failures} mismatch(es)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
