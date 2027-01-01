# Milestone 4: session start

Microsoft's `smss.exe`, unchanged, starts `csrss.exe` on our kernel, on the Mac and in the app on
a Galaxy S24 (2.6 s there, 799 system calls, 90 different).

## What the boot does now

| Process | How far it gets |
|---|---|
| `smss.exe` (master) | Runs its initialisation, creates `\KnownDlls`, starts its message port |
| `BootPrep.exe` | Runs and exits with an error (`c0000034` on the phone, `c00000bb` on the Mac). It tries to write to the data partition, which we do not support |
| `smss.exe` (session 0) | Connects back to the master, starts the next two |
| `csrss.exe` | Loads `basesrv` and `winsrv`, creates its ports, waits for requests |
| `wininit.exe` | Starts, then exits with `c0000008` (invalid handle). **Next problem to solve** |

No screen output yet. `win32k` (windows, drawing, input) is not started at all.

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
- No security: every access succeeds, and every process runs as the system account.
- The C: volume is read only. The registry changes in memory and is not saved.
- Inherited handles: a child that asks gets all of its parent's handles.
- ALPC covers connect, accept, send, receive and reply. No shared views, handle passing or
  port-closed notices.
- Asynchronous I/O, APCs and guest exception delivery are missing.
- Named pipes, mailslots and the console driver do not work.
- Some calls only report success; see the lists in `sys_object.cpp` and `sys_process.cpp`.
- Page protections are not enforced.
