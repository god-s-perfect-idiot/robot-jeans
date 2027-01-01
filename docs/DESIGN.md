# Robot Jeans: design notes

Written 2027-01-01 from web research. Nothing here has been built or measured yet.

## Goal

An ordinary Android app (no root, no VM) that takes a Windows Phone 8.1 image supplied by the user and boots it to the Start screen, at close to stock speed. Emulation is allowed.

## Two ways to do it

| | A. Emulate the whole phone | B. User-mode NT kernel + CPU translator |
|---|---|---|
| What runs unchanged | Everything, including the NT kernel | Windows user-mode files |
| What we write | CPU, memory unit, SoC, storage, display, touch, GPU | NT and win32k system calls, drivers' user-facing behaviour, graphics bridge |
| Speed | Every kernel and user instruction is translated, plus memory-unit emulation. Graphics are likely software | Only user code is translated. Kernel work and graphics run as native Android code |
| Main risk | Undocumented Snapdragon hardware | Very large, mostly undocumented system call surface |

**Recommendation: B.** A conflicts with "close to stock performance". The cost of B is that the stock kernel and bootloader do not run.

## How B would work

1. **Import.** Read the user's FFU, unpack its partitions and registry hives into app storage.
2. **CPU.** WP8.1 is 32-bit ARM. Translate it to ARM64 with a JIT. [dynarmic](https://github.com/lioncash/dynarmic) is a candidate library (check its current state and licence). This works the same on 64-bit-only phones. Running 32-bit code directly on phones that still support it is a possible later optimisation.
3. **System calls.** The translator reports each system call to our kernel, which answers it. No trapping tricks are needed because we own the CPU loop.
4. **Boot.** Start at the session manager (`smss.exe`) and let Windows start its own processes.
5. **Processes.** Keep all guest processes inside one Android process, each with its own 32-bit address space. This avoids Android's limit on child processes. Guest pages are 4 KB, so 16 KB-page Android phones need a software page table.
6. **Graphics.** Keep Microsoft's `D3D11.DLL` and write our own driver under it, drawing with Vulkan. The image has no WARP software renderer (found in milestone 2), so this is required before anything 3D-composited appears.

## Which WP8.1

- **Build: 8.10.15148.160 (Update 2)**, listed as the [final release](https://en.wikipedia.org/wiki/Windows_Phone_8.1).
- **Donor phone: Lumia 640 XL.** It [received that build officially](https://allaboutwindowsphone.com/flow/item/20723_The_Lumia_640640_XL_get_a_comm.php).
- **Not the Lumia 930**, although it is the stronger phone. I found it with Denim 8.10.14234 (from a fan list) and with Update 2 only as an [Insider preview](https://www.windowscentral.com/lumia-930-users-can-grab-windows-phone-81-update-2-windows-insider-app).
- The donor's chip barely matters, because its drivers and kernel are replaced. Its screen size (720p) does affect layout and assets. Test whether the image can be told to lay out at 1080p.

Speed comes from the Android phone. A recent flagship is much faster than any Lumia, which leaves room for translation overhead. Older and budget phones may fall well short of stock. Milestone 1 measures this.

## Other projects

Descriptions are the projects' own or search summaries. None was run or checked.

| Project | What it is | Use to us |
|---|---|---|
| [WinDroid](https://github.com/WindySha/WinDroid) / [windroid.org](https://windroid.org/) | Windows 10 Mobile ARM64 on Android through a user-mode NT kernel; 32-bit apps translated with dynarmic; GPL-3.0 | Shows that approach B can reach a phone shell. windroid.org is an unofficial site |
| [PocketNT](https://github.com/everettjf/PocketNT) | The ARM64 user-mode NT kernel WinDroid builds on; listed as GPL-3.0 | ARM64 only as far as found |
| [wp81qemu](https://github.com/northskysl/wp81qemu) | The x86 SDK emulator image of WP8.1 Update 1 booting to Start on QEMU/KVM | A reference for correct behaviour on a PC. It needs KVM, so not for the app |
| [wpx-in-web](https://github.com/Chinmay-KB/wpx-in-web) | The same x86 image in a browser through v86; slow | Evidence that software-emulated, software-rendered WP8.1 is slow |
| [windows10m](https://github.com/Blai234/windows10m) | Windows 10 Mobile FFU on an emulated ARM32 board; stops in the boot loader | Shows how hard approach A is |
| [mi4-wp81](https://github.com/namvunhatle/mi4-wp81) | Builds a WP8.1 image for the Xiaomi Mi 4 from Lumia 930 files | Native flashing, not an app |
| [OQ-creator-byte-TO/d](https://github.com/OQ-creator-byte-TO/d) | QEMU-based phone app; says no Lumia image is verified | Little |

## Rules for this project

- **From scratch.** Do not copy code. Also avoid reading GPL kernel source (WinDroid, PocketNT) while writing ours, so that no one can argue it was derived.
- **No Microsoft files** in the repository or the app. The user supplies the FFU.

## Milestones

Each one can fail, and a failure changes the plan.

1. **CPU speed.** An Android app runs a small ARM32 benchmark through the translator. Compare with published Lumia-class results. **Done:** about 3.5x slower than native on a Galaxy S24; see [the results](../testing/m1-cpu-benchmark/README.md).
2. **Unpack.** A desktop tool turns an FFU into a file tree and lists every system call stub in `ntdll.dll` and the win32k user libraries. This sizes the work. **Done:** 433 NT and 245 win32k calls; see [the notes](../testing/m2-unpack/README.md).
3. **First process.** A small native program runs to exit on Android, on the image's `ntdll.dll`. **Done:** see [the notes](../testing/m3-first-process/README.md).
4. **Session start.** `smss.exe` starts `csrss.exe`. **Done:** see [the notes](../testing/m4-session-start/README.md).
5. **First pixel.** A Windows component draws to the Android screen.
6. **Start screen.**

Milestones 4 to 6 are much larger than 1 to 3. No schedule is given until milestone 2 has sized them.

## Unknowns

- Which of the 678 system calls boot needs.
- Which kernel-mode drivers the shell depends on.
- How the graphics user-mode driver can be replaced.
- Whether code signing or licensing checks in user mode object to our kernel.
- Where to get a trustworthy FFU. Microsoft's [download routes are reported as retired](https://lumiadb.com/guide-viewer?post=how-to-flash-firmware-wpinternals); verify the checksum of any copy.
