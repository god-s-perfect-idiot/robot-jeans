/* A Windows (ARM32) program of our own that asks Direct3D 11 for a device, the first step of
 * drawing with the GPU. It prints what it got. Declarations follow the public Windows SDK
 * (d3d11.h). */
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

static void say(const wchar16 *format, u32 a, u32 b) {
    static wchar16 line[200];
    unicode_string text;
    _snwprintf(line, 199, format, a, b);
    RtlInitUnicodeString(&text, line);
    NtDisplayString(&text);
}

void NtProcessStartup(void *peb) {
    (void)peb;
    static const u32 levels[] = {0xb000, 0xa100, 0xa000, 0x9300};
    void *device = 0, *context = 0;
    u32 level = 0;
    const result_t result = D3D11CreateDevice(0, 1 /* hardware */, 0, 0, levels, 4,
                                              7 /* SDK version */, &device, &level, &context);
    say(L"D3D11CreateDevice returned %08x, feature level %x\n", (u32)result, level);
    NtTerminateProcess((void *)-1, result < 0 ? 1 : 0);
}
