/* The start of our own Direct3D user-mode driver (ARM32). The image's D3D11.DLL loads it because
 * our kernel names it as the display driver. It offers the Direct3D 10.0 interface, which is the
 * smaller one and enough for feature level 10. So far it creates a device whose drawing functions
 * do nothing but report, by their place in the table, that the runtime called them. Declarations follow the public Windows Driver Kit (d3d10umddi.h, d3dumddi.h). */
typedef unsigned short wchar16;
typedef unsigned int u32;
typedef long result_t;

typedef struct { unsigned short length, maximum; wchar16 *buffer; } unicode_string;

__declspec(dllimport) long NtDisplayString(unicode_string *text);
__declspec(dllimport) void RtlInitUnicodeString(unicode_string *s, const wchar16 *text);
__declspec(dllimport) int _snwprintf(wchar16 *out, unsigned int count, const wchar16 *format, ...);

static void say(const wchar16 *format, u32 a, u32 b) {
    wchar16 line[160];
    unicode_string text;
    _snwprintf(line, 159, format, a, b);
    line[159] = 0;
    RtlInitUnicodeString(&text, line);
    NtDisplayString(&text);
}

/* A stand-in for each place in a function table. It says the first time it is called. */
#define TABLE 200
static unsigned char called[2][TABLE];
static u32 unknown(u32 table, u32 index) {
    if (!called[table][index]) {
        called[table][index] = 1;
        say(table ? L"driver: DXGI function %u called\n" : L"driver: device function %u called\n", index, 0);
    }
    return 0;
}
#define ONE(n) static u32 device_##n(void) { return unknown(0, n - 100); } static u32 dxgi_##n(void) { return unknown(1, n - 100); }
#define TEN(n) ONE(n##0) ONE(n##1) ONE(n##2) ONE(n##3) ONE(n##4) ONE(n##5) ONE(n##6) ONE(n##7) ONE(n##8) ONE(n##9)
TEN(10) TEN(11) TEN(12) TEN(13) TEN(14) TEN(15) TEN(16) TEN(17) TEN(18) TEN(19)
TEN(20) TEN(21) TEN(22) TEN(23) TEN(24) TEN(25) TEN(26) TEN(27) TEN(28) TEN(29)
#define REF(n) (void *)device_##n,
#define REF_DXGI(n) (void *)dxgi_##n,
#define TENS(m, n) m(n##0) m(n##1) m(n##2) m(n##3) m(n##4) m(n##5) m(n##6) m(n##7) m(n##8) m(n##9)
#define ALL(m) TENS(m, 10) TENS(m, 11) TENS(m, 12) TENS(m, 13) TENS(m, 14) TENS(m, 15) TENS(m, 16) \
    TENS(m, 17) TENS(m, 18) TENS(m, 19) TENS(m, 20) TENS(m, 21) TENS(m, 22) TENS(m, 23) TENS(m, 24) \
    TENS(m, 25) TENS(m, 26) TENS(m, 27) TENS(m, 28) TENS(m, 29)
static void *const device_stand_ins[TABLE] = {ALL(REF)};
static void *const dxgi_stand_ins[TABLE] = {ALL(REF_DXGI)};
/* The names above run from 100 to 299, so a function's place is its number less 100. */

typedef struct {
    void *runtime_adapter, *driver_adapter;
    u32 interface_version, version;
    const void *callbacks;
    void **functions;
} open_adapter;

typedef struct {
    void *runtime_device;
    u32 interface_version, version;
    const void *kernel_callbacks;
    void **functions;
    void *driver_device;
    const void *dxgi_callbacks;
    void **dxgi_functions;
} create_device;

static u32 CalcPrivateDeviceSize(void *adapter, const void *arguments) {
    (void)adapter, (void)arguments;
    return 256;
}

static result_t CreateDevice(void *adapter, create_device *a) {
    (void)adapter;
    say(L"driver: CreateDevice, interface %08x, version %08x\n", a->interface_version, a->version);
    /* Fill only as many places as the table surely has: writing past it would spoil the
     * runtime's own data. Direct3D 10.0 has 101 device functions and 4 DXGI ones. */
    for (int i = 0; i < 101; i++) a->functions[i] = device_stand_ins[i];
    if (a->dxgi_functions)
        for (int i = 0; i < 4; i++) a->dxgi_functions[i] = dxgi_stand_ins[i];
    return 0;
}

static result_t CloseAdapter(void *adapter) {
    (void)adapter;
    return 0;
}

/* The 10.1 and 11 entry is refused, which makes the runtime fall back to 10.0. */
result_t OpenAdapter10_2(open_adapter *a) {
    (void)a;
    return (result_t)0x80004001;
}

result_t OpenAdapter10(open_adapter *a) {
    say(L"driver: OpenAdapter10, interface %08x, version %08x\n", a->interface_version, a->version);
    a->driver_adapter = (void *)1;
    a->functions[0] = (void *)CalcPrivateDeviceSize;
    a->functions[1] = (void *)CreateDevice;
    a->functions[2] = (void *)CloseAdapter;
    return 0;
}
