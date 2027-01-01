# Milestone 3: a first Windows process

Our own kernel loads the image's real `ntdll.dll` and a native ARM32 program, and the program
runs to exit inside an Android app.

## Result, 2027-01-01

| Where | Output | System calls | Time |
|---|---|---|---|
| Galaxy S24 (app) | exit status 0 | 27 (13 different) | 67 ms |
| Apple M3 (command line) | exit status 0 | 27 | 43 ms |

    [guest] Hello from Windows on ARM32: heap sum 60300, new memory reads 60300

The program (`guest/hello.c`) is ours. It imports only `ntdll.dll` and uses the Windows heap,
string formatting and virtual memory. The loader initialisation that runs before it is
Microsoft's code, unchanged.

## Build and run

    ./build.sh host     # Mac command-line runner and hello.exe, in /Volumes/rjtools/build-m3
    ./build.sh apk      # out/robotjeans-m3.apk
    /Volumes/rjtools/build-m3/host/rjrun --trace <image>/Windows/system32 <build>/hello.exe

The app holds no Microsoft files. Copy `ntdll.dll`, `c_1252.nls`, `c_437.nls` and `l_intl.nls`
(lower-case names) from your own image to `/sdcard/Android/data/org.robotjeans.m3/files/`.

`tools/dis.py` disassembles a DLL at a given address; the NDK's disassembler misreads code around
export symbols.

## What the kernel had to provide before the first instruction

- Both images mapped; PEB, TEB, stack, process parameters and shared user data filled in.
- The three code page tables, pointed to from the PEB.
- `ntdll`'s own entry in its unwind table. The table is not exported, so the kernel finds it by
  its empty shape.
- The TEB pointer in coprocessor 15, and a start in `LdrInitializeThunk`.

## What is faked or missing

These are enough for this program and not for Windows.

- Registry, object directory and files: every open reports "not found".
- Events, semaphores and mutants get a handle but do nothing. Waiting is not implemented.
- `NtSetInformation*`, `NtTraceEvent`, `NtClose` and `NtApphelpCacheControl` just succeed.
- One process and one thread. No ALPC, sections or APCs.
- Page protections are recorded but not enforced.
- No exception delivery to the guest: a fault stops the run.
- No image relocation, and the shared clock does not advance.
