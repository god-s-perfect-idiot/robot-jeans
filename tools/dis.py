"""Disassembles Thumb-2 at a virtual address of a PE image, labelling calls with export names.

usage: python3 -I dis.py IMAGE ADDRESS [BYTES]
"""
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from syscalls import Pe  # noqa: E402

LLVM = "/Volumes/rjtools/android-ndk-r27d/toolchains/llvm/prebuilt/darwin-x86_64/bin"


def main():
    pe = Pe(Path(sys.argv[1]).read_bytes())
    at, length = int(sys.argv[2], 16) & ~1, int(sys.argv[3], 0) if len(sys.argv) > 3 else 64
    base = int.from_bytes(pe.data[int.from_bytes(pe.data[0x3C:0x40], "little") + 52:][:4], "little")
    names = {base + rva: name for rva, name in pe.exports().items()}
    code = pe.data[pe.offset(at - base):][:length]
    start = at
    # No raw disassembler in the NDK: assemble the halfwords into an object, then dump it.
    halves = "".join(f".inst.n 0x{code[i] | code[i + 1] << 8:04x}\n" for i in range(0, len(code) - 1, 2))
    with tempfile.TemporaryDirectory() as tmp:
        obj = f"{tmp}/code.o"
        subprocess.run([f"{LLVM}/clang", "--target=thumbv7-none-eabi", "-c", "-x", "assembler", "-",
                        "-o", obj], input=".syntax unified\n.thumb\n" + halves, text=True, check=True)
        out = subprocess.run([f"{LLVM}/llvm-objdump", "-d", obj], capture_output=True, text=True,
                             check=True).stdout
    for line in out.splitlines():
        # "   offset: f04f 0c0e \tmov.w\tr12, #0xe"
        found = re.match(r"\s*[0-9a-f]+: ([0-9a-f]{4}(?: [0-9a-f]{4})?)\s+(.*)", line)
        if not found:
            continue
        size = 2 * len(found.group(1).split())
        text = found.group(2).split(" @ ")[0].replace("\t", " ")
        note = ""
        # Branches print their offset from the instruction's address plus four.
        if m := re.match(r"(?:blx?|b(?:eq|ne|hs|lo|mi|pl|vs|vc|hi|ls|ge|lt|gt|le)?(?:\.w)?|cbn?z \w+,)\s+0x", text):
            if found := re.search(r"<\.text([+-]0x[0-9a-f]+)?>", line):
                inside = int(found.group(1) or "0", 16)
                if inside >= 1 << 63:
                    inside -= 1 << 64
                target = start + inside
                note = f"-> {target:08x} {names.get(target, '')}"
        if m := re.search(r"ldr(?:\.w)?\s+\w+, \[pc, #(-?\d+)\]", text):
            word = (at + 4 & ~3) + int(m.group(1))
            value = int.from_bytes(pe.data[pe.offset(word - base):][:4], "little")
            note = f"= {value:08x} {names.get(value & ~1, '')}"
        label = f"<{names[at]}>\n" if at in names else ""
        print(f"{label}{at:08x}  {text.strip():40} {note}")
        at += size


if __name__ == "__main__":
    main()
