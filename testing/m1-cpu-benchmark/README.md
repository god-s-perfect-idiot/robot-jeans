# Milestone 1: CPU speed

Question: how much slower is 32-bit ARM code under a translator, on a real phone?

## Build and run

    ./build.sh apk     # out/robotjeans-m1.apk
    ./build.sh host    # command-line version for an Apple silicon Mac
    adb install -r out/robotjeans-m1.apk
    adb shell am start -n org.robotjeans.m1/.MainActivity
    adb logcat -s RobotJeans

Tools live in `.toolchain/` at the repository root (mounted at `/Volumes/rjtools`; see
`tools/setup-toolchain.sh`), because samdisk is
ExFAT and cannot hold the NDK's symlinks. The Android platform 35 and build-tools 35.0.0
already installed on the Mac are used read-only.

| Tool | Version |
|---|---|
| Android NDK | r27d (SHA-1 matched Google's listing) |
| CMake + Ninja | Google package 3.31.6 (SHA-1 matched) |
| dynarmic | [azahar-emu/dynarmic](https://github.com/azahar-emu/dynarmic) at `a466015`, 0BSD, with its bundled libraries |
| Boost headers | 1.88.0 (SHA-256 matched) |

## Results, 2027-01-01

Galaxy S24 (SM-S921E, Snapdragon SM8650, Android 17, 4 KB pages, 64-bit only). Times in ms,
best of 5, from the second of two runs. The multiplier is against the same C code built for arm64.

| Kernel | Native | Translated, fastmem | Translated, page table |
|---|---|---|---|
| integer | 14.4 | 22.3 (1.6x) | 22.3 (1.5x) |
| copy | 1.8 | 24.2 (13.4x) | 27.1 (15.0x) |
| chase | 49.3 | 59.4 (1.2x) | 66.7 (1.4x) |
| float | 9.4 | 107.4 (11.4x) | 115.2 (12.3x) |
| branch | 37.5 | 105.1 (2.8x) | 116.9 (3.1x) |
| calls | 15.8 | 53.1 (3.4x) | 58.1 (3.7x) |
| sort | 22.3 | 53.7 (2.4x) | 62.2 (2.8x) |
| **geometric mean** | | **3.50x** | **3.84x** |

- All translated checksums matched native.
- The first run gave means of 3.61x and 3.85x. Float varied most (15.9x, then 11.4x).
- Relaxed floating-point modes made no consistent difference.
- A Mac (Apple M3) gave 3.03x and 3.26x.
- The page table, needed for 16 KB-page phones, costs about 10% here.

## Against a Lumia (estimate, not measured)

Published Geekbench 5 single-core scores: about 150 for a
[Snapdragon 800 phone](https://browser.geekbench.com/v5/cpu/5896253) (the Lumia 930's
chip) and about 1,580 for a Snapdragon 8 Gen 2, one generation older than the S24's chip. That is
roughly a 10x gap. Divided by a 3.5x slowdown, translated code on the S24 would run about 2 to 3
times as fast as on a Lumia 930 for typical integer work, and about level for float and copying.

## What this does not show

- These are small loops. Windows runs far more code, so translation time and cache misses will
  matter more.
- Graphics, system calls and threads are not tested.
- Only one phone, a fast one. A phone a third as fast would be near or below the Lumia.
- Why `copy` and `float` are so slow has not been investigated. The native build may be
  vectorising the copy. Native thunks for `memcpy` and `memset` are an option later.
