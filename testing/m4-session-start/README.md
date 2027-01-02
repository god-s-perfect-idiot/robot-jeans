# Milestone 4: session start

Microsoft's `smss.exe`, unchanged, starts `csrss.exe` on our kernel. Work has since carried the
same boot further: on the Mac it now makes about 76,000 system calls (160 different) and starts
service processes. A Galaxy S24 gets to the same point, in about 28 seconds.

## How far the boot gets

| Process | State |
|---|---|
| `smss.exe` (master) | Running |
| `BootPrep.exe` | Exits with an error. It writes to the data partition, which we do not support |
| `smss.exe` (session 0) | Does its job and exits cleanly |
| `csrss.exe`, `wininit.exe`, `lsass.exe` | Running |
| `services.exe` | Running and starting services |
| `svchost.exe` (`DcomLaunch`, `RPCSS`) | Running, with several services each |
| `svchost.exe` (most other groups) | Exit with an error while COM sets up its security |
| `OEMServiceHost.exe` | Running |
| `nvupdater.exe`, `InBoxPowerWDSvc.exe` | Abort themselves |

Then every thread is waiting. **Blocked:** while setting up COM security, `combase.dll` asks the
kernel for a policy value (`NtQuerySystemInformation` class 134) over an encrypted exchange that is
part of Windows' software protection. Each request differs, so no fixed reply works. We do not
implement it, and the other service hosts give up.

No screen output yet. We tried going around the blocked services by starting the phone's
compositor, `MobileUI.exe`, ourselves once the boot has settled (`rjrun --then MobileUI.exe`, or
`--es then MobileUI.exe` on the phone). It connects to the window system, is told the screen is
720x1280, starts its drawing engine (`dwmcore.dll`) and creates a composition connection and
channel. It then sets up COM security itself, which makes the same encrypted policy query as the
services, and exits. So this route is blocked at the same place.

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
- Inherited handles: a child that asks gets all of its parent's handles.
- ALPC covers connect, accept, send, receive, reply, late replies and a client's shared view. No
  handle passing or port-closed notices. The power manager's port accepts and says nothing. The security monitor's side of its handshake with `lsass.exe` is faked, and every command sent
  to it succeeds.
- Asynchronous I/O, APCs and kernel-raised guest exceptions are missing.
- Kernel drivers are not run; loading one just reports success.
- The crypto driver answers only random numbers, change registration and "which provider".
- Named pipes can be created by a server but nothing can connect. Mailslots and the console driver
  do not work.
- Some calls only report success; see the lists in `sys_object.cpp` and `sys_process.cpp`.
- Page protections are not enforced.
