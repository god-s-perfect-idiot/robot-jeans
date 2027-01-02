# Milestone 5: first pixel

**Partly done.** A Windows program of our own draws to the Android screen. No Windows component
does yet, which is what the milestone asks for.

## What works

[`draw.exe`](../programs/draw.c) is an ARM32 Windows program that runs after the normal boot. It
paints 720x1280 frames into its own memory and shows them with the DirectX kernel calls
(`D3DKMT...`) in the image's unchanged `gdi32.dll`. That library has no classic drawing functions
on a phone, so these calls are the layer a Windows graphics driver sits on. Our kernel answers
four of them: list the adapters, create a device, create a surface, present it.

| | Frames a second |
|---|---|
| Galaxy S24, on screen | 60 (the display's pace) |
| Galaxy S24, without the time spent showing frames | about 246 |
| Apple silicon Mac, frames not shown | 700 to 900 |

The frames are a gradient, a few letters and a square, filled by the processor: 300 of them. This
measures translated code writing memory. It says nothing about the GPU.

## Run it

    rjrun --add draw.exe --then draw.exe --screen frame.ppm <volume> smss.exe
    adb shell am start -n org.robotjeans/.MainActivity --es then draw.exe

On the phone the log gives way to the screen; `adb logcat -s RobotJeans` still has it. Drawing
starts about half a minute after launch, once the boot has settled. Force-stop the app before
starting it again.

## Direct3D 11 with our own driver (started)

[`gpu.exe`](../programs/gpu.c) asks the image's unchanged `D3D11.DLL` for a device. The runtime
asks the kernel which display driver to load, and we name ours,
[`rjumd.dll`](../programs/rjumd.c). The driver refuses the 11.x interface, accepts the 10.0 one,
and fills the device's function table with numbered stand-ins. **`D3D11CreateDevice` succeeds, at
feature level 10.1.** While setting up, the runtime calls 17 of the stand-ins: device functions 4,
27, 29, 33-35, 73, 74, 76, 77, 79, 80, 89, 90 and 95-97 (places in `D3D10DDI_DEVICEFUNCS`).

Nothing is drawn: every function does nothing, and the phone's GPU is not used.

    rjrun --add gpu.exe --add rjumd.dll --then gpu.exe <volume> smss.exe
    adb shell am start -n org.robotjeans/.MainActivity --es then gpu.exe

Next: resources, a render target and a clear, carried out by the phone's GPU and shown on screen.

## What is missing

- Any Windows component drawing. The compositor stops before that (see
  [milestone 4](../m4-session-start/README.md)).
- A working graphics driver: ours draws nothing yet and does not use the phone's GPU.
- Surfaces the kernel allocates, locking, more than one surface, clipping rectangles, vsync events.
