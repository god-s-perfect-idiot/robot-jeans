/* A Windows (ARM32) program of our own that asks Direct3D 11 for a device and a swap chain, makes a
 * buffer and a texture, then clears the back buffer and draws a near textured triangle and a farther
 * larger one. The pixel shader loops, ending on orange.
 * The device is created first so that MINUSER connects to the window system before a window is made.
 * Phone DXGI creates a swap chain from a CoreWindow: it asks that object for ICoreWindowInterop and
 * reads the HWND. Declarations follow the public Windows SDK (d3d11.h, dxgi.h, dxgi1_2.h, winuser.h). */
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
__declspec(dllimport) unsigned short RegisterClassW(const void *description);
__declspec(dllimport) void *CreateWindowExW(u32 ex_style, const wchar16 *class_name, const wchar16 *title,
                                            u32 style, int x, int y, int width, int height,
                                            void *parent, void *menu, void *instance, void *param);
__declspec(dllimport) long DefWindowProcW(void *window, u32 message, u32 wparam, long lparam);
__declspec(dllimport) int ShowWindow(void *window, int command);
__declspec(dllimport) int IsWindow(void *window);
__declspec(dllimport) int GetClientRect(void *window, int *rect);

int _fltused = 0;

static void say(const wchar16 *format, u32 a, u32 b) {
    static wchar16 line[200];
    unicode_string text;
    _snwprintf(line, 199, format, a, b);
    RtlInitUnicodeString(&text, line);
    NtDisplayString(&text);
}

typedef struct {
    u32 width, height, refresh_numerator, refresh_denominator, format, scanline, scaling;
} mode_description;
typedef struct {
    mode_description buffer;
    u32 sample_count, sample_quality, usage, buffer_count;
    void *window;
    u32 windowed, swap_effect, flags;
} swap_chain_description;
typedef struct {
    u32 width, height, format, stereo, sample_count, sample_quality;
    u32 usage, buffer_count, scaling, swap_effect, alpha_mode, flags;
} swap_chain_description1;

/* A COM object starts with a pointer to its table of methods. */
#define METHOD(object, place) ((*(void ***)(object))[place])
typedef result_t (*query)(void *, const u32 *, void **);
typedef result_t (*get_parent)(void *, const u32 *, void **);
typedef result_t (*get_adapter)(void *, void **);
typedef result_t (*create_swap)(void *, void *, swap_chain_description *, void **);
typedef result_t (*create_core)(void *, void *, void *, swap_chain_description1 *, void *, void **);
typedef result_t (*create_view)(void *, void *, const void *, void **);
typedef void (*clear_view)(void *, void *, const float *);
typedef result_t (*get_buffer)(void *, u32, const u32 *, void **);
typedef result_t (*present)(void *, u32, u32);
typedef result_t (*create_buffer)(void *, const u32 *, const void *, void **);
typedef result_t (*create_texture2d)(void *, const u32 *, const void *, void **);
typedef result_t (*map_resource)(void *, void *, u32, u32, u32, void *);
typedef void (*unmap_resource)(void *, void *, u32);
typedef void (*update_sub)(void *, void *, u32, const void *, const void *, u32, u32);
typedef void (*draw)(void *, u32, u32);
typedef result_t (*create_shader)(void *, const void *, u32, void *, void **);
typedef result_t (*create_layout)(void *, const void *, u32, const void *, u32, void **);
typedef void (*set_shader)(void *, void *, void *const *, u32);
typedef void (*set_layout)(void *, void *);
typedef void (*set_topology)(void *, u32);
typedef void (*set_vertices)(void *, u32, u32, void *const *, const u32 *, const u32 *);
typedef void (*set_targets)(void *, u32, void *const *, void *);
typedef result_t (*create_srv)(void *, void *, const void *, void **);
typedef result_t (*create_sampler)(void *, const void *, void **);
typedef result_t (*create_blend)(void *, const void *, void **);
typedef void (*set_blend)(void *, void *, const float *, u32);
typedef result_t (*create_dsv)(void *, void *, const void *, void **);
typedef result_t (*create_depth)(void *, const void *, void **);
typedef void (*set_depth)(void *, void *, u32);
typedef void (*clear_depth)(void *, void *, u32, float, unsigned char);
typedef void (*set_resources)(void *, u32, u32, void *const *);
typedef void (*set_samplers)(void *, u32, u32, void *const *);
typedef void (*set_constants)(void *, u32, u32, void *const *);

enum { FRAMES = 300 };

/* Shader model 4 blobs of our own: POSITION and TEXCOORD, then a pixel shader that samples
 * a texture, loops until a counter reaches 1, multiplies by a constant buffer, and swaps red and blue on the right half. */
static const unsigned char vertex_shader[] = {
    0x44, 0x58, 0x42, 0x43, 0x79, 0x96, 0xfb, 0x0b, 0xdb, 0xa1, 0x77, 0x51,
    0x9e, 0x0e, 0xbf, 0x36, 0xf2, 0x36, 0xe1, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x10, 0x02, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x34, 0x00, 0x00, 0x00,
    0x64, 0x00, 0x00, 0x00, 0xb8, 0x00, 0x00, 0x00, 0x10, 0x01, 0x00, 0x00,
    0x94, 0x01, 0x00, 0x00, 0x52, 0x44, 0x45, 0x46, 0x28, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0xfe, 0xff, 0x00, 0x01, 0x00, 0x00,
    0x1c, 0x00, 0x00, 0x00, 0x52, 0x6f, 0x62, 0x6f, 0x74, 0x20, 0x4a, 0x65,
    0x61, 0x6e, 0x73, 0x00, 0x49, 0x53, 0x47, 0x4e, 0x4c, 0x00, 0x00, 0x00,
    0x02, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x38, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x41, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x50, 0x4f, 0x53, 0x49,
    0x54, 0x49, 0x4f, 0x4e, 0x00, 0x54, 0x45, 0x58, 0x43, 0x4f, 0x4f, 0x52,
    0x44, 0x00, 0x00, 0x00, 0x4f, 0x53, 0x47, 0x4e, 0x50, 0x00, 0x00, 0x00,
    0x02, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x38, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x0f, 0x00, 0x00, 0x00, 0x44, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x53, 0x56, 0x5f, 0x50,
    0x6f, 0x73, 0x69, 0x74, 0x69, 0x6f, 0x6e, 0x00, 0x54, 0x45, 0x58, 0x43,
    0x4f, 0x4f, 0x52, 0x44, 0x00, 0x00, 0x00, 0x00, 0x53, 0x48, 0x44, 0x52,
    0x7c, 0x00, 0x00, 0x00, 0x40, 0x00, 0x01, 0x00, 0x1f, 0x00, 0x00, 0x00,
    0x5f, 0x00, 0x00, 0x03, 0x72, 0x10, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x5f, 0x00, 0x00, 0x03, 0x32, 0x10, 0x10, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x67, 0x00, 0x00, 0x04, 0xf2, 0x20, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x65, 0x00, 0x00, 0x03, 0x32, 0x20, 0x10, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x36, 0x00, 0x00, 0x05, 0x72, 0x20, 0x10, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x46, 0x12, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x36, 0x00, 0x00, 0x05, 0x82, 0x20, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x40, 0x00, 0x00, 0x00, 0x00, 0x80, 0x3f, 0x36, 0x00, 0x00, 0x05,
    0x32, 0x20, 0x10, 0x00, 0x01, 0x00, 0x00, 0x00, 0x46, 0x10, 0x10, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x3e, 0x00, 0x00, 0x01, 0x53, 0x54, 0x41, 0x54,
    0x74, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

static const unsigned char pixel_shader[] = {
    0x44, 0x58, 0x42, 0x43, 0x45, 0xf6, 0xc9, 0xcb, 0x71, 0xff, 0xf0, 0x7a,
    0x59, 0x6d, 0x32, 0x69, 0xf1, 0x5c, 0x81, 0x7f, 0x01, 0x00, 0x00, 0x00,
    0xf8, 0x02, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x34, 0x00, 0x00, 0x00,
    0x64, 0x00, 0x00, 0x00, 0xbc, 0x00, 0x00, 0x00, 0xf0, 0x00, 0x00, 0x00,
    0x7c, 0x02, 0x00, 0x00, 0x52, 0x44, 0x45, 0x46, 0x28, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0xff, 0xff, 0x00, 0x01, 0x00, 0x00,
    0x1c, 0x00, 0x00, 0x00, 0x52, 0x6f, 0x62, 0x6f, 0x74, 0x20, 0x4a, 0x65,
    0x61, 0x6e, 0x73, 0x00, 0x49, 0x53, 0x47, 0x4e, 0x50, 0x00, 0x00, 0x00,
    0x02, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x38, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x0f, 0x00, 0x00, 0x00, 0x44, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x53, 0x56, 0x5f, 0x50,
    0x6f, 0x73, 0x69, 0x74, 0x69, 0x6f, 0x6e, 0x00, 0x54, 0x45, 0x58, 0x43,
    0x4f, 0x4f, 0x52, 0x44, 0x00, 0x00, 0x00, 0x00, 0x4f, 0x53, 0x47, 0x4e,
    0x2c, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00,
    0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0f, 0x00, 0x00, 0x00,
    0x53, 0x56, 0x5f, 0x54, 0x61, 0x72, 0x67, 0x65, 0x74, 0x00, 0x00, 0x00,
    0x53, 0x48, 0x44, 0x52, 0x84, 0x01, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00,
    0x61, 0x00, 0x00, 0x00, 0x59, 0x00, 0x00, 0x04, 0x00, 0x80, 0x20, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x5a, 0x00, 0x00, 0x03,
    0x00, 0x60, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x58, 0x18, 0x00, 0x04,
    0xf2, 0x70, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x55, 0x55, 0x00, 0x00,
    0x62, 0x10, 0x00, 0x03, 0x32, 0x10, 0x10, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x65, 0x00, 0x00, 0x03, 0xf2, 0x20, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x68, 0x00, 0x00, 0x02, 0x04, 0x00, 0x00, 0x00, 0x45, 0x00, 0x00, 0x09,
    0xf2, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46, 0x10, 0x10, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x46, 0x7e, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x60, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x38, 0x00, 0x00, 0x08,
    0xf2, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46, 0x0e, 0x10, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x46, 0x8e, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x36, 0x00, 0x00, 0x05, 0x12, 0x00, 0x10, 0x00,
    0x02, 0x00, 0x00, 0x00, 0x01, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x30, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x07, 0x12, 0x00, 0x10, 0x00,
    0x02, 0x00, 0x00, 0x00, 0x09, 0x00, 0x10, 0x00, 0x02, 0x00, 0x00, 0x00,
    0x01, 0x40, 0x00, 0x00, 0x00, 0x00, 0x80, 0x3e, 0x1d, 0x00, 0x00, 0x07,
    0x12, 0x00, 0x10, 0x00, 0x03, 0x00, 0x00, 0x00, 0x09, 0x00, 0x10, 0x00,
    0x02, 0x00, 0x00, 0x00, 0x01, 0x40, 0x00, 0x00, 0x00, 0x00, 0x80, 0x3f,
    0x03, 0x00, 0x04, 0x03, 0x09, 0x00, 0x10, 0x00, 0x03, 0x00, 0x00, 0x00,
    0x16, 0x00, 0x00, 0x01, 0x4b, 0x00, 0x00, 0x05, 0x22, 0x00, 0x10, 0x00,
    0x02, 0x00, 0x00, 0x00, 0x09, 0x00, 0x10, 0x00, 0x02, 0x00, 0x00, 0x00,
    0x38, 0x00, 0x00, 0x07, 0x72, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x46, 0x0e, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x56, 0x05, 0x10, 0x00,
    0x02, 0x00, 0x00, 0x00, 0x31, 0x00, 0x00, 0x07, 0x12, 0x00, 0x10, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x09, 0x10, 0x10, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x01, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3f, 0x1f, 0x00, 0x04, 0x03,
    0x09, 0x00, 0x10, 0x00, 0x01, 0x00, 0x00, 0x00, 0x36, 0x00, 0x00, 0x05,
    0xf2, 0x20, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46, 0x0e, 0x10, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x12, 0x00, 0x00, 0x01, 0x36, 0x00, 0x00, 0x05,
    0xf2, 0x20, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x66, 0x0c, 0x10, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x15, 0x00, 0x00, 0x01, 0x3e, 0x00, 0x00, 0x01,
    0x53, 0x54, 0x41, 0x54, 0x74, 0x00, 0x00, 0x00, 0x17, 0x00, 0x00, 0x00,
    0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00,
    0x09, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00,
};

/* IDXGIDevice: 54ec77fa-1377-44e6-8c32-88fd5f44c84c */
static const u32 iid_dxgi_device[4] = {0x54ec77fa, 0x44e61377, 0xfd88328c, 0x4cc8445f};
/* IDXGIFactory: 7b7166ec-21c7-44ae-b21a-c9ae321ae369 */
static const u32 iid_dxgi_factory[4] = {0x7b7166ec, 0x44ae21c7, 0xaec91ab2, 0x69e31a32};
/* IDXGIFactory2: 50c83a1c-e072-4c48-87b0-3630fa36a6d0 */
static const u32 iid_dxgi_factory2[4] = {0x50c83a1c, 0x4c48e072, 0x3036b087, 0xd0a636fa};
/* ID3D11Texture2D: 6f15aaf2-d208-4e89-9ab4-489535d34f9c */
static const u32 iid_texture2d[4] = {0x6f15aaf2, 0x4e89d208, 0x9548b49a, 0x9c4fd335};
/* IUnknown: 00000000-0000-0000-c000-000000000046 */
static const u32 iid_unknown[4] = {0, 0, 0xc0, 0x46000000};
/* ICoreWindowInterop: 45d64a29-a63e-4cb6-b498-5781d298cb4f */
static const u32 iid_core_window_interop[4] = {0x45d64a29, 0x4cb6a63e, 0x815798b4, 0x4fcb98d2};

static int same_iid(const u32 *a, const u32 *b) {
    return a[0] == b[0] && a[1] == b[1] && a[2] == b[2] && a[3] == b[3];
}

/* A CoreWindow stand-in. DXGI on this image only asks for ICoreWindowInterop and the HWND. */
typedef struct {
    void **methods;
    u32 refs;
    void *hwnd;
} core_window;

static result_t core_query(core_window *self, const u32 *iid, void **out) {
    if (!out) return (result_t)0x80004003;
    if (same_iid(iid, iid_unknown) || same_iid(iid, iid_core_window_interop)) {
        *out = self;
        self->refs++;
        return 0;
    }
    *out = 0;
    say(L"CoreWindow QI %08x %08x refused\n", iid[0], iid[1]);
    return (result_t)0x80004002;
}
static u32 core_add(core_window *self) { return ++self->refs; }
static u32 core_release(core_window *self) { return self->refs ? --self->refs : 0; }
static result_t core_get_hwnd(core_window *self, void **out) {
    if (!out) return (result_t)0x80004003;
    *out = self->hwnd;
    return 0;
}
static result_t core_put_handled(core_window *self, u32 handled) {
    (void)self, (void)handled;
    return 0;
}
static void *core_methods[] = {
    (void *)core_query, (void *)core_add, (void *)core_release,
    (void *)core_get_hwnd, (void *)core_put_handled};

typedef struct {
    u32 style;
    long (*window_proc)(void *, u32, u32, long);
    int class_extra, window_extra;
    void *instance, *icon, *cursor, *background;
    const wchar16 *menu, *name;
} window_class;

static void *make_window(void) {
    static window_class description;
    description.window_proc = DefWindowProcW;
    description.name = L"rjgpu";
    unsigned short atom = RegisterClassW(&description);
    say(L"RegisterClassW returned %u\n", atom, 0);
    void *window = CreateWindowExW(0, L"rjgpu", L"Robot Jeans", 0x90000000 /* visible popup */,
                                   0, 0, 720, 1280, 0, 0, 0, 0);
    say(L"CreateWindowExW returned %08x, IsWindow %u\n", (u32)window, (u32)IsWindow(window));
    int rect[4] = {0, 0, 0, 0};
    GetClientRect(window, rect);
    say(L"GetClientRect %u x %u\n", (u32)(rect[2] - rect[0]), (u32)(rect[3] - rect[1]));
    if (window) ShowWindow(window, 5);
    return window;
}

void NtProcessStartup(void *peb) {
    (void)peb;
    static const u32 levels[] = {0xb000, 0xa100, 0xa000, 0x9300};
    void *device = 0, *context = 0;
    u32 level = 0;
    result_t result = D3D11CreateDevice(0, 1 /* hardware */, 0, 0, levels, 4, 7 /* SDK version */,
                                        &device, &level, &context);
    say(L"D3D11CreateDevice returned %08x, feature level %x\n", (u32)result, level);
    if (result < 0) NtTerminateProcess((void *)-1, 1);

    void *window = make_window();
    if (!window) NtTerminateProcess((void *)-1, 4);

    void *dxgi_device = 0, *adapter = 0, *factory = 0, *factory2 = 0, *swapchain = 0;
    result = ((query)METHOD(device, 0))(device, iid_dxgi_device, &dxgi_device);
    say(L"device as IDXGIDevice returned %08x\n", (u32)result, 0);
    if (result < 0) NtTerminateProcess((void *)-1, 6);
    result = ((get_adapter)METHOD(dxgi_device, 7))(dxgi_device, &adapter);
    say(L"GetAdapter returned %08x\n", (u32)result, 0);
    if (result < 0) NtTerminateProcess((void *)-1, 7);
    result = ((get_parent)METHOD(adapter, 6))(adapter, iid_dxgi_factory, &factory);
    say(L"GetParent factory returned %08x\n", (u32)result, 0);
    if (result < 0) NtTerminateProcess((void *)-1, 8);
    result = ((get_parent)METHOD(adapter, 6))(adapter, iid_dxgi_factory2, &factory2);
    say(L"GetParent factory2 returned %08x\n", (u32)result, 0);

    swap_chain_description description = {
        {720, 1280, 60, 1, 87 /* B8G8R8A8_UNORM */, 0, 0},
        1, 0, 0x20 /* render target output */, 1, window, 1 /* windowed */, 0 /* discard */, 0};
    result = ((create_swap)METHOD(factory, 10))(factory, device, &description, &swapchain);
    say(L"CreateSwapChain returned %08x\n", (u32)result, 0);

    if (result < 0 && factory2) {
        static core_window core;
        core.methods = core_methods;
        core.refs = 1;
        core.hwnd = window;
        swap_chain_description1 phone = {
            720, 1280, 87, 0, 1, 0, 0x20, 1, 0 /* stretch */, 0 /* discard */, 0, 0};
        result = ((create_core)METHOD(factory2, 16))(factory2, device, &core, &phone, 0, &swapchain);
        say(L"CreateSwapChainForCoreWindow returned %08x\n", (u32)result, 0);
    }
    if (result < 0) NtTerminateProcess((void *)-1, 9);

    void *texture = 0, *view = 0;
    result_t made = ((get_buffer)METHOD(swapchain, 9))(swapchain, 0, iid_texture2d, &texture);
    say(L"GetBuffer returned %08x\n", (u32)made, 0);
    if (made < 0) NtTerminateProcess((void *)-1, 2);
    made = ((create_view)METHOD(device, 9))(device, texture, 0, &view);
    say(L"CreateRenderTargetView returned %08x\n", (u32)made, 0);
    if (made < 0) NtTerminateProcess((void *)-1, 3);

    void *vertices = 0;
    const u32 vertex_bytes[4] = {0x11111111, 0x22222222, 0x33333333, 0x44444444};
    const u32 initial[3] = {(u32)vertex_bytes, 0, 0};
    const u32 buffer_description[6] = {16, 0 /* default */, 1 /* vertex buffer */, 0, 0, 0};
    made = ((create_buffer)METHOD(device, 3))(device, buffer_description, initial, &vertices);
    say(L"CreateBuffer returned %08x\n", (u32)made, 0);

    void *dynamic_buffer = 0;
    const u32 dynamic_description[6] = {120, 2 /* dynamic */, 1, 0x10000 /* write */, 0, 0};
    made = ((create_buffer)METHOD(device, 3))(device, dynamic_description, 0, &dynamic_buffer);
    say(L"CreateBuffer dynamic returned %08x\n", (u32)made, 0);
    if (made >= 0 && dynamic_buffer) {
        u32 mapped[3] = {0, 0, 0};
        made = ((map_resource)METHOD(context, 14))(context, dynamic_buffer, 0, 4 /* write discard */, 0, mapped);
        say(L"Map buffer returned %08x data %x\n", (u32)made, mapped[0]);
        if (made >= 0 && mapped[0] > 0x10000) {
            /* Near triangle, then a larger farther triangle. Each vertex is xyz and uv. */
            const float corners[30] = {0.f, 0.55f, 0.2f, 0.5f, 0.f, -0.55f, -0.45f, 0.2f, 0.f, 1.f,
                                       0.55f, -0.45f, 0.2f, 1.f, 1.f, 0.f, 0.85f, 0.8f, 0.5f, 0.f,
                                       -0.85f, -0.75f, 0.8f, 0.f, 1.f, 0.85f, -0.75f, 0.8f, 1.f, 1.f};
            for (int i = 0; i < 30; i++) ((float *)mapped[0])[i] = corners[i];
        }
        if (made >= 0) ((unmap_resource)METHOD(context, 15))(context, dynamic_buffer, 0);
    }

    void *shader_texture = 0, *dynamic_texture = 0;
    /* Width, height, mips, array, format, sample count/quality, usage, bind, cpu, misc. */
    const u32 shader_description[11] = {4, 4, 1, 1, 28 /* R8G8B8A8 */, 1, 0, 0, 8 /* shader resource */, 0, 0};
    made = ((create_texture2d)METHOD(device, 5))(device, shader_description, 0, &shader_texture);
    say(L"CreateTexture2D returned %08x\n", (u32)made, 0);
    const u32 dynamic_texture_description[11] = {4, 4, 1, 1, 28, 1, 0, 2 /* dynamic */, 8, 0x10000, 0};
    made = ((create_texture2d)METHOD(device, 5))(device, dynamic_texture_description, 0, &dynamic_texture);
    say(L"CreateTexture2D dynamic returned %08x\n", (u32)made, 0);
    if (made >= 0 && dynamic_texture) {
        u32 mapped[3] = {0, 0, 0};
        made = ((map_resource)METHOD(context, 14))(context, dynamic_texture, 0, 4 /* write discard */, 0, mapped);
        say(L"Map texture returned %08x data %x\n", (u32)made, mapped[0]);
        say(L"Map texture pitch %u\n", mapped[1], 0);
        if (made >= 0) ((unmap_resource)METHOD(context, 15))(context, dynamic_texture, 0);
    }
    if (dynamic_texture) {
        u32 mapped[3] = {0, 0, 0};
        made = ((map_resource)METHOD(context, 14))(context, dynamic_texture, 0, 4 /* write discard */, 0, mapped);
        if (made >= 0 && mapped[0] > 0x10000) {
            unsigned char *p = (unsigned char *)mapped[0];
            u32 pitch = mapped[1] ? mapped[1] : 16;
            for (u32 y = 0; y < 4; y++) {
                for (u32 x = 0; x < 4; x++) {
                    unsigned char *q = p + y * pitch + x * 4;
                    u32 on = (x ^ y) & 1;
                    q[0] = on ? 0 : 255;
                    q[1] = on ? 220 : 40;
                    q[2] = on ? 255 : 40;
                    q[3] = 255;
                }
            }
        }
        if (made >= 0) ((unmap_resource)METHOD(context, 15))(context, dynamic_texture, 0);
    }

    void *constants = 0;
    const float tint[4] = {1.f, 1.f, 1.f, 0.5f};
    const u32 constant_initial[3] = {(u32)tint, 0, 0};
    const u32 constant_description[6] = {16, 0, 4 /* constant buffer */, 0, 0, 0};
    made = ((create_buffer)METHOD(device, 3))(device, constant_description, constant_initial, &constants);
    say(L"CreateBuffer constants returned %08x\n", (u32)made, 0);

    void *vs = 0, *ps = 0, *layout = 0, *srv = 0, *sampler = 0, *blend = 0;
    made = ((create_shader)METHOD(device, 12))(device, vertex_shader, sizeof vertex_shader, 0, &vs);
    say(L"CreateVertexShader returned %08x\n", (u32)made, 0);
    made = ((create_shader)METHOD(device, 15))(device, pixel_shader, sizeof pixel_shader, 0, &ps);
    say(L"CreatePixelShader returned %08x\n", (u32)made, 0);
    {
        static const char position[] = "POSITION";
        static const char texcoord[] = "TEXCOORD";
        const u32 elements[14] = {(u32)position, 0, 6 /* R32G32B32_FLOAT */, 0, 0, 0, 0,
                                  (u32)texcoord, 0, 16, 0, 12, 0, 0};
        made = ((create_layout)METHOD(device, 11))(device, elements, 2, vertex_shader, sizeof vertex_shader,
                                                   &layout);
        say(L"CreateInputLayout returned %08x\n", (u32)made, 0);
    }
    made = ((create_srv)METHOD(device, 7))(device, dynamic_texture, 0, &srv);
    say(L"CreateShaderResourceView returned %08x\n", (u32)made, 0);
    {
        /* Filter min/mag/mip linear, wrap, comparison never, max lod max. */
        const u32 sampler_description[13] = {0 /* point */, 1, 1, 1, 0, 1, 1, 0, 0, 0, 0, 0, 0x7f7fffff};
        made = ((create_sampler)METHOD(device, 23))(device, sampler_description, &sampler);
        say(L"CreateSamplerState returned %08x\n", (u32)made, 0);
    }
    {
        /* Alpha blend: source alpha, inverse source alpha, add, write all. */
        u32 blend_description[4 + 8 * 8];
        for (u32 i = 0; i < 4 + 8 * 8; i++) blend_description[i] = 0;
        blend_description[2] = 1; /* BlendEnable */
        blend_description[3] = 5; /* SRC_ALPHA */
        blend_description[4] = 6; /* INV_SRC_ALPHA */
        blend_description[5] = 1; /* ADD */
        blend_description[6] = 2; /* ONE */
        blend_description[7] = 1; /* ZERO */
        blend_description[8] = 1; /* ADD */
        blend_description[9] = 0xf; /* write all, in the low byte */
        made = ((create_blend)METHOD(device, 20))(device, blend_description, &blend);
        say(L"CreateBlendState returned %08x\n", (u32)made, 0);
    }

    void *depth_texture = 0, *dsv = 0, *depth_state = 0;
    const u32 depth_description[11] = {720, 1280, 1, 1, 40 /* D32_FLOAT */, 1, 0, 0, 0x40 /* depth */, 0, 0};
    made = ((create_texture2d)METHOD(device, 5))(device, depth_description, 0, &depth_texture);
    say(L"CreateTexture2D depth returned %08x\n", (u32)made, 0);
    made = ((create_dsv)METHOD(device, 10))(device, depth_texture, 0, &dsv);
    say(L"CreateDepthStencilView returned %08x\n", (u32)made, 0);
    {
        u32 depth_desc[16];
        for (u32 i = 0; i < 16; i++) depth_desc[i] = 0;
        depth_desc[0] = 1; /* DepthEnable */
        depth_desc[1] = 1; /* write all */
        depth_desc[2] = 2; /* LESS */
        depth_desc[4] = 0xff;
        depth_desc[5] = 0xff;
        made = ((create_depth)METHOD(device, 21))(device, depth_desc, &depth_state);
        say(L"CreateDepthStencilState returned %08x\n", (u32)made, 0);
    }

    ((set_targets)METHOD(context, 33))(context, 1, &view, dsv);
    ((set_depth)METHOD(context, 36))(context, depth_state, 0);
    ((set_topology)METHOD(context, 24))(context, 4 /* triangle list */);
    ((set_layout)METHOD(context, 17))(context, layout);
    ((set_shader)METHOD(context, 11))(context, vs, 0, 0);
    ((set_shader)METHOD(context, 9))(context, ps, 0, 0);
    ((set_resources)METHOD(context, 8))(context, 0, 1, &srv);
    ((set_samplers)METHOD(context, 10))(context, 0, 1, &sampler);
    ((set_constants)METHOD(context, 16))(context, 0, 1, &constants);
    {
        const float factor[4] = {1.f, 1.f, 1.f, 1.f};
        ((set_blend)METHOD(context, 35))(context, blend, factor, 0xffffffff);
    }
    {
        void *vb = dynamic_buffer ? dynamic_buffer : vertices;
        u32 stride = 20, offset = 0;
        ((set_vertices)METHOD(context, 18))(context, 0, 1, &vb, &stride, &offset);
    }

    for (int frame = 0; frame < FRAMES; frame++) {
        /* From denim blue to orange. */
        const float t = (float)frame / (FRAMES - 1);
        const float color[4] = {0.08f + t * (232 / 255.f - 0.08f), 0.16f + t * (163 / 255.f - 0.16f),
                                0.35f + t * (61 / 255.f - 0.35f), 1};
        ((clear_view)METHOD(context, 50))(context, view, color);
        ((clear_depth)METHOD(context, 53))(context, dsv, 1 /* depth */, 1.f, 0);
        ((draw)METHOD(context, 13))(context, 3, 0);
        ((draw)METHOD(context, 13))(context, 3, 3);
        made = ((present)METHOD(swapchain, 8))(swapchain, 0, 0);
        if (made != 0) {
            say(L"Present returned %08x\n", (u32)made, 0);
            NtTerminateProcess((void *)-1, 5);
        }
    }
    say(L"presented %u frames\n", FRAMES, 0);
    NtTerminateProcess((void *)-1, 0);
}
