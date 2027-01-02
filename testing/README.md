# Testing

One folder per milestone, with what was measured or shown, on what hardware, and what it does not
show. Code that only one milestone needs lives in its folder; everything later milestones build on
is in `kernel/`, `app/` and `tools/`.

| Folder | Question | Answer |
|---|---|---|
| [m1-cpu-benchmark](m1-cpu-benchmark/README.md) | Is translated ARM32 fast enough? | About 3.5x slower than native on a Galaxy S24 |
| [m2-unpack](m2-unpack/README.md) | How big is the job? | 433 NT and 245 win32k system calls |
| [m3-first-process](m3-first-process/README.md) | Can our kernel run `ntdll.dll`? | Yes, with a test program of ours |
| [m4-session-start](m4-session-start/README.md) | Does `smss.exe` start `csrss.exe`? | Yes, and on to the service processes |
| [m5-first-pixel](m5-first-pixel/README.md) | Can a Windows program draw on the phone? | Ours can, at 60 frames a second, including a GPU clear |

`programs/` holds our own Windows test programs.
