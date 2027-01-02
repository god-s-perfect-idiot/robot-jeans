# Milestone 5: first pixel

**Partly done.** Programs of ours draw to the Android screen, including a Direct3D swap chain
that clears and a triangle drawn with shader model 4 programs. No Windows component draws yet,
which is what the milestone asks for.

## What works

[`draw.exe`](../programs/draw.c) is an ARM32 Windows program that runs after the normal boot. It
paints 720x1280 frames into its own memory and shows them with the DirectX kernel calls
(`D3DKMT...`) in the image's unchanged `gdi32.dll`. That library has no classic drawing functions
on a phone, so these calls are the layer a Windows graphics driver sits on. Our kernel answers
four of them: list the adapters, create a device, create a surface, present it.

| | Frames a second |
|---|---|
| Galaxy S24, on screen | 60 (the display's pace) |
| Galaxy S24, without the time spent showing frames | about 252 |
| Apple silicon Mac, frames shown | about 1,790 |
| Apple silicon Mac, frames not shown | about 2,120 |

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

The program then creates a window and a DXGI swap chain, takes the back buffer, makes a buffer
and a texture, and maps the dynamic ones. It creates a vertex shader, a pixel shader and an
input layout, clears the back buffer 300 times, from denim blue to orange, draws a yellow
triangle, and presents after each draw. The image's `D3D11.DLL` and `DXGI.DLL` open the
compositor's shared buffers through our driver. The driver carries the clear and the draw to
the kernel with our own call `RjGraphics`. This runtime does not call the driver's DXGI present.
When CompClient finishes a present, the kernel shows the target that was just cleared or drawn.
On the Mac the kernel fills ordinary memory. On the phone it uses OpenGL ES 3: each target is a
texture and framebuffer, and showing one blits it to the window.

The compositor state map has to offer a buffer DXGI will accept, and CompClient treats a present
as finished only after the plane index at map+0x5c changes. The opened resource is not a
keyed-mutex buffer: D3D11 will not clear a keyed-mutex buffer until it is acquired, and this
swap chain never acquires one.

CreateBuffer, CreateTexture2D, Map, CreateVertexShader, CreatePixelShader and CreateInputLayout
succeed. The shaders are shader model 4 blobs of our own: the vertex shader copies `POSITION`
to `SV_Position`, and the pixel shader writes yellow. The runtime hands the driver the
tokenized program, not the DXBC container. The driver runs `dcl`, `mov` and `ret`, then the
kernel fills the triangle.

| | Frames a second |
|---|---|
| Galaxy S24, `gpu.exe` clear and shader triangle, frames shown | 56 (75 without the time spent showing them); last frame orange with a yellow triangle |
| Galaxy S24, `draw.exe` | 60 (252 without the time spent showing frames) |
| Apple silicon Mac, `gpu.exe` clear and shader triangle, frames shown | 378 (391 without the time spent showing them); last frame orange with a yellow triangle |
| Apple silicon Mac, `draw.exe` | 1,793 |

The triangle is filled by the processor, one pixel at a time, which is why the phone is slower
than the earlier clear-only run.

    rjrun --add gpu.exe --add rjumd.dll --then gpu.exe --screen frame.ppm <volume> smss.exe
    adb shell am start -n org.robotjeans/.MainActivity --es then gpu.exe

Next: more shader instructions, constant buffers, and drawing that samples a texture.

## What is missing

- Any Windows component drawing. The compositor stops before that (see
  [milestone 4](../m4-session-start/README.md)).
- Most shader instructions. The driver runs declarations, `mov` and `ret`.
- Surfaces the kernel allocates, locking, more than one surface, clipping rectangles, vsync events.
