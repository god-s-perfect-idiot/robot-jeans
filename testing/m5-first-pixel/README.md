# Milestone 5: first pixel

**Partly done.** Programs of ours draw to the Android screen, including a Direct3D swap chain
that clears and a depth-tested triangle that samples a texture with shader model 4 programs. No Windows
component draws yet, which is what the milestone asks for.

## What works

[`draw.exe`](../programs/draw.c) is an ARM32 Windows program that runs after the normal boot. It
paints 720x1280 frames into its own memory and shows them with the DirectX kernel calls
(`D3DKMT...`) in the image's unchanged `gdi32.dll`. That library has no classic drawing functions
on a phone, so these calls are the layer a Windows graphics driver sits on. Our kernel answers
four of them: list the adapters, create a device, create a surface, present it.

| | Frames a second |
|---|---|
| Galaxy S24, on screen | 60 (the display's pace) |
| Galaxy S24, without the time spent showing frames | about 233 |
| Apple silicon Mac, frames shown | about 1,716 |
| Apple silicon Mac, frames not shown | about 2,079 |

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
While setting up, the runtime still calls stand-ins for device functions 27, 29, 35,
79, 80, 96 and 97 (places in `D3D10DDI_DEVICEFUNCS`). Function 95 is
`CheckFormatSupport`. Functions 70 and 71 create the input layout. Functions 1, 2, 4, 13, 61,
62, 89 and 90 bind constant buffers, a shader resource view and a sampler. Functions 33 and
73 to 75 create and set a blend state. Functions 34, 45, 67 to 69 and 76 to 78 create and
set a depth-stencil view and state, and clear the depth buffer. This runtime hands the driver
the 10.1 blend description and the Direct3D 10 depth-stencil description.

The program then creates a window and a DXGI swap chain, takes the back buffer, makes a buffer
and a texture, and maps the dynamic ones. It fills a 4x4 checker texture, a constant buffer,
a vertex shader, a pixel shader, an input layout, a shader resource view, a sampler, a
blend state, a depth texture and a depth state, clears the back buffer 300 times, from denim
blue to orange, draws a near textured triangle and then a larger farther one, and presents
after each pair of draws. The image's `D3D11.DLL` and `DXGI.DLL` open the
compositor's shared buffers through our driver. The driver carries the clear and the textured
draw to the kernel with our own call `RjGraphics`. This runtime does not call the driver's
DXGI present. When CompClient finishes a present, the kernel shows the target that was just
cleared or drawn. On the Mac the kernel fills ordinary memory. On the phone it uses OpenGL ES
3: each target is a texture and framebuffer, and showing one blits it to the window.

The compositor state map has to offer a buffer DXGI will accept, and CompClient treats a present
as finished only after the plane index at map+0x5c changes. The opened resource is not a
keyed-mutex buffer: D3D11 will not clear a keyed-mutex buffer until it is acquired, and this
swap chain never acquires one.

CreateBuffer, CreateTexture2D, Map, CreateVertexShader, CreatePixelShader, CreateInputLayout,
CreateShaderResourceView, CreateSamplerState, CreateBlendState, CreateDepthStencilView and
CreateDepthStencilState succeed. The shaders are shader model 4 blobs of our own: the vertex
shader copies `POSITION` xyz to `SV_Position` and `TEXCOORD` through, and the pixel shader
samples the texture, loops until a counter reaches 1, takes the square root of that counter,
multiplies the colour by it, multiplies by a constant buffer with alpha 0.5, and swaps red and blue
where the texture coordinate is at least 0.5. The runtime hands the driver the tokenized
program, not the DXBC container. The driver runs declarations, `mov`, `add`, `mul`, `mad`,
`div`, `min`, `max`, compares, `movc`, bitwise `and`/`or`/`xor`/`not`, integer add, multiply
and compares, `frc`, `ftoi`, `itof`, `round_z`, `sqrt`, `rsq`, `sample`, `if`, `else`, `endif`,
`loop`, `endloop`, `break`, `breakc`, `continue`, `continuec`, `discard`, `retc` and `ret`. For a
textured draw it interpolates the texture coordinates and depth, keeps a fragment only when
its depth is less than the stored value, runs the pixel shader once per kept pixel, blends
with the current target, and writes the 720x1280 frame to the kernel. The second draw of a
frame keeps the first draw's pixels.

| | Frames a second |
|---|---|
| Galaxy S24, `gpu.exe` looped textured triangles, frames shown | 0.6; last frame orange with the near triangle in front of the far one |
| Galaxy S24, `draw.exe` | 59.0 (233.8 without the time spent showing frames) |
| Apple silicon Mac, `gpu.exe` looped textured triangles, frames shown | 0.8; last frame orange with the near triangle in front of the far one |
| Apple silicon Mac, `draw.exe` | 1,292 (1,537 without the time spent showing them) |

The textured triangles are shaded by the guest processor, one pixel at a time, which is why
they are slower than the earlier solid shader triangle. Two triangles in one frame are slower
again, and the loop adds more work per pixel. The last frame is orange on the Mac and on the
phone. The near triangle keeps the red and cyan checker, mixed halfway with that orange, and
the right half swaps red and blue. The larger far triangle is visible around it, with a smaller
checker because the same texture covers more of the screen. If the loop did not run, the
counter would stay 0 and the triangles would be black.

    rjrun --add gpu.exe --add rjumd.dll --then gpu.exe --screen frame.ppm <volume> smss.exe
    adb shell am start -n org.robotjeans/.MainActivity --es then gpu.exe

Next: run the shaders on the host's GPU. Shading each pixel on the translated processor is far too slow.

## What is missing

- Any Windows component drawing. The compositor stops before that (see
  [milestone 4](../m4-session-start/README.md)).
- Most shader instructions. The driver now runs loops and a wider set of arithmetic, convert
  and flow instructions, but many shader-model 4 instructions are still missing, including
  mipmapped samples.
- Surfaces the kernel allocates, locking, more than one surface, clipping rectangles, vsync events.
