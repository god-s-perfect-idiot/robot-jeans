# Milestone 4: session start

Microsoft's `smss.exe`, unchanged, starts `csrss.exe` on our kernel. The same boot goes on to
start the service processes: about 127,000 system calls on the Mac, and about 125,700 on a Galaxy
S24.

## How far the boot gets

| Process | State |
|---|---|
| `smss.exe` (master) | Running |
| `BootPrep.exe` | Exits with an error. It writes to the data partition, which we do not support |
| `smss.exe` (session 0) | Does its job and exits cleanly |
| `csrss.exe`, `wininit.exe`, `services.exe`, `lsass.exe` | Running |
| `svchost.exe` | Most groups start; each keeps running or exits cleanly |
| `svchost.exe -k WPNoNetwork` | Crashes: its power notification service cannot create a folder on the read-only volume, is unloaded, and is then called |
| `nvupdater.exe` | Aborts |

Then every thread is waiting.

### The policy query

While setting up COM security, `combase.dll` asks for a licence value through
`NtQuerySystemInformation` class 134, in a form that differs every time. Service hosts used to give
up here. We do not write replies to it. The image's own kernel, `NTOSKRNL.EXE`, has the routine
that answers, so [`kernel/ntoskrnl.cpp`](../../kernel/ntoskrnl.cpp) loads that file into a private
address space and calls it, after handing it the image's `ProductPolicy` registry value as Windows
does at start-up. The few kernel services the routine needs (memory, sections, a counter) are
ours. Some requests come back as `c000a283`; that is the routine's own answer.

## The screen

No Windows component has drawn yet. The phone's compositor, `MobileUI.exe`, started once the boot
has settled (`rjrun --add rjumd.dll --then MobileUI.exe`), now gets into Microsoft's UI renderer,
`UIXRender.dll`. It stops there when it connects to an RPC service of `powernotif.dll`, which is
not listening because of the crash above. A writable `C:\Data` is the next thing needed.

## Debugging

`rjrun --trace` prints every system call. `rjrun --watch PROCESS[:MODULE[:VALUE]]` single-steps a
process and logs each call returning into a module, with the value returned, which is how failures
that never reach the kernel were found. `tools/dis.py` disassembles a DLL at an address.

## Layout

- `kernel/`: the user-mode NT kernel.
- `app/`: the Android app and `build.sh [host|apk]`.
- `testing/programs/`: our test program.
- `tools/dis.py`: disassembles a Windows DLL at an address.

## Run it

    app/build.sh            # Mac runner and APK
    /Volumes/rjtools/build-robotjeans/host/rjrun --trace <volume> smss.exe
    adb install -r app/out/robotjeans.apk
    adb push <volume>/Windows /sdcard/Android/data/org.robotjeans/files/volume/
    adb shell am start -n org.robotjeans/.MainActivity          # boots smss.exe
    adb shell am start -n org.robotjeans/.MainActivity --es program hello.exe

Copy the whole `Windows` directory: with only `system32` the RPC service crashes.

`<volume>` is the directory `tools/ntfs.py` extracted. Force-stop the app before starting it again.

## Shortcuts that will need replacing

- One host thread runs every guest thread in turn.
- No security: every access and privilege check succeeds, and every process is the system account.
  A token made by the security authority keeps its groups, and nothing else.
- A fault or abort ends its process: there is no exception dispatch.
- The C: volume is read only. The registry changes in memory and is not saved.
- A service with an account of its own runs as the system: logging the account on fails.
- Inherited handles: a child that asks gets all of its parent's handles.
- ALPC covers connect, accept, send, receive, reply, late replies and a client's shared view. No
  handle passing or port-closed notices. The power manager's port accepts and says nothing. The security monitor's side of its handshake with `lsass.exe` is faked, and every command sent
  to it succeeds.
- Asynchronous I/O, APCs and kernel-raised guest exceptions are missing.
- Kernel drivers are not run; loading one just reports success.
- The crypto driver answers only random numbers, change registration and "which provider".
- Named pipes can be created by a server but not used. Mailslots and the console driver
  do not work.
- Some calls only report success; see the lists in `sys_object.cpp` and `sys_process.cpp`.
- Page protections are not enforced.
