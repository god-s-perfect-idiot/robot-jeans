# Milestone 3: a first Windows process

Our own kernel loads the image's real `ntdll.dll` and a native ARM32 program, and the program
runs to exit inside an Android app.

## Result, 2027-01-01

| Where | Output | System calls | Time |
|---|---|---|---|
| Galaxy S24 (app) | exit status 0 | 27 (13 different) | 67 ms |
| Apple M3 (command line) | exit status 0 | 27 | 43 ms |

    [guest] Hello from Windows on ARM32: heap sum 60300, new memory reads 60300

The program (`testing/programs/hello.c`) is ours. It imports only `ntdll.dll` and uses the Windows heap,
string formatting and virtual memory. The loader initialisation that runs before it is
Microsoft's code, unchanged.

## Build and run

The kernel has since moved to `kernel/` and the app to `app/`. The test program is
[`../programs/hello.c`](../programs/hello.c); [the milestone 4 notes](../m4-session-start/README.md)
show how to run it on the current kernel.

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
