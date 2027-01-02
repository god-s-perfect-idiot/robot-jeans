# Robot Jeans: Your Android can now wear Lumia Denim.

Robot Jeans is an experiment to run Windows Phone 8.1 (Lumia Denim) on an ordinary Android phone.
The target is an ordinary Android app: no root, no virtual machine, nothing to flash. You supply
your own Windows Phone 8.1 firmware image, and the app runs it.

The goal is close to stock speed. Emulating the whole phone, including the kernel, is allowed if it
gets there. The design choice so far is not to do that (see [How it works](#how-it-works)).

> **Status (2027-01-02):** four of six milestones are done. Microsoft's unchanged `smss.exe` starts
> `csrss.exe` on our kernel, inside an Android app, and the boot goes on to `services.exe`,
> `lsass.exe` and several service hosts. Test programs of ours draw to the screen, including a
> Direct3D triangle that samples a texture, loops in the pixel shader, blends and depth-tests; Windows itself does not yet draw. Read [Status](#status) before judging the project.

---

## Contents

- [What it is, and what it is not](#what-it-is-and-what-it-is-not)
- [Status](#status)
- [How it works](#how-it-works)
- [Choice of Windows Phone build](#choice-of-windows-phone-build)
- [Repository layout](#repository-layout)
- [Building and running](#building-and-running)
- [Results so far](#results-so-far)
- [Milestones](#milestones)
- [Known limits and unknowns](#known-limits-and-unknowns)
- [Rules for this project](#rules-for-this-project)
- [Legal and firmware](#legal-and-firmware)
- [Related projects](#related-projects)
- [Further reading](#further-reading)

---

## What it is, and what it is not

**It is:**

- A research project that asks whether a phone can run WP8.1 code fast enough, using only the
  normal Android app model.
- A set of small, measured milestones. Each one tests a risky assumption and can fail.
- Written from scratch. The code is ours; the Windows binaries are the user's own copies.

**It is not (yet):**

- A working phone. There is no Start screen, no touch input, no sound, no networking, and no
  phone calls.
- A way to install Windows onto a phone, or to change its firmware.
- Affiliated with or endorsed by Microsoft, Nokia or Lumia. Those names appear only to identify
  the firmware that the user supplies.

## Status

| # | Milestone | State | Evidence |
|---|---|---|---|
| 1 | CPU speed: translated ARM32 code on a phone | Done | Geometric mean 3.5x slower than native (S24). [Notes](testing/m1-cpu-benchmark/README.md) |
| 2 | Unpack the image and size the work | Done | 15,492 files extracted; 678 system calls catalogued. [Notes](testing/m2-unpack/README.md) |
| 3 | First Windows process | Done | A native test program runs to exit on the real `ntdll.dll`. [Notes](testing/m3-first-process/README.md) |
| 4 | Session start: `smss.exe` starts `csrss.exe` | Done | Also on the S24, and on into `services.exe`, `lsass.exe` and the service hosts. [Notes](testing/m4-session-start/README.md) |
| 5 | First pixel: a Windows component draws to the Android screen | Partly | Programs of ours draw, including a depth-tested Direct3D triangle whose pixel shader loops, on the Mac and the S24; no Windows component draws yet. [Notes](testing/m5-first-pixel/README.md) |
| 6 | Start screen | Not started | |

Milestones 5 and 6 are much larger than the ones before them. No schedule is given.

## How it works

Two approaches were considered in [docs/DESIGN.md](docs/DESIGN.md):

| | A. Emulate the whole phone | B. User-mode NT kernel plus CPU translator |
|---|---|---|
| Runs unchanged | Everything, including the NT kernel | Windows user-mode files |
| We write | CPU, memory unit, SoC, storage, display, touch, GPU | NT and win32k system calls, driver-facing behaviour, graphics bridge |
| Speed | Every kernel and user instruction translated, plus memory emulation. Graphics probably in software | Only user code is translated. Kernel work and graphics run as native Android code |
| Main risk | Undocumented Snapdragon hardware | A very large, mostly undocumented system-call surface |

**Choice: B.** Approach A conflicts with the speed goal. The cost of B is that the stock kernel and
bootloader do not run. Our kernel replaces them.

The planned pipeline for B:

1. **Import.** Read the user's FFU (a Windows Phone firmware image), unpack its partitions and
   registry hives into app storage.
2. **CPU.** WP8.1 is 32-bit ARM. Its code is translated to ARM64 with a JIT. The current
   experiments use [dynarmic](https://github.com/azahar-emu/dynarmic) (a fork at a pinned commit).
   The translator is a library choice, not a commitment.
3. **System calls.** The translator hands every `svc` instruction to our kernel, which answers it.
   Because we own the CPU loop, no trapping tricks are needed.
4. **Boot.** Start at the session manager (`smss.exe`) and let Windows start its own processes.
5. **Processes.** All guest processes live inside one Android process, each with its own 32-bit
   address space. This avoids Android's limit on child processes. Guest pages are 4 KB, so phones
   with 16 KB pages need a software page table.
6. **Graphics.** Keep Microsoft's `D3D11.DLL` and write our own vendor-style driver under it,
   drawing with Vulkan. The image has no software renderer (WARP), so this is required before any
   3D composition can appear.

In short: the Windows user-mode files run unchanged, and our code supplies the kernel they call.

## Choice of Windows Phone build

- **Build:** 8.10.15148.160 (Update 2), the final WP8.1 release.
- **Donor phone:** Lumia 640 XL, which received that build officially. The firmware file in this
  repository reports itself as RM-1074 (Lumia 640 LTE); see [the unpacking notes](testing/m2-unpack/README.md).
- The donor's chip barely matters, because its drivers and kernel are replaced. Its screen size
  (720p) does affect layout and assets.
- Lumia 930 was rejected: its Update 2 build was only an Insider preview.

## Repository layout

```
kernel/     The user-mode NT kernel: objects, processes, memory, registry, files, ports
app/        The Android app and build.sh, which also builds a Mac command-line runner
tools/      Firmware unpacker, NTFS reader, system-call lister, disassembly helper, toolchain setup
testing/    One folder per milestone with its results, and our own test programs
docs/       Design notes and the system-call catalogue
firmware/   Your own FFU goes here (not in the repository)
```

## Building and running

The build scripts currently need macOS on Apple silicon, an Android SDK (platform 35, build-tools
35.0.0), a JDK and Python 3.

```bash
tools/setup-toolchain.sh          # once: NDK r27d, CMake, Boost headers, dynarmic
app/build.sh                      # the app (app/out/robotjeans.apk) and the Mac runner
```

Unpack your own firmware (see [the notes](testing/m2-unpack/README.md)):

```bash
E=/Volumes/rjtools/extract
python3 -I tools/ffu.py firmware/RM-1074_*.ffu $E MainOS
python3 -I tools/ntfs.py $E/MainOS.img $E/MainOS
```

Boot it, on the Mac or on a phone with USB debugging:

```bash
/Volumes/rjtools/build-robotjeans/host/rjrun --trace /Volumes/rjtools/extract/MainOS smss.exe
adb install -r app/out/robotjeans.apk
adb push /Volumes/rjtools/extract/MainOS/Windows /sdcard/Android/data/org.robotjeans/files/volume/
adb shell am start -n org.robotjeans/.MainActivity
```

## Results so far

**Milestone 1, CPU translation** (Galaxy S24, Snapdragon 8 Gen 3, Android 17, 4 KB pages).
Times are relative to the same code built natively for ARM64:

| Kernel | Slowdown |
|---|---|
| integer | 1.6x |
| chase | 1.2x |
| branch | 2.8x |
| calls | 3.4x |
| sort | 2.4x |
| copy | 13.4x |
| float | 11.4x |
| **Geometric mean** | **3.5x** (3.8x with the page table used on 16 KB-page phones) |

An estimate from published benchmark scores, not a measurement, suggests translated code on a
recent flagship could match or beat a Lumia 930 on integer work. Slow phones would not. See
[the benchmark notes](testing/m1-cpu-benchmark/README.md) for the full table and what it does not show.

**Milestone 2, firmware image:**

- 15,492 files, 2,895 directories, 1.55 GB, extracted with no failures.
- 433 NT kernel system calls and 245 win32k calls, with their numbers. 126 of the win32k names are
  known.
- No software renderer in the image, which means our own graphics driver is required.

**Milestone 3, first process** (Galaxy S24 app and Apple M3 command line):

```
[guest] Hello from Windows on ARM32: heap sum 60300, new memory reads 60300
```

The program is ours. It imports only `ntdll.dll`, and it runs with 27 system calls in about 67 ms
on the phone. The loader code that runs before it is Microsoft's, unchanged.

## Milestones

Each milestone can fail, and a failure changes the plan.

1. **CPU speed.** Does translated 32-bit ARM code run fast enough on a phone? *Done.*
2. **Unpack.** Turn the FFU into a file tree and list every system-call stub, to size the work.
   *Done.*
3. **First process.** A small native program runs to exit on Android, on the image's own
   `ntdll.dll`. *Done.*
4. **Session start.** `smss.exe` starts `csrss.exe`. *Done.*
5. **First pixel.** A Windows component draws to the Android screen.
6. **Start screen.**

## Known limits and unknowns

What the current code fakes or lacks is listed in
[the milestone 4 notes](testing/m4-session-start/README.md#shortcuts-that-will-need-replacing). The
largest gaps: a partial window system (`win32k`), graphics limited to a Direct3D clear, no security
checks, a read-only `C:` drive (the next blocker),
and no exception delivery to guest code. Graphics can clear a swap-chain target and draw a
depth-tested triangle that samples a texture with shader model 4 programs, including a
loop in the pixel shader. Most shader instructions are not done yet.

Open questions:

- Which of the 678 system calls boot actually needs.
- Which kernel-mode drivers the shell depends on.
- How the graphics user-mode driver can be replaced.
- Whether code-signing or licensing checks in user mode object to our kernel.
- Whether the win32k calls can be named from public debug symbols.

Boot needs more than system calls. It also needs the registry, the object namespace, ALPC,
process start-up structures and the shared user data page. Those may be the larger part of the
work.

## Rules for this project

- **From scratch.** No code is copied. GPL kernel sources (such as WinDroid and PocketNT) are not
  read while writing ours, so that no one can argue the code was derived from them.
- **No Microsoft files** in the repository or the app. The user supplies the FFU and copies the
  few DLLs the test program needs from their own image.
- **Measure before claiming.** Each result is recorded with its hardware and its caveats.

## Legal and firmware

- Windows Phone, Lumia and the Microsoft and Nokia names belong to their owners. This project is
  not affiliated with them.
- The repository contains no Windows Phone firmware, DLLs or other Microsoft binaries. The
  firmware used for testing is the user's own copy.
- Check the checksum of any firmware copy you use. The firmware tool verifies the file's hash table
  and catalog signature, but the signature chain has not been checked against a trusted root, so
  it shows self-consistency, not origin.
- The tool image in `.toolchain/` and the firmware in `firmware/` are kept out of git by
  [.gitignore](.gitignore).

## Related projects

Descriptions come from the projects' own pages or search summaries. None has been run in this
project.

| Project | What it is | Use to us |
|---|---|---|
| [WinDroid](https://github.com/WindySha/WinDroid) | Windows 10 Mobile ARM64 on Android through a user-mode NT kernel, with 32-bit apps translated by dynarmic (GPL-3.0) | Shows that approach B can reach a phone shell. Not read while writing our code |
| [PocketNT](https://github.com/everettjf/PocketNT) | The ARM64 user-mode NT kernel that WinDroid builds on (GPL-3.0) | Same as above |
| [wp81qemu](https://github.com/northskysl/wp81qemu) | The x86 SDK emulator image of WP8.1 booting on QEMU/KVM | A reference for correct behaviour on a PC. Needs KVM, so not for the app |
| [wpx-in-web](https://github.com/Chinmay-KB/wpx-in-web) | The same x86 image in a browser through v86 | Evidence that software-emulated WP8.1 is slow |
| [windows10m](https://github.com/Blai234/windows10m) | Windows 10 Mobile on an emulated ARM32 board; stops in the boot loader | Shows how hard full emulation (approach A) is |
| [mi4-wp81](https://github.com/namvunhatle/mi4-wp81) | Builds a WP8.1 image for the Xiaomi Mi 4 | Native flashing, not an app |

## Further reading

- [docs/DESIGN.md](docs/DESIGN.md): options, unknowns, milestones and rules.
- [testing/](testing/README.md): what each milestone showed, and what it did not.
