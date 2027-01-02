"""Write what resolve.h needs to find in any build of a host what the sources name by its address in one build.

    uvx --with numpy --with pefile --with capstone python resolve.py OUT.h SOURCE... [--versions DIR]
        [--host aviutl2.exe] [--reference 2.1.22] [--also 2.1.25] [--rewritten 0x1e7090] [--tolerant]

DIR has one folder for each build, named by its version. Every hex constant of 5 or 6 digits in the sources is taken for
an address in the reference build, and See<function,offset,which> for a member that this function uses. The functions they
are in are described by a hash of the whole body without the operands that move. Data is found through an operand of
such a function. --rewritten names functions that are not the same in every build, so only the operand that calls one
leads there. With --tolerant the plugin also takes functions that have changed, if they are still much alike, or somewhat
alike and a text or the name of a class leads there. That is a guess, and a wrong one can crash the host.

Put a new build into DIR and run this again. What has changed there since the reference build keeps its name and gets a
second row in the table with its new form, so the plugin knows both, and the next build is compared with the newer one.
Each of these functions is printed, because finding it was a guess as well: see that the plugin works with that build.
--also names the builds for that, if it is not to be all that are newer than the reference. At last every build in DIR is resolved the way resolve.h does it, and the result is printed.

A source NAME.hooks declares parts of a plugin, and all of their hooks but the bodies goes to NAME.hooks.h next to it:

    #include "sounds.h"
    part sound : memory, player
    hook void updateSound(Player* player) = 0x28c170    // write sound::updateSound(), call original::updateSound()
    sure call void orderSound(Player* player) = 0x28bec0 // sure: not if the function is only similar to the known one
    place afterLook = 0x28afac                           // code or data, as an address
    data double look = 0x4c6f98                          // a reference to it
    check 0x28b6f0, 0x2077e0                             // used without a name, so it only has to be there
    constant double window from 0.016 to 0.001 = 0x4c6f98 // window.set(true) puts the second value there, of 8 bytes
    slot HRESULT createPath(ID2D1Factory* factory, ID2D1PathGeometry** out) = 10 // of the table of an object that is
                                                         // known only later. Call attach::createPath(factory) then
    struct Voice                                         // members until the next line that starts with another word
        uint64_t queued = 0x20 in 0x2077e0               // the functions that use it, or none if it is between two others
        IXAudio2SourceVoice* source = 0x70 in 0x2077e0#1 0x28c170
        seen 0x78 in 0x2077e0                            // only bounds the others
    struct Regex;                                        // written by hand

sound::add(group,file) registers the hooks if the host has all that was declared, here and in the parts after the colon, and
sound::added tells later whether it did, unless the group threw or has been closed. There is no other way to an address, so none can be missing from the check.
The hooks of a "lasting part" stay when Group::close() takes the others away, and so does the plugin.

A part can hook and call the exports of libraries next to the host instead. Its functions are templates with the number of the
library, so write template<int library> int scripts::loadString(...) and call original::loadString<library>():

    part scripts in luaJIT.dll, lua.dll
    hook int loadString(lua_State* L, const char* source) = luaL_loadstring
    call void setTop(lua_State* L, int index) = lua_settop
    struct lua_State;
"""
import argparse
import bisect
import glob
import os
import re
import struct
import sys
from collections import Counter, defaultdict
from difflib import SequenceMatcher
from pathlib import Path
from types import SimpleNamespace

import capstone
import numpy as np
import pefile
from capstone import x86_const as x

VOLATILE = {"rax", "rcx", "rdx", "r8", "r9", "r10", "r11"}
TWIN = 0.9  # as in resolve.h
MEMBER = 0x80  # smaller offsets are one byte in the code and stay part of the body


class Exe:
    def __init__(self, path):
        pe = pefile.PE(str(path), fast_load=True)
        pe.parse_data_directories(directories=[3])
        self.image = pe.get_memory_mapped_image()
        self.base = pe.OPTIONAL_HEADER.ImageBase
        self.sections = {s.Name.rstrip(b"\0").decode(): (s.VirtualAddress, s.VirtualAddress + s.Misc_VirtualSize) for s in pe.sections}
        self.bodies = []  # (start, end, [(start, end) of each part]), as bodies() in resolve.h
        for e in sorted(pe.DIRECTORY_ENTRY_EXCEPTION, key=lambda e: e.struct.BeginAddress):
            a, z = e.struct.BeginAddress, e.struct.EndAddress
            if not self.image[e.struct.UnwindData] & 32:
                self.bodies.append([a, z, [(a, z)]])
            elif self.bodies and self.bodies[-1][1] == a:
                self.bodies[-1][1] = z
                self.bodies[-1][2].append((a, z))
        self.starts = [b[0] for b in self.bodies]
        self.by_size = defaultdict(list)
        for a, z, _ in self.bodies:
            self.by_size[z - a].append(a)
        self.known, self.code, self.bytes = {}, {}, bytes(self.image)

    def owner(self, rva):
        i = bisect.bisect_right(self.starts, rva) - 1
        return self.starts[i] if i >= 0 and rva < self.bodies[i][1] else None

    def body(self, start):
        return self.bodies[bisect.bisect_left(self.starts, start)]

    def find(self, size, mask, value):
        return [a for a in self.by_size.get(size, ()) if digest(self.image[a:a + size], mask) == value]

    def operands(self, start):
        if start not in self.known:
            self.known[start] = operands(self, start)
        return self.known[start]


def digest(code, mask):
    """FNV-1a over 64 bits, the same as in resolve.h."""
    code = bytearray(code)
    for at in mask:
        code[at:at + 4] = b"\0\0\0\0"
    h = 0xcbf29ce484222325
    for b in code:
        h = (h ^ b) * 0x100000001b3 & 0xffffffffffffffff
    return h


def decode(p, at, last):
    """decode() in decode.h: (size, token, (reads, writes), call, relative, rip, member, (offset, size) of disp and of imm)."""
    byte = lambda n: p[n] if n < last else 0
    n, prefix, rex, opmap, vector, extra = at, 0, 0, 0, 0, 0
    while True:
        b = byte(n)
        if b in (0x66, 0xF2, 0xF3):
            prefix = prefix if b == 0x66 and prefix else b
        elif b not in (0x2E, 0x36, 0x3E, 0x26, 0x64, 0x65, 0xF0, 0x67):
            break
        if n - at >= 8:
            break
        n += 1
    if byte(n) & 0xF0 == 0x40:
        rex = byte(n)
        n += 1
    wide = bool(rex & 8)
    op = byte(n)
    n += 1
    if op in (0xC4, 0xC5):
        b = byte(n)
        n += 1
        extra, opmap, rex = b, 1, ~b >> 5 & 4
        if op == 0xC4:
            extra = byte(n)
            n += 1
            rex |= ~b >> 5 & 3
            opmap, wide = b & 31, bool(extra & 0x80)
        vector, extra = 1, extra & 0x7F
        op = byte(n)
        n += 1
    elif op == 0x0F:
        opmap, op = 1, byte(n)
        n += 1
        if op in (0x38, 0x3A):
            opmap, op = 2 if op == 0x38 else 3, byte(n)
            n += 1
    relative = call = False
    size = 0
    if opmap == 0:
        low, group = op & 7, byte(n) >> 3 & 7
        modrm = (low < 4 if op < 0x40 else op in (0x63, 0x69, 0x6B, 0xC0, 0xC1, 0xC6, 0xC7, 0xF6, 0xF7) or 0x80 <= op < 0x90
                 or 0xD0 <= op < 0xD4 or 0xD8 <= op < 0xE0 or op >= 0xFE)
        full = 2 if prefix == 0x66 and not wide else 4
        if (op < 0x40 and low == 4 or op in (0x6A, 0x6B, 0x82, 0x83, 0xA8, 0xC0, 0xC1, 0xC6, 0xCD, 0xEB)
                or 0x70 <= op < 0x81 or 0xB0 <= op < 0xB8 or 0xE0 <= op < 0xE8):
            size = 1
        elif op < 0x40 and low == 5 or op in (0x68, 0x69, 0x81, 0xA9, 0xC7):
            size = full
        elif 0xB8 <= op < 0xC0:
            size = 8 if wide else full
        elif op in (0xE8, 0xE9):
            size = 4
        elif op in (0xC2, 0xCA):
            size = 2
        elif op == 0xC8:
            size = 3
        elif 0xA0 <= op < 0xA4:
            size = 8
        elif op in (0xF6, 0xF7) and not byte(n) & 0x30:
            size = 1 if op == 0xF6 else full
        relative = 0x70 <= op < 0x80 or 0xE0 <= op < 0xE4 or op in (0xE8, 0xE9, 0xEB)
        call = op == 0xE8 or op == 0xFF and group == 2
    else:
        modrm = opmap != 1 or not (op in (0x05, 0x0B, 0x77, 0xA2) or 0x30 <= op < 0x38 or 0x80 <= op < 0x90 or 0xC8 <= op < 0xD0)
        if opmap == 1 and not vector and 0x80 <= op < 0x90:
            size, relative = 4, True
        elif opmap == 3 or opmap == 1 and (0x70 <= op < 0x74 or op in (0xA4, 0xAC, 0xBA, 0xC2) or 0xC4 <= op < 0xC7):
            size = 1
    kind, reg, base, index, scale, rip, disp = 0, 0, rex << 3 & 8, 0xFF, 0, False, (0, 0)
    if modrm:
        m = byte(n)
        n += 1
        mod, reg, base, kind = m >> 6, m >> 3 & 7 | rex << 1 & 8, base | m & 7, 1 if m >> 6 == 3 else 2
        if kind == 2:
            length = (0, 1, 4)[mod]
            if m & 7 == 4:
                s = byte(n)
                n += 1
                base, index, scale = s & 7 | rex << 3 & 8, s >> 3 & 7 | rex << 2 & 8, s >> 6
                index = 0xFF if index == 4 else index
                if s & 7 == 5 and not mod:
                    base, length = 0xFF, 4
            elif m & 7 == 5 and not mod:
                rip, kind, base, length = True, 3, 0, 4
            disp = (n - at, length)
            n += length
    elif opmap == 0 and (0x50 <= op < 0x60 or 0x90 <= op < 0x98 or 0xB0 <= op < 0xC0):
        base |= op & 7
    imm = (n - at, size)
    n += size
    if n - at > 15 or n > last:
        return 1, 0x100 | p[at], (0, 0), False, False, False, False, (0, 0), (0, 0)
    step = opmap == 0 and op in (0x81, 0x83) and kind == 1 and not reg and wide and base != 4
    if step:
        op = 0x83
    h = 0x811C9DC5
    for b in (opmap, op, prefix, wide, kind, reg, base, index, scale, vector, extra, *(() if relative or step else p[at + imm[0]:n])):
        h = (h ^ int(b)) * 0x01000193 & 0xFFFFFFFF
    use = "--"
    if opmap == 0:
        if op < 0x40 or 0x84 <= op < 0x88:
            use = "xr" if op < 0x40 and op & 2 else "rr" if op & 0x38 == 0x38 or op >= 0x40 else "rx"
        elif op in (0x88, 0x89):
            use = "rw"
        elif op in (0x8A, 0x8B, 0x63, 0x69, 0x6B):
            use = "wr"
        elif op == 0x8D:
            use = "w-"
        elif op in (0xC6, 0xC7, 0x8F) or 0xB0 <= op < 0xC0 or 0x58 <= op < 0x60:
            use = "-w"
        elif 0x80 <= op < 0x84 or op in (0xC0, 0xC1) or 0xD0 <= op < 0xD4 or op >= 0xF6 or 0x50 <= op < 0x58:
            use = "-r"
        if op in (0x31, 0x33, 0x29, 0x2B) and kind == 1 and reg == base:
            use = "ww"
    elif opmap == 1:
        if op in (0xB6, 0xB7, 0xBE, 0xBF, 0xB8, 0xBC, 0xBD):
            use = "wr"
        elif op == 0xAF or 0x40 <= op < 0x50:
            use = "xr"
        elif op in (0x2C, 0x2D, 0x50, 0xD7):
            use = "w-"
        elif op in (0x2A, 0x6E):
            use = "-r"
        elif op == 0x7E and prefix != 0xF3 and extra & 3 != 2:
            use = "-w"
        elif op in (0xA3, 0xAB, 0xB1, 0xC1):
            use = "rr"
    touched = ([(use[0], reg)] if modrm else []) + ([(use[1], base)] if kind < 2 else [])
    if kind == 2 and not (opmap == 1 and op == 0x1F):
        touched += [("r", r) for r in (base, index) if r < 16]
    if opmap == 0 and (op == 0x99 or op == 0xF7 and reg & 7 > 3):  # cdq, mul, div and the like write rdx
        touched.append(("w", 2))
    registers = tuple(sum({1 << r for u, r in touched if u in kinds}) for kinds in ("rx", "wx"))
    member = step or kind == 2 and base not in (0xFF, 4)
    return n - at, (h ^ h >> 16) & 0xFFFF, registers, call, relative, rip, member, disp, imm


def inputs(code):
    """inputs() in decode.h: which of rcx, rdx, r8 and r9 a function takes arguments from."""
    read = written = 0
    for d in code:
        read |= d[2][0] & ~written
        written |= d[2][1]
        if d[3]:
            break
    return read >> 1 & 3 | read >> 6 & 12


def similarity(a, b):
    """The share of instructions in the longest common subsequence, as in resolve.h."""
    row = [0] * (len(b) + 1)
    for v in a:
        above = 0
        for k, w in enumerate(b):
            above, row[k + 1] = row[k + 1], above + 1 if v == w else max(row[k + 1], row[k])
    return 2 * row[-1] / (len(a) + len(b))


def body_key(exe, start):
    """Bodies::key() in resolve.h: the same for functions that differ only in where something is, or in members behind 0x80."""
    h = 0xcbf29ce484222325
    for at, d in decoded(exe, start):
        for value in (d[1], exe.bytes[start + at + d[7][0]]) if d[7][1] == 1 else (d[1],):
            h = (h ^ value) * 0x100000001b3 & 0xffffffffffffffff
    return max((h ^ h >> 32) & 0xffffffff, 1)


def belongs(a, b):
    """The instruction of b that belongs to each one of a, if two next to it do too or there is no other like it."""
    to = {}
    for block in SequenceMatcher(None, a, b, autojunk=False).get_matching_blocks():
        for n in range(block.size):
            if block.size > 2 or a.count(a[block.a + n]) == b.count(a[block.a + n]) == 1:
                to[block.a + n] = block.b + n
    return to


def family(exe, start):
    """How many functions are nearly the same, and which of them this one is, both 0 if there are too many."""
    tokens = [d[1] for _, d in decoded(exe, start)]
    bag, size, twins = Counter(tokens), exe.body(start)[1] - start, []
    for a, z, _ in exe.bodies:
        if size * 0.6 < z - a < size * 1.7:
            other = [d[1] for _, d in decoded(exe, a)]
            if 2 * sum((bag & Counter(other)).values()) >= TWIN * (len(tokens) + len(other)) and similarity(tokens, other) >= TWIN:
                twins.append(a)
    return (len(twins), twins.index(start)) if len(twins) < 256 else (0, 0)


def text_hash(exe, rva, unit):
    """textHash() in resolve.h, but 0 as well if these are no readable characters."""
    end = next((n for n in range(rva, min(rva + 400, len(exe.bytes) - 1), unit) if not any(exe.bytes[n:n + unit])), rva)
    try:
        text = exe.bytes[rva:end].decode("utf-16-le" if unit == 2 else "ascii")
    except UnicodeDecodeError:
        return 0
    return digest(exe.bytes[rva:end], ()) if end - rva >= 6 and text.isprintable() else 0


def clues(exe):
    """What Clues in resolve.h finds, for every text: {text: functions that hold it} and {class: its tables of functions}."""
    first, last = exe.sections[".text"]
    code = np.frombuffer(exe.bytes, dtype=np.uint8)[first:last]
    leas = np.nonzero((code[:-6] & 0xFB == 0x48) & (code[1:-5] == 0x8D) & (code[2:-4] & 0xC7 == 5))[0]
    holders, known = defaultdict(set), {}
    for at in map(int, leas + first):
        to = at + 7 + struct.unpack_from("<i", exe.bytes, at + 3)[0]
        if to not in known:
            known[to] = {text_hash(exe, to, unit) for unit in (1, 2)} - {0} if 0 < to < len(exe.bytes) else ()
        for text in known[to]:
            holders[text].add(exe.owner(at))
    first, last = exe.sections[".rdata"]
    words = np.frombuffer(exe.bytes, dtype="<u4")[first // 4:last // 4]
    tables, records = defaultdict(list), {}
    for at in map(int, np.nonzero((words[:-5] == 1) & (words[5:] == np.arange(first, first + 4 * (len(words) - 5), 4)))[0] * 4 + first):
        if 0 < (name := struct.unpack_from("<I", exe.bytes, at + 12)[0] + 16) < len(exe.bytes):
            records[exe.base + at] = text_hash(exe, name, 1)
    for at in range(first, last - 7, 8):
        if name := records.get(struct.unpack_from("<Q", exe.bytes, at)[0]):
            tables[name].append([])
            for slot in range(at + 8, last - 7, 8):
                to = struct.unpack_from("<Q", exe.bytes, slot)[0] - exe.base
                if not exe.sections[".text"][0] <= to < exe.sections[".text"][1]:
                    break
                tables[name][-1].append(to)
    return holders, tables


def slots(code):
    """Instructions that load a function to call it. The offset is the number of a virtual function, not a member."""
    found = set()
    for n, i in enumerate(code):
        if i.mnemonic != "mov" or i.operands[0].type != x.X86_OP_REG or i.operands[1].type != x.X86_OP_MEM:
            continue
        reg = i.reg_name(i.operands[0].reg)
        for k in code[n + 1:n + 40]:
            if k.mnemonic == "call":
                if k.operands[0].type == x.X86_OP_REG and k.reg_name(k.operands[0].reg) == reg:
                    found.add(i.address)
                if found and i.address in found or reg in VOLATILE:
                    break
            if k.mnemonic in ("ret", "jmp") or reg in map(k.reg_name, k.regs_access()[1]):
                break
    return found


def decoded(exe, start):
    """instructions() in resolve.h: (offset, decode()) for each instruction."""
    if start not in exe.code:
        exe.code[start] = code = []
        for at, last in exe.body(start)[2]:
            while at < last:
                code.append((at - start, decode(exe.bytes, at, last)))
                at += code[-1][1][0]
    return exe.code[start]


def operands(exe, start):
    """The offsets of what moves with every build, {target: (offset, end of the instruction)} for what they lead to,
    and {member: offsets} for the members of structures."""
    a, z, parts = exe.body(start)
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    md.detail = True
    decoded = [(p, list(md.disasm(exe.image[p[0]:p[1]], p[0]))) for p in parts]
    tables = set()
    based = any(o.type == x.X86_OP_MEM and o.mem.base == x.X86_REG_RIP and i.address + i.size + o.mem.disp == 0
                for _, code in decoded for i in code for o in i.operands)
    if based:  # the image base is loaded, so big offsets are addresses of jump tables
        for _, code in decoded:
            for i in code:
                tables |= {o.mem.disp for o in i.operands if o.type == x.X86_OP_MEM and i.disp_size == 4 and a <= o.mem.disp < z}
    mask, refs, members = [], {}, defaultdict(list)
    for (first, last), code in decoded:
        # The tables follow the code of a part, and what was decoded there means nothing.
        cut = min((t for t in tables if first <= t < last), default=last)
        code = [i for i in code if i.address + i.size <= cut]
        called = slots(code)
        for i in code:
            at, end = i.address - a, i.address - a + i.size
            for o in i.operands:
                if o.type == x.X86_OP_MEM and o.mem.base == x.X86_REG_RIP:
                    mask.append(at + i.disp_offset)
                    refs.setdefault(i.address + i.size + o.mem.disp, (at + i.disp_offset, end))
                elif o.type == x.X86_OP_MEM and i.disp_size == 4 and o.mem.disp >= 0x10000:
                    if based:
                        mask.append(at + i.disp_offset)
                elif (o.type == x.X86_OP_MEM and i.disp_size > 1 and o.mem.disp >= MEMBER and i.mnemonic != "call"
                      and o.mem.base not in (0, x.X86_REG_RSP) and i.address not in called):
                    members[o.mem.disp].append(at + i.disp_offset)
                elif (o.type == x.X86_OP_IMM and i.imm_size == 4 and i.mnemonic == "add" and i.operands[0].type == x.X86_OP_REG
                      and i.operands[0].size == 8 and i.operands[0].reg != x.X86_REG_RSP and o.imm >= MEMBER):
                    members[o.imm].append(at + i.imm_offset)  # a step to a member, as decode() has it
                elif (o.type == x.X86_OP_IMM and i.imm_size == 4 and (i.mnemonic == "call" or i.mnemonic[0] == "j")
                      and not a <= o.imm < z):
                    mask.append(at + i.imm_offset)
                    refs.setdefault(o.imm, (at + i.imm_offset, end))
        at = cut
        while at + 4 <= last and a <= struct.unpack_from("<I", exe.image, at)[0] < z:
            mask.append(at - a)
            at += 4
    return sorted(set(mask)), refs, members


ADDRESS = r"(0x[0-9a-f]+)"
USES = r"((?:0x[0-9a-f]+(?:#\d+)?[\s,]*)+)"
RULES = {kind: re.compile(rule) for kind, rule in {
    "include": r"#include (.+)",
    "part": r"(?:(lasting) )?part (\w+)(?:\s*:\s*([\w\s,]+)| in (.+))?",
    "hook": rf"(sure )?hook (.+?)\b(\w+)\((.*)\) = {ADDRESS}",
    "call": rf"(sure )?call (.+?)\b(\w+)\((.*)\) = {ADDRESS}",
    "export": r"(hook|call) (.+?)\b(\w+)\((.*)\) = ([a-zA-Z_]\w*)",
    "slot": r"(slot) (.+?)\b(\w+)\((.+)\) = (\d+)",
    "constant": rf"(sure )?constant (.+?)\b(\w+) from (\S+) to (\S+) = {ADDRESS}",
    "place": rf"(sure )?place (\w+) = {ADDRESS}",
    "data": rf"(sure )?data (.+?)\b(\w+) = {ADDRESS}",
    "check": rf"(sure )?check ({ADDRESS}(?:[\s,]+0x[0-9a-f]+)*)",
    "struct": r"struct (\w+)(;)?",
    "seen": rf"seen {ADDRESS} in {USES}",
    "member": rf"(.+?)\b(\w+) = {ADDRESS}(?: in {USES})?",
}.items()}


def declared(path):
    """The #include lines of a .hooks file and its parts, see above."""
    includes, parts = [], []
    for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        line = line.split("//")[0].strip()
        if not line:
            continue
        kind, m = next(((k, m) for k, rule in RULES.items() if (m := rule.fullmatch(line))), (None, None))
        part = parts[-1] if parts else None
        if (not m or (not part and kind not in ("include", "part")) or (kind in ("seen", "member") and not (part.structs and part.structs[-1][1] is not None))
                or (kind not in ("include", "part", "struct") and bool(part.libraries) != (kind == "export"))
                or (kind == "part" and m[1] and m[4])):
            sys.exit(f"{path}:{number}: cannot read: {line}")
        if kind == "include":
            includes.append(line)
        elif kind == "part":
            parts.append(SimpleNamespace(name=m[2], needs=re.findall(r"\w+", m[3] or ""), lasting=bool(m[1]), path=path, structs=[], items=[], asked=[], see=[],
                                         libraries=re.findall(r"[^\s,]+", m[4] or "")))
        elif kind == "struct":
            part.structs.append((m[1], None if m[2] else [], []))
        elif kind in ("seen", "member"):
            at, uses = (m[1], m[2]) if kind == "seen" else (m[3], m[4])
            see = [(int(f, 16), int(at, 16), int(n or 0)) for f, n in re.findall(r"(0x[0-9a-f]+)(?:#(\d+))?", uses or "")]
            part.structs[-1][2].extend(see)
            part.see += see
            if kind == "member":
                part.structs[-1][1].append((m[1].strip(), m[2], int(at, 16)))
        elif kind in ("export", "slot"):
            part.items.append((m[1], m[2].strip(), *m.groups()[2:]))
        else:
            rvas = [int(v, 16) for v in re.findall(ADDRESS, m[2] if kind == "check" else m[m.lastindex])]
            part.asked += [(rva, bool(m[1])) for rva in rvas]
            if kind != "check":
                part.items.append((kind, *(g.strip() for g in m.groups()[1:-1]), rvas[0]))
    return includes, parts


def header(path, includes, parts, files, table):
    """What the parts of one .hooks file need, except for the bodies of their hooks."""
    near = lambda p: Path(os.path.relpath(p, path.parent)).as_posix()
    needed = dict.fromkeys(files[n] for part in parts for n in part.needs if files[n] != path)
    out = [f"// Generated by resolve.py from {path.name}. Do not edit.", "#pragma once", f'#include "{near(table)}"', '#include "hooks.h"',
           *(f'#include "{near(p)}.h"' for p in needed), *includes]
    for part in parts:
        of = lambda kind: [item[1:] for item in part.items if item[0] == kind]
        out += [f"namespace {part.name} {{", *(f"using namespace {n};" for n in part.needs), "using Build=avihook::Build<Known>;"]
        out += [f"struct {name};" for name, _, _ in part.structs]
        for name, members, see in part.structs:
            if members is None:
                continue
            out += [f"struct {name} {{", *([f"    using Members=Build::Layout<{','.join(f'avihook::See<{f:#x},{at:#x},{n}>' for f, at, n in see)}>;"] if see else []),
                    # Nothing can come before the start.
                    *(f"    {kind}& {member}() const {{return avihook::member<{kind}>(this,{f'Members::at<{at:#x}>()' if at else '0'});}}" for kind, member, at in members), "};"]
        hooks, slots, constants = of("hook"), of("slot"), of("constant")
        each = "template<int library> " if part.libraries else ""
        out += [f"// library: {n} is {file}" for n, file in enumerate(part.libraries)]
        if hooks or slots:
            out += ["// The host calls these in place of its own. Write them.", *(f"{each}{result} {name}({args});" for result, name, args, _ in hooks + slots),
                    "namespace original {", *(f"{each}inline {result}(*{name})({args})=nullptr;" for result, name, args, _ in hooks + slots), "}"]
        if part.libraries:
            calls = of("call")
            checks = [f'avihook::take(from,"{export}",{name}<library>)' for _, name, _, export in calls]
            checks += [f'avihook::Group::fits(from,"{export}")' for *_, export in hooks]
            out += [*(f"{each}inline {result}(*{name})({args})=nullptr;" for result, name, args, _ in calls),
                    f"{each}bool hasAll(HMODULE from) {{", f"    return {(chr(10) + '        && ').join(checks)};", "}",
                    "inline bool added=false;", f"{each}void add(avihook::Group& group,HMODULE from) {{", "    if(!from || !hasAll<library>(from)) return;",
                    *(f'    group.add(from,"{export}",&{name}<library>,original::{name}<library>);' for _, name, _, export in hooks), "    added=true;", "}",
                    "inline bool add(avihook::Group& group,const nsb::Image&) {",
                    *(f'    add<{n}>(group,avihook::library(L"{file}"));' for n, file in enumerate(part.libraries)), "    return added;", "}", "}"]
            continue
        out += [f"inline constexpr Build::Call<{rva:#x},{result}({args})> {name};" for result, name, args, rva in of("call")]
        out += [f"inline const uint8_t* {name}(){{return Build::at<{rva:#x}>();}}" for name, rva in of("place")]
        out += [f"inline {kind}& {name}(){{return avihook::member<{kind}>(Build::at<{rva:#x}>(),0);}}" for kind, name, rva in of("data")]
        out += [f"inline avihook::Patch {name};" for _, name, *_ in constants]
        asked = {sure: ",".join(f"{rva:#x}" for rva in dict.fromkeys(r for r, s in part.asked if s == sure)) for sure in (False, True)}
        checks = [f"{n}::hasAll(file)" for n in part.needs]
        checks += [f"Build::ready(file,{{{names}}}{',avihook::Match::loose' * sure})" for sure, names in asked.items() if names]
        checks += [f"avihook::member<{kind}>(Build::at<{rva:#x}>(),0)=={before}" for kind, _, before, _, rva in constants]
        checks += [f"{name}::Members::sound()" for name, _, see in part.structs if see]
        out += ["inline bool hasAll([[maybe_unused]] const nsb::Image& file) {", f"    return {(chr(10) + '        && ').join(checks) or 'true'};", "}",
                "inline bool added=false;"]
        if slots:
            out += ["// Puts ours into the table of an object, which others of its kind share. Later calls change nothing.", "namespace attach {"]
            for _, name, args, index in slots:
                first = args.split(",")[0]
                out += [f"inline avihook::Patch {name}Slot;",
                        f"inline bool {name}({first}){{return added && {name}Slot.attach({first.split()[-1].strip('*&')},{index},&{part.name}::{name},original::{name});}}"]
            out += ["}"]
        out += ["inline bool add([[maybe_unused]] avihook::Group& group,const nsb::Image& file) {",
                "    if(!hasAll(file)) return false;",
                *(f"    group.add(Build::rva({rva:#x}),{name},original::{name}{',true' * part.lasting});" for _, name, _, rva in hooks),
                *(f"    group.add({name},avihook::member<{kind}>(Build::at<{rva:#x}>(),0),{kind}({before}),{kind}({after}));" for kind, name, before, after, rva in constants),
                *(f"    group.add(attach::{name}Slot);" for _, name, *_ in slots), "    return added=true;", "}", "}"]
    return "\n".join(out) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("out", type=Path)
    parser.add_argument("sources", nargs="+", type=Path)
    parser.add_argument("--versions", type=Path, default=Path(__file__).resolve().parent / "versions")
    parser.add_argument("--host", default="aviutl2.exe")
    parser.add_argument("--reference", default="2.1.22")
    parser.add_argument("--also", nargs="*", help="builds whose changed functions get another row, by default all that are newer than the reference")
    parser.add_argument("--rewritten", type=lambda v: int(v, 16), nargs="*", default=[])
    parser.add_argument("--tolerant", action="store_true", help="let the plugin use functions that are only similar")
    parser.add_argument("--list", action="store_true", help="show the instructions that every See stands for")
    args = parser.parse_args()
    # The shells of Windows leave wildcards to the program. What is written here is not read.
    args.sources = [Path(p) for s in args.sources for p in (sorted(glob.glob(str(s))) or [s]) if not str(p).endswith(".hooks.h")]
    exes = {p.parent.name: Exe(p) for p in sorted(args.versions.glob("*/" + args.host))}
    old = exes[args.reference]
    hooks = {p: declared(p) for p in args.sources if p.suffix == ".hooks"}
    parts = [part for _, of in hooks.values() for part in of]
    files = {part.name: part.path for part in parts}
    for what, given in (("part", [part.name for part in parts]),
                        ("hook at", [hex(item[-1]) for part in parts if not part.libraries for item in part.items if item[0] == "hook"])):
        if twice := [name for name, n in Counter(given).items() if n > 1]:
            sys.exit(f"declared twice: {what} {', '.join(twice)}")
    for part in parts:
        if unknown := [n for n in part.needs if n not in files]:
            sys.exit(f"{part.path}: {part.name} needs {', '.join(unknown)}, which no file declares")
        for kind, _, name, given, rva in (item for item in part.items if item[0] in ("hook", "call") and not part.libraries):
            if old.owner(rva) != rva:  # a leaf function is not in the table, so nothing owns it
                if kind == "hook" or old.owner(rva) is not None:
                    sys.exit(f"{part.path}: not the start of a function: {name} at {rva:#x}")
            elif (takes := inputs([d for _, d in decoded(old, rva)]).bit_length()) > len(re.findall("[^,]+", re.sub("<[^<>]*>", "", given))):
                sys.exit(f"{part.path}: {name} at {rva:#x} takes {takes} arguments or more")
    text = "".join(p.read_text(encoding="utf-8") for p in args.sources if p not in hooks)
    declarations = {rva for part in parts for rva, _ in part.asked}
    wanted = sorted({int(v, 16) for v in re.findall(r"\b0x[0-9a-f]{5,6}\b", text)} | declarations)
    seen = sorted({(int(f, 16), int(m, 16), int(n or 0)) for f, m, n in
                   re.findall(r"\bSee<0x([0-9a-f]+),\s*0x([0-9a-f]+)(?:,\s*(\d+))?>", text)}
                  | {see for part in parts for see in part.see})
    wanted = sorted({*wanted, *(see[0] for see in seen)})
    functions, places = {}, {}
    first, last = old.starts[0], old.bodies[-1][1]
    targets = {}

    def users(rva, exe=old):
        """Functions with an operand that may lead to rva."""
        first, last = exe.starts[0], exe.bodies[-1][1]
        if exe not in targets:
            values = np.lib.stride_tricks.sliding_window_view(np.frombuffer(exe.image[first:last], dtype=np.uint8), 4).copy().view("<i4").ravel()
            targets[exe] = np.arange(first + 4, first + 4 + len(values)) + values
        return [f for f in dict.fromkeys(exe.owner(first + int(at)) for at in np.nonzero(targets[exe] == rva)[0]) if f is not None]

    for name, rva in ((item[2], item[-1]) for part in parts for item in part.items if item[0] == "constant"):
        if len(readers := users(rva)) > 1:  # the linker keeps one of all equal constants
            print(f"warning: {name} is a constant of {' '.join(map(hex, readers))}, and changes for all of them")

    def add(start, linked=True):
        """Register a function by its body, or if others share that body by the operand that calls it."""
        if start not in functions:
            mask, _, members = old.operands(start)
            size = old.body(start)[1] - start
            code = old.image[start:start + size]
            member = sorted({at for offsets in members.values() for at in offsets})
            exact, loose = digest(code, mask), digest(code, mask + member)
            link = None
            if old.find(size, mask, exact) != [start]:
                if not linked:
                    return False
                link = next(((f, *old.operands(f)[1][start]) for f in users(start)
                             if start in old.operands(f)[1] and add(f, False)), None)
                if not link:
                    return False
            elif old.find(size, mask + member, loose) != [start]:
                loose = 0
            functions[start] = (size, mask, member, exact, loose, link)
        return True

    rest = []
    for rva in wanted:
        f = old.owner(rva)
        if f is not None and rva not in args.rewritten and add(f):
            places[rva] = (f, rva - f, 0)
        else:
            rest.append(rva)
    # Prefer an operand in a function already needed, then one that the most builds still have.
    for rva in list(rest):
        for f in list(functions):
            if rva in old.operands(f)[1]:
                places[rva] = (f, *old.operands(f)[1][rva])
                rest.remove(rva)
                break
    for rva in list(rest):
        best = None
        for f in users(rva):
            mask, refs, _ = old.operands(f)
            if rva in refs:
                size = old.body(f)[1] - f
                value = digest(old.image[f:f + size], mask)
                score = sum(len(e.find(size, mask, value)) == 1 for e in exes.values())
                if best is None or score > best[0]:
                    best = (score, f, refs[rva])
        if best and add(best[1]):
            places[rva] = (best[1], *best[2])
            rest.remove(rva)
    if rest:
        sys.exit("no way to find " + ", ".join(map(hex, rest)))

    used = list(functions)  # a function comes after the one that leads to it
    index = {f: i for i, f in enumerate(used)}
    members, witnesses = [], []
    signed = lambda at, field: int.from_bytes(old.bytes[at + field[0]:at + field[0] + field[1]], "little", signed=True)
    for name, offset, which in seen:
        f = places[name][0]
        moving = {at for offsets in old.operands(f)[2].values() for at in offsets}
        at = []
        for n, (start, (_, _, _, _, _, _, member, disp, imm)) in enumerate(decoded(old, f)):
            if member and signed(f + start, disp if disp[0] else imm) == offset:
                field = disp if disp[0] else imm
                at.append((start + field[0] if field[1] == 4 and start + field[0] in moving else 0, n, start))
        if args.list:
            print(f"{name:#x}+{offset:#x}: " + " ".join(f"{k + 1}@{a[2]:x}" for k, a in enumerate(at)))
        if places[name][2] or len(at) < max(which, 1):
            sys.exit(f"{name:#x} does not use a member at {offset:#x}" + f" {which} times" * bool(which))
        at = at[which - 1:which] if which else at
        if len({bool(a[0]) for a in at}) > 1:
            sys.exit(f"{name:#x} uses {offset:#x} as a member and in calls through a table: name one with See<function,offset,which>")
        members.append((name, offset, which, index[f], len(witnesses), len(at)))
        witnesses += at

    # What ready() is asked for covers every place in the same function. Any list of addresses in a call counts, and
    # sound() checks what a declared structure is read from.
    asked = declarations | {see[0] for part in parts for see in part.see} | {int(v, 16) for group in re.findall(r"\w\((?:\*?\w+,\s*)?\{([0-9a-fx,\s]+)\}", text) for v in re.findall(r"0x[0-9a-f]+", group)}
    covered = {places[v][0] for v in asked if v in places}
    for rva in wanted if asked else ():
        if places[rva][0] not in covered:
            print(f"warning: ready() is never asked for {rva:#x}")

    def instruction(f, rva, end):
        """The index of the instruction that a place is at, or whose operand leads there, and whether it is the call before."""
        code = decoded(old, f)
        n = next((n for n, (at, d) in enumerate(code) if (at + d[0] == end if end else f + at == rva)), 0xFFFF)
        behind = not end and 0 < n < 0xFFFF and code[n - 1][1][3]
        return n - behind, bool(behind)

    # Where each function is in each build, and the forms that newer builds have of it: (function, build, start, instructions).
    seats, forms = {f: {} for f in used}, []

    def look(f, size, mask, member, exact, loose, link):
        for version, exe in exes.items():
            hits = exe.find(size, mask, exact) or (exe.find(size, mask + member, loose) if loose else [])
            if link:
                caller = seats[link[0]].get(version)
                hits = [h for h in hits if caller and h == caller + link[2] + struct.unpack_from("<i", exe.bytes, caller + link[1])[0]]
            if len(hits) == 1:
                seats[f].setdefault(version, hits[0])

    for f in used:
        look(f, *functions[f])
        seats[f][args.reference] = f

    def changed(f, version):
        """Where the most similar function is between the known ones before and behind it, and how similar."""
        exe, want = exes[version], [d[1] for _, d in decoded(old, f)]
        near = [seats[g][version] if version in seats[g] else None for g in sorted(used)]
        n = sorted(used).index(f)
        low, high = next((a for a in near[n::-1] if a), 0), next((a for a in near[n:] if a), exe.bodies[-1][1])
        size, rated = old.body(f)[1] - f, []
        for a, z, _ in exe.bodies[bisect.bisect_right(exe.starts, low):bisect.bisect_left(exe.starts, high)]:
            if size <= 3 * (z - a) and z - a <= 3 * size:
                code = [d for _, d in decoded(exe, a)]
                have = [d[1] for d in code]
                if 2 * sum((Counter(want) & Counter(have)).values()) >= 0.4 * (len(want) + len(have)):
                    rated.append((similarity(want, have), a, inputs(code)))
        rated = sorted(rated, reverse=True) + [(0, 0, 0)]
        if rated[0][0] >= 0.5 and rated[0][0] - rated[1][0] >= 0.1 and rated[0][2] == inputs([d for _, d in decoded(old, f)]):
            return rated[0][1], rated[0][0]
        return None, rated[0][0]

    number = lambda version: [int(n) for n in re.findall(r"\d+", version)]
    also = args.also if args.also is not None else [v for v in exes if number(v) > number(args.reference)]
    for version in sorted(also, key=lambda v: (number(v), v), reverse=True):
        for f in used:
            if version not in seats[f]:
                start, score = changed(f, version)
                print(f"{version}: {f:#x} has changed and " + (f"is at {start:#x} now, {score:.0%} alike" if start else f"nothing there is enough like it, {score:.0%} at most"))
                if start:
                    exe = exes[version]
                    mask, _, of = exe.operands(start)
                    member = sorted({at for offsets in of.values() for at in offsets})
                    size = exe.body(start)[1] - start
                    exact, loose = (digest(exe.image[start:start + size], m) for m in (mask, mask + member))
                    if exe.find(size, mask, exact) != [start]:
                        print(f"{version}: others have the same body as {f:#x}, so it gets no row")
                        continue
                    loose = loose if exe.find(size, mask + member, loose) == [start] else 0
                    look(f, size, mask, member, exact, loose, None)
                    forms.append((f, version, start, belongs(*([d[1] for _, d in decoded(e, at)] for e, at in ((old, f), (exe, start)))),
                                  (size, mask, member, exact, loose, None)))

    def called(exe, f):
        return {f + at + d[0] + struct.unpack_from("<i", exe.bytes, f + at + d[8][0])[0] for at, d in decoded(exe, f) if d[3] and d[4]}

    def alike(f, g):
        """How similar two functions are in percent, or 0 if it is too little to matter."""
        a, b = ([d[1] for _, d in decoded(old, at)] for at in (f, g))
        most = 2 * sum((Counter(a) & Counter(b)).values()) / (len(a) + len(b))
        return round(100 * similarity(a, b)) if most >= 0.4 else 0

    def leads(f):
        """Up to two clues of each kind to a function, those that the most builds have."""
        callers = [g for g in users(f) if g != f]
        for how, texts in (("holds", held[f]), ("called", [t for g in callers if g in held and f in called(old, g) for t in held[g]]),
                           ("listed", [t for t, those in found[args.reference][1].items() if any(f in table for table in those)])):
            rated = []
            for text in dict.fromkeys(texts):
                few = {}
                for version, at in seats[f].items():
                    those = set().union(*found[version][1].get(text, ())) if how == "listed" else found[version][0].get(text, set())
                    if how == "called":
                        those = called(exes[version], *those) if len(those) == 1 and None not in those else set()
                    few[version] = those if how != "holds" or len(those) == 1 else set()
                if all(not few[v] or at in few[v] for v, at in seats[f].items()):
                    rated.append((-sum(map(bool, few.values())), len(few[args.reference]), text, few[args.reference] - {f}))
            yield from ((text, f, how, max((alike(f, g) for g in rest), default=0), 0, 0) for _, _, text, rest in sorted(rated)[:2])

    keys = {}

    def sole(version):
        """The key of every function of a build, or 0 if others have the same."""
        if version not in keys:
            every = [body_key(exes[version], a) for a in exes[version].starts]
            once = Counter(every)
            keys[version] = [k if once[k] == 1 else 0 for k in every]
        return keys[version]

    def aim(exe, key, size, at):
        """Bodies::aim() in resolve.h."""
        those = [a for a in exe.by_size.get(size, ()) if body_key(exe, a) == key]
        d = next((d for n, d in decoded(exe, those[0]) if n == at and (d[4] or d[5])), None) if len(those) == 1 else None
        field = d and (d[8] if d[4] else d[7])
        return d and those[0] + at + d[0] + int.from_bytes(exe.bytes[those[0] + at + field[0]:those[0] + at + sum(field)], "little", signed=True)

    def pointers(f, home, exe, start):
        """Up to two instructions and two places in tables that lead to a function, those that the most builds have."""
        known = dict(zip(exe.starts, sole(home)))
        rated = []
        for g in [g for g in users(start, exe) if g != start and known[g]][:20]:
            size = exe.body(g)[1] - g
            for at, d in decoded(exe, g):
                if (d[4] or d[5]) and aim(exe, known[g], size, at) == start:
                    to = [(aim(exes[v], known[g], size, at), seat) for v, seat in seats[f].items()]
                    if all(a in (None, seat) for a, seat in to):
                        rated.append((-sum(a is not None for a, _ in to), known[g], f, "aimed", 0, size, at))
                    break
        yield from ((text, *rest) for _, text, *rest in sorted(rated)[:2])
        rated = []
        for name, tables in found[home][1].items():
            for size, at in {(len(table), table.index(start)) for table in tables if start in table}:
                to = [({table[at] for table in found[v][1].get(name, ()) if len(table) == size}, seat) for v, seat in seats[f].items()]
                if all(len(those) != 1 or seat in those for those, seat in to) and {start} in [those for those, _ in to]:
                    rated.append((-sum(len(those) == 1 for those, _ in to), name, f, "placed", 0, size, at))
        yield from ((text, *rest) for _, text, *rest in sorted(rated)[:2])

    hints, around = [], []
    if args.tolerant:
        found = {version: clues(exe) for version, exe in exes.items()}
        held = defaultdict(list)
        for text, those in found[args.reference][0].items():
            if len(those) == 1:
                held[next(iter(those))].append(text)
        hints = [hint for f in used for hint in leads(f)]
        order = [*sorted(also, key=lambda v: (number(v), v), reverse=True), args.reference]
        for f in used:
            home = next(v for v in order if v in seats[f])  # the newest build that has the function
            exe, start = exes[home], seats[f][home]
            n, near = bisect.bisect_left(exe.starts, start), [0] * 8 + sole(home) + [0] * 8
            around.append((f, near[n:n + 8][::-1], near[n + 9:n + 17]))
            hints += pointers(f, home, exe, start)

    refs, operand, tokens = [], [], []
    out = [f"// Generated by resolve.py from {args.host} {args.reference}. Do not edit.", "#pragma once",
           '#include "resolve.h"', "struct Known {",
           f"static constexpr bool tolerant={str(args.tolerant).lower()};", "static constexpr avihook::KnownFunction functions[]={"]
    newer = {version: n for n, version in enumerate(sorted({v for _, v, *_ in forms}, key=lambda v: (number(v), v)), 1)}
    for f, version, start, _, (size, mask, member, exact, loose, link) in [(f, args.reference, f, None, functions[f]) for f in used] + forms:
        parent = f"{index[link[0]]},{link[1]},{link[2]}" if link else "-1,0,0"
        exe = exes[version]
        code = [d for _, d in decoded(exe, start)]
        out.append(f"{{{f:#x},0x{exact:016x},0x{loose:016x},{size},{len(refs)},{len(mask)},{len(operand)},{len(member)},"
                   f"{len(tokens)},{len(code)},{inputs(code)},{','.join(map(str, family(exe, start) if args.tolerant else (0, 0)))},{parent},{newer.get(version, 0)}}},")
        tokens += [d[1] for d in code]
        refs += mask
        operand += member
    assert max(map(len, (refs, operand, witnesses, tokens))) < 65536 and max(refs + operand) < 65536
    lines = lambda values: [",".join(map(str, values[i:i + 24])) + "," for i in range(0, len(values), 24)] or ["0"]
    out += ["};", "static constexpr uint16_t refs[]={", *lines(refs), "};",
            "static constexpr uint16_t memberOperands[]={", *lines(operand), "};",
            *(["static constexpr uint16_t tokens[]={", *lines(tokens), "};", "static constexpr avihook::KnownClue clues[]={",
               *([f"{{0x{text:016x},{f:#x},avihook::Clue::{how},{','.join(map(str, rest))}}}," for text, f, how, *rest in hints] or ["{}"]), "};",
               "static constexpr avihook::KnownAround around[]={",
               *(f"{{{f:#x},{{{{{','.join(map(str, before))}}},{{{','.join(map(str, behind))}}}}}}}," for f, before, behind in around), "};"] if args.tolerant else []),
            "static constexpr avihook::KnownPlace places[]={"]
    rows = 0
    for rva, (f, at, end) in sorted(places.items()):
        ways = [(f, at, end)]
        if end:  # other functions that lead there, in case this one changes
            ways += [(g, *old.operands(g)[1][rva]) for g in used if g != f and rva in old.operands(g)[1]][:2]
        ways = [(index[g], a, z, *instruction(g, rva, z)) for g, a, z in ways]
        # The same place in the other forms of these functions.
        for row, (g, version, start, to, _) in enumerate(forms, len(used)):
            for i, a, z, n, behind in [way for way in ways if way[0] == index[g]]:
                code = decoded(exes[version], start)
                if not a and not z:
                    ways.append((row, 0, 0, 0xFFFF, False))
                elif n in to and (not z or code[to[n]][1][4] or code[to[n]][1][5]):
                    at, d = code[to[n]]
                    ways.append((row, at + (d[8] if d[4] else d[7])[0], at + d[0], to[n], False) if z else (row, at + d[0] * behind, 0, to[n], behind))
                else:
                    print(f"{version}: {rva:#x} has no counterpart in the new form of {g:#x}")
        out += [f"{{{rva:#x},{i},{a},{z},{n},{str(behind).lower()}}}," for i, a, z, n, behind in ways]
        rows += len(ways)
    out += ["};", "static constexpr avihook::KnownMember members[]={"]
    rest = []
    for name, offset, which, f, at, n in members:
        rest.append(f"{{{name:#x},{offset:#x},{which},{offset:#x},{f},{at},{n}}},")
        for row, (g, version, start, to, (_, _, moving, *_)) in enumerate(forms, len(used)):
            if index[g] != f:
                continue
            exe, code, seen_at = exes[version], decoded(exes[version], start), []
            for _, k, _ in witnesses[at:at + n]:
                if k in to and code[to[k]][1][6]:
                    where, d = code[to[k]]
                    field = d[7] if d[7][0] else d[8]
                    seen_at.append((int.from_bytes(exe.bytes[start + where + field[0]:start + where + sum(field)], "little", signed=True),
                                    (where + field[0] if field[1] == 4 and where + field[0] in moving else 0, to[k], where)))
            if len({now for now, _ in seen_at}) == 1:
                rest.append(f"{{{name:#x},{offset:#x},{which},{seen_at[0][0]:#x},{row},{len(witnesses)},{len(seen_at)}}},")
                witnesses += [w for _, w in seen_at]
            else:
                print(f"{version}: the new form of {g:#x} does not tell where {offset:#x} is")
    out += rest or ["{}"]
    out += ["};", "static constexpr avihook::KnownWitness witnesses[]={",
            *([f"{{{at},{n}}}," for at, n, _ in witnesses] or ["{}"]), "};", "};", ""]
    args.out.write_text("\n".join(out), encoding="utf-8", newline="\n")
    for path, (includes, of) in hooks.items():
        path.with_name(path.name + ".h").write_text(header(path, includes, of, files, args.out), encoding="utf-8", newline="\n")
    print(f"{len(places)} places in {rows} ways, {len(members)} members, {len(used)} functions, {len(refs)} operands that move, {len(operand)} of members, {len(hints)} clues to {len({f for _, f, *_ in hints})} functions")

    for version, exe in exes.items():
        at, how = {}, {}
        for f, (size, mask, member, exact, loose, link) in [*functions.items(), *((f, form) for f, _, _, _, form in forms)]:
            if f in at:
                continue
            hits = [exe.find(size, mask, exact), exe.find(size, mask + member, loose) if loose else []]
            if link:
                parent = at.get(link[0])
                to = parent is not None and parent + link[2] + struct.unpack_from("<i", exe.image, parent + link[1])[0]
                hits = [[h for h in group if h == to] for group in hits]
            if len(hits[0]) == 1:
                at[f] = hits[0][0]
            elif not hits[0] and len(hits[1]) == 1:
                at[f] = hits[1][0]
                how[f] = True
        moved = [f"{name:#x}+{offset:#x}->{'/'.join(sorted({hex(struct.unpack_from('<i', exe.image, at[used[f]] + w)[0]) for w, _, _ in witnesses[first:first + n] if w}))}"
                 for name, offset, _, f, first, n in members if used[f] in how and witnesses[first][0]]
        moved = [m for m in moved if not re.fullmatch(r"\S+\+(0x[0-9a-f]+)->\1", m)]
        missing = [f"{f:#x}" for f in used if f not in at]
        print(f"{version:8}", "ok" if not missing else f"missing {len(missing)}: {' '.join(missing[:12])}",
              f"| structures changed in {' '.join(map(hex, how))}" if how else "", f"| members {' '.join(moved)}" if moved else "")


if __name__ == "__main__":
    main()
