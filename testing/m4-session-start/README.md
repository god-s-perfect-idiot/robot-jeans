# Milestone 4: session start

Microsoft's `smss.exe`, unchanged, starts `csrss.exe` on our kernel. Work has since carried the
same boot further, on the Mac and in the app on a Galaxy S24 (about 7 s there, 39,000 system
calls, 146 different).

## How far the boot gets

| Process | State |
|---|---|
| `smss.exe` (master) | Running |
| `BootPrep.exe` | Exits with an error. It writes to the data partition, which we do not support |
| `smss.exe` (session 0) | Does its job and exits cleanly |
| `csrss.exe` | Running, serving requests |
| `wininit.exe` | Running |
| `services.exe` | Running; has loaded its driver list and started a service host |
| `lsass.exe` | Running, with its security library initialised |
| `svchost.exe` | Running |

Then every thread is waiting. **Next:** find what `services.exe` and `svchost.exe` are waiting for,
so that the remaining services start.

No screen output yet. `win32k` (windows, drawing, input) has not been called at all.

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
    /Volumes/rjtools/build-app/host/rjrun --trace <volume> smss.exe
    adb install -r app/out/robotjeans.apk
    adb push <volume>/Windows/system32 /sdcard/Android/data/org.robotjeans/files/volume/Windows/
    adb shell am start -n org.robotjeans/.MainActivity          # boots smss.exe
    adb shell am start -n org.robotjeans/.MainActivity --es program hello.exe

`<volume>` is the directory `tools/ntfs.py` extracted. Force-stop the app before starting it again.

## Shortcuts that will need replacing

- One host thread runs every guest thread in turn.
- No security: every access and privilege check succeeds, and every process is the system account.
- The C: volume is read only. The registry changes in memory and is not saved.
- Inherited handles: a child that asks gets all of its parent's handles.
- ALPC covers connect, accept, send, receive, reply and a client's shared view. No handle passing
  or port-closed notices. The security monitor's side of its handshake with `lsass.exe` is faked, and every command sent
  to it succeeds.
- Asynchronous I/O, APCs and kernel-raised guest exceptions are missing.
- Kernel drivers are not run; loading one just reports success.
- The crypto driver answers only random numbers, change registration and "which provider".
- Named pipes can be created by a server but nothing can connect. Mailslots and the console driver
  do not work.
- Some calls only report success; see the lists in `sys_object.cpp` and `sys_process.cpp`.
- Page protections are not enforced.
