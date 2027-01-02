/* A Windows (ARM32) program of our own that asks Direct3D 11 for a device, the first step of
 * drawing with the GPU, then clears a screen-sized render target in changing colours, ending on
 * orange. Declarations follow the public Windows SDK (d3d11.h). */
typedef unsigned short wchar16;
typedef unsigned int u32;
typedef long result_t;

typedef struct { unsigned short length, maximum; wchar16 *buffer; } unicode_string;

__declspec(dllimport) long NtTerminateProcess(void *process, long status);
__declspec(dllimport) long NtDisplayString(unicode_string *text);
__declspec(dllimport) void RtlInitUnicodeString(unicode_string *s, const wchar16 *text);
__declspec(dllimport) int _snwprintf(wchar16 *out, unsigned int count, const wchar16 *format, ...);
__declspec(dllimport) result_t D3D11CreateDevice(void *adapter, u32 driver_type, void *software,
                                                 u32 flags, const u32 *levels, u32 level_count,
                                                 u32 sdk_version, void **device, u32 *level,
                                                 void **context);

int _fltused = 0;

static void say(const wchar16 *format, u32 a, u32 b) {
    static wchar16 line[200];
    unicode_string text;
    _snwprintf(line, 199, format, a, b);
    RtlInitUnicodeString(&text, line);
    NtDisplayString(&text);
}

typedef struct {
    u32 width, height, mips, array_size, format, samples, quality, usage, bind, cpu_access, misc;
} texture_description;

/* A COM object starts with a pointer to its table of methods. */
#define METHOD(object, place) ((*(void ***)(object))[place])
typedef result_t (*create_texture)(void *, const texture_description *, const void *, void **);
typedef result_t (*create_view)(void *, void *, const void *, void **);
typedef void (*clear_view)(void *, void *, const float *);
typedef void (*flush)(void *);

enum { FRAMES = 300 };

void NtProcessStartup(void *peb) {
    (void)peb;
    static const u32 levels[] = {0xb000, 0xa100, 0xa000, 0x9300};
    void *device = 0, *context = 0;
    u32 level = 0;
    const result_t result = D3D11CreateDevice(0, 1 /* hardware */, 0, 0, levels, 4,
                                              7 /* SDK version */, &device, &level, &context);
    say(L"D3D11CreateDevice returned %08x, feature level %x\n", (u32)result, level);
    if (result < 0) NtTerminateProcess((void *)-1, 1);

    static const texture_description description = {720, 1280, 1, 1, 28 /* R8G8B8A8_UNORM */, 1,
                                                    0, 0, 0x20 /* render target */, 0, 0};
    void *texture = 0, *view = 0;
    result_t made = ((create_texture)METHOD(device, 5))(device, &description, 0, &texture);
    say(L"CreateTexture2D returned %08x\n", (u32)made, 0);
    if (made < 0) NtTerminateProcess((void *)-1, 2);
    made = ((create_view)METHOD(device, 9))(device, texture, 0, &view);
    say(L"CreateRenderTargetView returned %08x\n", (u32)made, 0);
    if (made < 0) NtTerminateProcess((void *)-1, 3);

    for (int frame = 0; frame < FRAMES; frame++) {
        /* From denim blue to orange. */
        const float t = (float)frame / (FRAMES - 1);
        const float color[4] = {0.08f + t * (232 / 255.f - 0.08f), 0.16f + t * (163 / 255.f - 0.16f),
                                0.35f + t * (61 / 255.f - 0.35f), 1};
        ((clear_view)METHOD(context, 50))(context, view, color);
        ((flush)METHOD(context, 111))(context);
    }
    NtTerminateProcess((void *)-1, 0);
}
