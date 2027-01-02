# Milestone 5: first pixel

**Partly done.** Programs of ours draw to the Android screen, including one that clears a
Direct3D render target on the phone's GPU. No Windows component draws yet, which is what the
milestone asks for.

## What works

[`draw.exe`](../programs/draw.c) is an ARM32 Windows program that runs after the normal boot. It
paints 720x1280 frames into its own memory and shows them with the DirectX kernel calls
(`D3DKMT...`) in the image's unchanged `gdi32.dll`. That library has no classic drawing functions
on a phone, so these calls are the layer a Windows graphics driver sits on. Our kernel answers
four of them: list the adapters, create a device, create a surface, present it.

| | Frames a second |
|---|---|
| Galaxy S24, on screen | 60 (the display's pace) |
| Galaxy S24, without the time spent showing frames | about 231 |
| Apple silicon Mac, frames not shown | about 1,400 |

The frames are a gradient, a few letters and a square, filled by the processor: 300 of them. This
measures translated code writing memory. It says nothing about the GPU.

## Run it

    rjrun --add draw.exe --then draw.exe --screen frame.ppm <volume> smss.exe
    adb shell am start -n org.robotjeans/.MainActivity --es then draw.exe

On the phone the log gives way to the screen; `adb logcat -s RobotJeans` still has it. Drawing
starts about half a minute after launch, once the boot has settled. Force-stop the app before
starting it again.

## Direct3D 11 with our own driver

[`gpu.exe`](../programs/gpu.c) asks the image's unchanged `D3D11.DLL` for a device. The runtime
asks the kernel which display driver to load, and we name ours,
[`rjumd.dll`](../programs/rjumd.c). The driver refuses the 11.x interface, accepts the 10.0 one,
and fills the device's function table. **`D3D11CreateDevice` succeeds, at feature level 10.1.**
While setting up, the runtime still calls stand-ins for device functions 4, 27, 29, 33-35, 73,
74, 76, 77, 79, 80, 89, 90, 96 and 97 (places in `D3D10DDI_DEVICEFUNCS`). Function 95 is now
`CheckFormatSupport`.

The program then creates a 720x1280 `R8G8B8A8_UNORM` texture, a render-target view of it, and
clears that target 300 times, from denim blue to orange. The driver carries those requests to
the kernel with our own call `RjGraphics`. On the Mac the kernel fills ordinary memory. On the
phone it uses OpenGL ES 3: each target is a texture and framebuffer, and showing one blits it to
the window.

There is no swap chain yet. Until the driver grows DXGI present, a flush shows the last
screen-sized target that was cleared.

| | Frames a second |
|---|---|
| Galaxy S24, on screen | 60 (the display's pace); last frame RGB 232, 163, 61 |
| Galaxy S24, without the time spent showing frames | about 5,800 |
| Apple silicon Mac, frames not shown | about 7,200 |

The phone log has `GPU: Adreno (TM) 750, OpenGL ES 3.2 ...`. `draw.exe` still presents after
this change: it locks the same kind of window with the processor, `gpu.exe` uses EGL.

    rjrun --add gpu.exe --add rjumd.dll --then gpu.exe --screen frame.ppm <volume> smss.exe
    adb shell am start -n org.robotjeans/.MainActivity --es then gpu.exe

Next: real swap chains, buffers and textures, draws, then a DXBC shader translator.

## What is missing

- Any Windows component drawing. The compositor stops before that (see
  [milestone 4](../m4-session-start/README.md)).
- Swap chains, buffers, shaders and draws. The driver can clear a 2D render target and show it.
- Surfaces the kernel allocates, locking, more than one surface, clipping rectangles, vsync events.
