"""Generate src/addresses.h: how to find in any AviUtl2 build what the sources name by its 2.1.22 address.

    uvx --with numpy --with pefile --with capstone python tools/addresses.py [AviHook/versions]

A function is known by its size and a hash of its body without the operands that move between builds. Everything
else (globals, tables, small helpers) is read from an operand inside such a function. Every build found in the
versions folder is then resolved the way the plugin does it, and the result is printed.
"""
import bisect
import re
import sys
from collections import defaultdict
from pathlib import Path

import capstone
import numpy as np
import pefile
from capstone.x86 import X86_OP_IMM, X86_OP_MEM, X86_REG_RIP

ROOT = Path(__file__).resolve().parent.parent
SOURCES = [p for p in (ROOT / "src/plugin.cpp", ROOT / "dev/meter.cpp") if p.exists()]  # dev is not in the repository
REFERENCE = "2.1.22"
REWRITTEN = {0x1e7090}  # not the same in every supported build, so only the operand that calls it leads there


class Exe:
    def __init__(self, path):
        pe = pefile.PE(str(path), fast_load=True)
        pe.parse_data_directories(directories=[3])
        self.image = pe.get_memory_mapped_image()
        self.functions = sorted((e.struct.BeginAddress, e.struct.EndAddress) for e in pe.DIRECTORY_ENTRY_EXCEPTION)
        self.starts = [a for a, _ in self.functions]
        self.by_size = defaultdict(list)
        for a, z in self.functions:
            self.by_size[z - a].append(a)

    def owner(self, rva):
        i = bisect.bisect_right(self.starts, rva) - 1
        return self.functions[i] if i >= 0 and rva < self.functions[i][1] else None

    def find(self, size, mask, value):
        return [a for a in self.by_size.get(size, ()) if body(self.image[a:a + size], mask) == value]


def body(code, mask):
    """FNV-1a over 64 bits, the same as in host.h."""
    code = bytearray(code)
    for at in mask:
        code[at:at + 4] = b"\0\0\0\0"
    h = 0xcbf29ce484222325
    for b in code:
        h = (h ^ b) * 0x100000001b3 & 0xffffffffffffffff
    return h


def operands(exe, function):
    """Offsets of the 4-byte operands that move, and {target: (offset of the operand, end of the instruction)}."""
    a, z = function
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    md.detail = True
    mask, refs, tables, based = [], {}, [], False
    for i in md.disasm(exe.image[a:z], a):
        at, end = i.address - a, i.address - a + i.size
        for o in i.operands:
            if o.type == X86_OP_MEM and o.mem.base == X86_REG_RIP:
                target = i.address + i.size + o.mem.disp
                based |= target == 0
                mask.append(at + i.disp_offset)
                refs.setdefault(target, (at + i.disp_offset, end))
            elif o.type == X86_OP_MEM and i.disp_size == 4 and o.mem.disp >= 0x10000:
                tables.append(at + i.disp_offset)
            elif o.type == X86_OP_IMM and i.imm_size == 4 and (i.mnemonic == "call" or i.mnemonic.startswith("j")) and not a <= o.imm < z:
                mask.append(at + i.imm_offset)
                refs.setdefault(o.imm, (at + i.imm_offset, end))
    if based:  # the image base is loaded, so these are addresses of jump tables
        mask += tables
        inside = [int.from_bytes(exe.image[a + t:a + t + 4], "little") for t in tables]
        inside = sorted(t - a for t in inside if a <= t < z)
        if inside:  # the tables follow the code, and what was decoded there means nothing
            mask = [m for m in mask if m < inside[0]]
            refs = {t: r for t, r in refs.items() if r[1] <= inside[0]}
            at = inside[0]
            while at + 4 <= z - a and a <= int.from_bytes(exe.image[a + at:a + at + 4], "little") < z:
                mask.append(at)
                at += 4
    return sorted(set(mask)), refs


def main():
    versions = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT.parent / "AviHook" / "versions"
    exes = {p.parent.name: Exe(p) for p in sorted(versions.glob("*/aviutl2.exe"))}
    old = exes[REFERENCE]
    text = "".join(p.read_text(encoding="utf-8") for p in SOURCES)
    wanted = sorted({int(x, 16) for x in re.findall(r"\b0x[0-9a-f]{5,6}\b", text)})
    functions, places = {}, {}
    first, last = old.functions[0][0], old.functions[-1][1]
    values = np.lib.stride_tricks.sliding_window_view(np.frombuffer(old.image[first:last], dtype=np.uint8), 4).copy().view("<i4").ravel()
    targets = np.arange(first + 4, first + 4 + len(values)) + values

    def users(rva):
        """Functions with an operand that may lead to rva."""
        return [f for f in dict.fromkeys(old.owner(first + int(at)) for at in np.nonzero(targets == rva)[0]) if f]

    def add(function, linked=True):
        """Register a function by its body, or if others share that body by the operand that calls it."""
        if function not in functions:
            mask, _ = operands(old, function)
            size = function[1] - function[0]
            value = body(old.image[function[0]:function[1]], mask)
            link = None
            if old.find(size, mask, value) != [function[0]]:
                if not linked:
                    return False
                link = next(((f, *operands(old, f)[1][function[0]]) for f in users(function[0])
                             if function[0] in operands(old, f)[1] and add(f, False)), None)
                if not link:
                    return False
            functions[function] = (size, mask, value, link)
        return True

    rest = []
    for rva in wanted:
        f = old.owner(rva)
        if f and rva not in REWRITTEN and add(f):
            places[rva] = (f, rva - f[0], 0)
        else:
            rest.append(rva)
    # Prefer an operand in a function already needed, then one that the most builds still have.
    known = {f: operands(old, f)[1] for f in list(functions)}
    for rva in list(rest):
        for f, refs in known.items():
            if rva in refs:
                places[rva] = (f, *refs[rva])
                rest.remove(rva)
                break
    for rva in list(rest):
        best = None
        for f in users(rva):
            mask, refs = operands(old, f)
            size, value = f[1] - f[0], body(old.image[f[0]:f[1]], mask)
            if rva in refs:
                score = sum(len(e.find(size, mask, value)) == 1 for e in exes.values())
                if best is None or score > best[0]:
                    best = (score, f, refs[rva])
        if best and add(best[1]):
            places[rva] = (best[1], *best[2])
            rest.remove(rva)
    if rest:
        sys.exit("no way to find " + ", ".join(map(hex, rest)))

    used = list(functions)  # a function comes after the one that leads to it
    masks = [m for f in used for m in functions[f][1]]
    out = ["// Generated by addresses.py from AviUtl2 2.1.22. Do not edit.", "#pragma once", "#include <cstdint>", "namespace host {",
           "// parent: -1, or the function whose operand (at, next) leads here because other functions have the same body.",
           "struct Function { uint64_t hash; uint32_t size; uint16_t firstMask,masks; int16_t parent; uint32_t at,next; };",
           "// next: 0 for a place in the function, or the end of the instruction whose operand is at that place.",
           "struct Place { uint32_t name; uint16_t function; uint32_t at,next; };",
           "inline constexpr Function functions[]={"]
    count = 0
    for f in used:
        size, mask, value, link = functions[f]
        parent = f"{used.index(link[0])},{link[1]},{link[2]}" if link else "-1,0,0"
        out.append(f"{{0x{value:016x},{size},{count},{len(mask)},{parent}}}, // {f[0]:#x}")
        count += len(mask)
    out += ["};", "inline constexpr uint16_t masks[]={"]
    out += [",".join(map(str, masks[i:i + 24])) + "," for i in range(0, len(masks), 24)]
    out += ["};", "inline constexpr Place places[]={"]
    out += [f"{{{rva:#x},{used.index(f)},{at},{end}}}," for rva, (f, at, end) in sorted(places.items())]
    out += ["};", "}", ""]
    (ROOT / "src/addresses.h").write_text("\n".join(out), encoding="utf-8", newline="\n")
    print(f"{len(places)} addresses, {len(used)} functions, {len(masks)} masked operands")
    for name, exe in exes.items():
        at = {}
        for f in used:
            size, mask, value, link = functions[f]
            hits = exe.find(size, mask, value)
            if link and at.get(link[0]) is not None:
                target = at[link[0]] + link[2] + int.from_bytes(exe.image[at[link[0]] + link[1]:at[link[0]] + link[1] + 4], "little", signed=True)
                hits = [h for h in hits if h == target]
            at[f] = hits[0] if len(hits) == 1 else None
        gone = [hex(r) for r, p in places.items() if at[p[0]] is None]
        print(f"{name:8} {'ok' if not gone else 'missing ' + str(len(gone)) + ': ' + ' '.join(gone[:12])}")


if __name__ == "__main__":
    main()
