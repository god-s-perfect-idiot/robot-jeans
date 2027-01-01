"""Finds system call stubs in the ARM32 user-mode binaries of an extracted Windows tree.

A stub is:  mov r12, #number ; svc #1 ; bx lr
Numbers below 0x1000 go to the NT kernel, 0x1000 and up to win32k (the window system).

usage: python3 -I syscalls.py WINDOWS_TREE OUT.tsv
"""
import re
import struct
import sys
from pathlib import Path

ARMNT = 0x1C4
SVC_RETURN = bytes.fromhex("01df7047")  # svc #1 ; bx lr


class Pe:
    def __init__(self, data):
        if data[:2] != b"MZ":
            raise ValueError("not PE")
        pe = struct.unpack_from("<I", data, 0x3C)[0]
        if data[pe:pe + 4] != b"PE\0\0":
            raise ValueError("not PE")
        self.data = data
        self.machine, count = struct.unpack_from("<HH", data, pe + 4)
        opt_size = struct.unpack_from("<H", data, pe + 20)[0]
        opt = pe + 24
        if struct.unpack_from("<H", data, opt)[0] != 0x10B:
            raise ValueError("not PE32")
        self.subsystem = struct.unpack_from("<H", data, opt + 68)[0]
        self.directories = [struct.unpack_from("<II", data, opt + 96 + 8 * i)
                            for i in range(struct.unpack_from("<I", data, opt + 92)[0])]
        self.sections = []  # (rva, raw offset, raw size, executable)
        for i in range(count):
            at = opt + opt_size + 40 * i
            _, rva, raw_size, raw = struct.unpack_from("<IIII", data, at + 8)
            flags = struct.unpack_from("<I", data, at + 36)[0]
            self.sections.append((rva, raw, raw_size, bool(flags & 0x20000000)))

    def offset(self, rva):
        for base, raw, size, _ in self.sections:
            if base <= rva < base + size:
                return raw + rva - base
        raise ValueError("address outside the file")

    def u32(self, rva):
        return struct.unpack_from("<I", self.data, self.offset(rva))[0]

    def text(self, rva):
        at = self.offset(rva)
        return self.data[at:self.data.index(b"\0", at)].decode("latin-1")

    def exports(self):
        """{code rva: name}"""
        if not self.directories or not self.directories[0][0]:
            return {}
        at = self.offset(self.directories[0][0])
        _, names, functions, name_table, ordinals = struct.unpack_from("<5I", self.data, at + 20)
        out = {}
        for i in range(names):
            index = struct.unpack_from("<H", self.data, self.offset(ordinals) + 2 * i)[0]
            rva = self.u32(functions + 4 * index) & ~1
            name = self.text(self.u32(name_table + 4 * i))
            if rva not in out or name.startswith("Nt"):
                out[rva] = name
        return out

    def imports(self):
        """[(dll name in lower case, [function names])]"""
        if len(self.directories) < 2 or not self.directories[1][0]:
            return []
        out, at = [], self.directories[1][0]
        while self.u32(at + 12):
            dll, thunk = self.text(self.u32(at + 12)).lower(), self.u32(at) or self.u32(at + 16)
            names = []
            while value := self.u32(thunk):
                if not value & 0x80000000:
                    names.append(self.text(value + 2))
                thunk += 4
            out.append((dll, names))
            at += 20
        return out

    def stubs(self):
        """{code rva: system call number}"""
        out = {}
        for rva, raw, size, executable in self.sections:
            if not executable:
                continue
            code = self.data[raw:raw + size]
            for match in re.finditer(re.escape(SVC_RETURN), code):
                at = match.start() - 4
                if at < 0 or at & 1:
                    continue
                number = move_to_r12(*struct.unpack_from("<HH", code, at))
                if number is not None:
                    out[rva + at] = number
        return out


def move_to_r12(first, second):
    """The constant loaded by a Thumb-2 MOVW or MOV.W into r12, or None."""
    if second & 0x8000 or (second >> 8) & 15 != 12:
        return None
    i, imm3, imm8 = (first >> 10) & 1, (second >> 12) & 7, second & 0xFF
    if first & 0xFBF0 == 0xF240:  # MOVW
        return (first & 15) << 12 | i << 11 | imm3 << 8 | imm8
    if first & 0xFBFF == 0xF04F:  # MOV.W, "modified immediate"
        code = i << 11 | imm3 << 8 | imm8
        if code >> 10 == 0:
            return [imm8, imm8 << 16 | imm8, imm8 << 24 | imm8 << 8, imm8 * 0x01010101][code >> 8]
        rotate, value = code >> 7, 0x80 | code & 0x7F
        return (value >> rotate | value << (32 - rotate)) & 0xFFFFFFFF
    return None


def main():
    tree, out = Path(sys.argv[1]), Path(sys.argv[2])
    rows, images, skipped = [], {}, 0
    for path in sorted(tree.rglob("*")):
        if path.suffix.lower() not in (".dll", ".exe") or not path.is_file():
            continue
        try:
            pe = Pe(path.read_bytes())
            if pe.machine != ARMNT:
                skipped += 1
                continue
            exports = pe.exports()
            for rva, number in pe.stubs().items():
                rows.append((number, path.name.lower(), exports.get(rva, "")))
            images[path.relative_to(tree).as_posix()] = pe
        except (ValueError, struct.error, IndexError):
            skipped += 1
    rows.sort()
    out.write_text("number\tmodule\texport\n" +
                   "".join(f"0x{n:04x}\t{m}\t{e}\n" for n, m, e in rows))
    print(f"{len(images)} ARM32 images scanned, {skipped} other files skipped")

    for title, low, high in (("NT kernel", 0, 0x1000), ("win32k", 0x1000, 1 << 32)):
        part = [r for r in rows if low <= r[0] < high]
        numbers = {r[0] for r in part}
        modules = sorted({r[1] for r in part})
        named = {r[0] for r in part if r[2]}
        span = f"0x{min(numbers):x}-0x{max(numbers):x}" if numbers else "-"
        print(f"{title}: {len(numbers)} distinct calls ({span}), {len(named)} with an exported "
              f"name, stubs in {modules}")

    print("\nNt* functions imported from ntdll.dll by the first processes:")
    for name in ("smss.exe", "csrss.exe", "csrsrv.dll", "winsrv.dll", "wininit.exe",
                 "kernelbase.dll"):
        for key, pe in images.items():
            if key.lower() == "system32/" + name:
                used = {f for dll, fs in pe.imports() if dll == "ntdll.dll" for f in fs}
                nt = sum(f.startswith(("Nt", "Zw")) for f in used)
                print(f"  {name:16} {nt:4} system calls, {len(used) - nt:4} other ntdll functions,"
                      f" other DLLs: {[d for d, _ in pe.imports() if d != 'ntdll.dll'][:6]}")

    native_only = []
    for key, pe in images.items():
        dlls = [d for d, _ in pe.imports()]
        if key.lower().endswith(".exe") and dlls == ["ntdll.dll"]:
            used = pe.imports()[0][1]
            native_only.append((sum(f.startswith(("Nt", "Zw")) for f in used), len(used), key,
                                pe.subsystem))
    print("\nPrograms that import only ntdll.dll (system calls, all imports, path, subsystem):")
    for row in sorted(native_only)[:8]:
        print("  ", row)


if __name__ == "__main__":
    main()
