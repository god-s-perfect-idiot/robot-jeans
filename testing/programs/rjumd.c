/* The start of our own Direct3D user-mode driver (ARM32). The image's D3D11.DLL loads it because
 * our kernel names it as the display driver. So far it only reports how it is opened, then says it
 * cannot. Declarations follow the public Windows Driver Kit (d3d10umddi.h, d3dumddi.h). */
typedef unsigned short wchar16;
typedef unsigned int u32;
typedef long result_t;

typedef struct { unsigned short length, maximum; wchar16 *buffer; } unicode_string;

__declspec(dllimport) long NtDisplayString(unicode_string *text);
__declspec(dllimport) void RtlInitUnicodeString(unicode_string *s, const wchar16 *text);
__declspec(dllimport) int _snwprintf(wchar16 *out, unsigned int count, const wchar16 *format, ...);

typedef struct {
    void *runtime_adapter, *driver_adapter;
    u32 interface_version, version;
    const void *callbacks;
    void *functions;
} open_adapter;

static result_t opened(const wchar16 *entry, const open_adapter *a) {
    static wchar16 line[200];
    unicode_string text;
    _snwprintf(line, 199, L"driver: %s, interface %08x, version %08x\n", entry,
               a->interface_version, a->version);
    RtlInitUnicodeString(&text, line);
    NtDisplayString(&text);
    return (result_t)0x80004001; /* not implemented */
}

result_t OpenAdapter(open_adapter *a) { return opened(L"OpenAdapter (Direct3D 9)", a); }
result_t OpenAdapter10(open_adapter *a) { return opened(L"OpenAdapter10", a); }
result_t OpenAdapter10_2(open_adapter *a) { return opened(L"OpenAdapter10_2", a); }
