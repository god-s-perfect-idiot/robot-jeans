# Milestone 2: unpack the image and size the job

## Run

The tools are in `tools/`. From the repository root, with output kept outside the repository:

    E=/Volumes/rjtools/extract
    python3 -I tools/ffu.py firmware/RM-1074_*.ffu $E MainOS
    python3 -I tools/ntfs.py $E/MainOS.img $E/MainOS
    python3 -I tools/syscalls.py $E/MainOS/Windows docs/syscalls.tsv

`ntfs.py` refuses to write into an existing directory. Only Python's standard library is used.

## The image

- `OSVersion = 8.10.15148.160`, Lumia 640 LTE (RM-1074), SoC MSM8926.
- SHA-1 of the file matches the archive.org listing. All 14,352 chunks match the hash table.
- The catalog covers the hash table and its signature verifies. The signer is named
  `O=Nokia, CN=pi485PRODFFU`. The chain was **not** checked against a trusted root, so this shows
  the file is self-consistent, not who made it. Check used:

      openssl smime -verify -inform DER -in $E/catalog.cat -noverify -binary -out /dev/null

- MainOS: 15,492 files, 2,895 directories, 1.55 GB, no extraction failures. The three reparse
  points are not yet recreated.

## System calls

A stub is `mov r12, #number; svc #1; bx lr`. [`docs/syscalls.tsv`](../../docs/syscalls.tsv) lists every stub found in 1,759
ARM32 programs and libraries.

| Interface | Calls | Numbers | Names known | Stubs live in |
|---|---|---|---|---|
| NT kernel | 433 | 0x000-0x1b0, no gaps | 433 | `ntdll.dll` |
| win32k (windows, input, GDI, D3D kernel) | 245 | 0x1000-0x10f4, no gaps | 126 | `gdi32.dll`, `minuser.dll`, `dcomp.dll` |

Imported from `ntdll.dll` by early processes: `smss.exe` 65 system calls, `csrsrv.dll` 44,
`wininit.exe` 23, `kernelbase.dll` 168. These are lower bounds: `ntdll.dll`'s own start-up code
makes calls too.

So boot does not need all 678 calls at once. It also needs things that are not system calls: the
registry, the object namespace, ALPC messaging between processes, loader and process start-up
structures, and a shared user data page. Those are likely the larger part of the work.

## Graphics

- No WARP software renderer anywhere in the image.
- `D3D11.DLL` uses a vendor driver, `qcdx11um8626.dll` (Adreno). That is the seam: keep
  Microsoft's `D3D11.DLL` and write our own driver under it that draws with Vulkan, plus the
  `D3DKMT*` kernel calls in `gdi32.dll`. The alternative, emulating Adreno, is far larger.

## Next: first process (milestone 3)

`smss.exe` is the only program that imports nothing but `ntdll.dll`, and it does far more than
run and exit. Start with a tiny native test program of our own against the image's real
`ntdll.dll`, then move to `smss.exe`.

Unnamed win32k calls might be named from Microsoft's public debug symbols. That is a download
not yet made.
