/* The start of our own Direct3D user-mode driver (ARM32). The image's D3D11.DLL loads it because
 * our kernel names it as the display driver. It offers the Direct3D 10.0 interface, which is the
 * smaller one and enough for feature level 10. It can make buffers and textures, map them, clear a
 * render target and draw a triangle from a vertex buffer. Every other drawing function only reports,
 * by its place in the table, that the runtime called it. The drawing itself is done by our kernel.
 * Declarations follow the public Windows Driver Kit (d3d10umddi.h, d3dumddi.h). */
typedef unsigned short wchar16;
typedef unsigned int u32;
typedef long result_t;

typedef struct { unsigned short length, maximum; wchar16 *buffer; } unicode_string;

__declspec(dllimport) long NtDisplayString(unicode_string *text);
__declspec(dllimport) long NtAllocateVirtualMemory(void *process, void **base, u32 zero_bits, u32 *size,
                                                   u32 type, u32 protect);
__declspec(dllimport) void RtlInitUnicodeString(unicode_string *s, const wchar16 *text);
__declspec(dllimport) int _snwprintf(wchar16 *out, unsigned int count, const wchar16 *format, ...);

int _fltused = 0;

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

/* The driver's own way into our kernel: a system call Windows does not have. */
enum { RJ_CREATE_TARGET = 1, RJ_CLEAR = 2, RJ_SHOW = 3, RJ_DRAW = 4 };
__attribute__((naked, noinline)) static long rj_graphics(u32 operation, u32 target, u32 a, u32 b) {
    __asm__ volatile("movw r12, #0x1f00\n svc #1\n bx lr\n");
}
__attribute__((naked, noinline)) static long rj_draw(u32 target, const float *xy, u32 vertices, const float *colour) {
    __asm__ volatile("push {r3}\n mov r3, r2\n mov r2, r1\n mov r1, r0\n movs r0, #4\n"
                     "movw r12, #0x1f00\n svc #1\n add sp, #4\n bx lr\n");
}

/* What the runtime keeps for us per object is what we ask for in the CalcPrivate functions. */
typedef struct {
    u32 id, width, height, dimension, bytes, pitch;
    unsigned char *memory;
} resource;
typedef struct { resource *target; } target_view;
typedef struct { void *data; u32 row_pitch, depth_pitch; } mapped;
typedef struct { const void *memory; u32 pitch, slice_pitch; } initial_data;

/* D3D10DDIARG_CREATERESOURCE and D3D10DDI_MIPINFO, as far as they are read. */
typedef struct { u32 width, height, depth, physical_width, physical_height, physical_depth; } mip_info;
typedef struct {
    const mip_info *mips;
    const initial_data *initial_data;
    u32 dimension, usage, bind_flags, map_flags, misc_flags, format;
} create_resource;

static u32 next_id;
static resource *unshown; /* the last screen-sized target cleared and not yet shown */
static resource *bound_target;
static resource *bound_vertices;
static u32 bound_stride, bound_offset;

static void copy_bytes(unsigned char *to, const unsigned char *from, u32 n) {
    for (u32 i = 0; i < n; i++) to[i] = from[i];
}

static unsigned char *alloc_bytes(u32 n) {
    void *base = 0;
    u32 size = n ? n : 1;
    if (NtAllocateVirtualMemory((void *)-1, &base, 0, &size, 0x3000, 4) < 0) return 0;
    return base;
}

static void fill_mapped(resource *r, mapped *out) {
    if (!out) return;
    out->data = r && r->memory ? r->memory : 0;
    out->row_pitch = r ? r->pitch : 0;
    out->depth_pitch = r ? r->bytes : 0;
}

static u32 CalcPrivateResourceSize(void *device, const create_resource *a) {
    (void)device, (void)a;
    return sizeof(resource);
}

static void CreateResource(void *device, const create_resource *a, resource *r, void *runtime) {
    (void)device, (void)runtime;
    r->id = 0;
    r->memory = 0;
    r->dimension = a->dimension;
    r->width = a->mips ? a->mips->width : 0;
    r->height = a->mips ? a->mips->height : 0;
    /* Dimension 1 is a buffer: width is the byte size. This runtime numbers TEXTURE2D as 3. */
    if (a->dimension == 1) {
        r->pitch = r->width;
        r->bytes = r->width;
        r->height = 1;
    } else {
        r->pitch = r->width * 4;
        r->bytes = r->pitch * (r->height ? r->height : 1);
    }
    if (r->bytes) {
        r->memory = alloc_bytes(r->bytes);
        if (r->memory) {
            for (u32 i = 0; i < r->bytes; i++) r->memory[i] = 0;
            if (a->initial_data && a->initial_data->memory) {
                const unsigned char *from = a->initial_data->memory;
                if (a->dimension == 1 || !a->initial_data->pitch) {
                    copy_bytes(r->memory, from, r->bytes);
                } else {
                    for (u32 y = 0; y < r->height; y++)
                        copy_bytes(r->memory + y * r->pitch, from + y * a->initial_data->pitch, r->pitch);
                }
            }
        }
    }
    /* A 2D texture that can be a render target or a swap-chain back buffer. */
    if ((a->dimension == 2 || a->dimension == 3) && r->width &&
        (a->bind_flags & (0x20 | 0x80))) {
        r->id = ++next_id;
        rj_graphics(RJ_CREATE_TARGET, r->id, r->width, r->height);
    }
}

static void ResourceMap(void *device, resource *r, u32 sub, u32 map, u32 flags, mapped *out) {
    (void)device, (void)sub, (void)map, (void)flags;
    fill_mapped(r, out);
}

static void ResourceUnmap(void *device, resource *r, u32 sub) {
    (void)device, (void)r, (void)sub;
}

/* This runtime passes the same six arguments as ResourceMap, including the subresource. */
static void DynamicMap(void *device, resource *r, u32 sub, u32 map, u32 flags, mapped *out) {
    ResourceMap(device, r, sub, map, flags, out);
}

static void ResourceUpdate(void *device, resource *r, u32 sub, const void *box, const void *data,
                           u32 pitch, u32 slice) {
    (void)device, (void)sub, (void)box, (void)slice;
    if (!r || !r->memory || !data) return;
    if (r->dimension == 1 || !pitch) {
        copy_bytes(r->memory, data, r->bytes);
        return;
    }
    for (u32 y = 0; y < r->height; y++)
        copy_bytes(r->memory + y * r->pitch, (const unsigned char *)data + y * pitch, r->pitch);
}

static void ConstantUpdate(void *device, resource *r, const void *box, const void *data, u32 pitch,
                           u32 slice) {
    ResourceUpdate(device, r, 0, box, data, pitch, slice);
}

static void DestroyResource(void *device, resource *r) {
    (void)device;
    if (r) r->memory = 0;
}

typedef struct {
    u32 allocation;
    const void *private_data;
    u32 private_size;
} open_allocation;

typedef struct {
    u32 allocations;
    const open_allocation *allocation;
    u32 km_resource;
    const void *private_data;
    u32 private_size;
} open_resource;

static u32 CalcPrivateOpenedResourceSize(void *device, const open_resource *a) {
    (void)device, (void)a;
    return sizeof(resource);
}

static void OpenResource(void *device, const open_resource *a, resource *r, void *runtime) {
    (void)device, (void)a, (void)runtime;
    r->id = 0;
    r->memory = 0;
    r->dimension = 3;
    r->width = 720;
    r->height = 1280;
    r->pitch = r->width * 4;
    r->bytes = r->pitch * r->height;
    if (r->width && r->height) {
        r->id = ++next_id;
        rj_graphics(RJ_CREATE_TARGET, r->id, r->width, r->height);
    }
}

static u32 CalcPrivateRenderTargetViewSize(void *device, const void *a) {
    (void)device, (void)a;
    return sizeof(target_view);
}

static void CreateRenderTargetView(void *device, resource *const *a, target_view *view, void *runtime) {
    (void)device, (void)runtime;
    view->target = *a; /* the first field of the argument is the resource */
}

static void ClearRenderTargetView(void *device, target_view *view, const float *color) {
    (void)device;
    rj_graphics(RJ_CLEAR, view->target->id, (u32)color, 0);
    unshown = view->target;
}

static void SetRenderTargets(void *device, target_view *const *views, u32 count, u32 keep, void *depth) {
    (void)device, (void)keep, (void)depth;
    bound_target = count && views && views[0] ? views[0]->target : 0;
}

static void SetVertexBuffers(void *device, u32 start, u32 count, resource *const *buffers, const u32 *strides,
                             const u32 *offsets) {
    (void)device, (void)start;
    bound_vertices = count && buffers ? buffers[0] : 0;
    bound_stride = strides ? strides[0] : 0;
    bound_offset = offsets ? offsets[0] : 0;
}

static void Draw(void *device, u32 vertices, u32 start) {
    (void)device;
    resource *target = bound_target && bound_target->id ? bound_target : unshown;
    if (!target || !target->id || !bound_vertices || !bound_vertices->memory || vertices < 3) return;
    if (bound_stride < 8) return;
    float xy[16];
    if (vertices > 8) vertices = 8;
    for (u32 i = 0; i < vertices; i++) {
        const float *v = (const float *)(bound_vertices->memory + bound_offset + (start + i) * bound_stride);
        xy[i * 2] = v[0];
        xy[i * 2 + 1] = v[1];
    }
    const float colour[4] = {1.f, 1.f, 1.f, 1.f};
    rj_draw(target->id, xy, vertices, colour);
    unshown = target;
}

static void Flush(void *device) {
    (void)device;
    unshown = 0;
}

/* DXGI_DDI_ARG_PRESENT, as far as it is read. Handles are the driver's private pointers. */
typedef struct {
    void *device;
    resource *surface;
    u32 src_subresource;
    resource *destination;
    u32 dst_subresource;
    void *dxgi_context;
    u32 flags, flip_interval;
} present_args;

static result_t Present(present_args *a) {
    if (a->surface && a->surface->id) rj_graphics(RJ_SHOW, a->surface->id, 0, 0);
    return 0;
}

/* DXGI_DDI_ARG_BLT. A present may copy the back buffer; showing the source is enough here. */
typedef struct {
    void *device;
    resource *destination;
    u32 dst_subresource, left, top, right, bottom;
    resource *source;
} blt_args;

static result_t Blt(blt_args *a) {
    resource *shown = a->source && a->source->id ? a->source : a->destination;
    if (shown && shown->id) rj_graphics(RJ_SHOW, shown->id, 0, 0);
    return 0;
}

static result_t DxgiOk(void *args) {
    (void)args;
    return 0;
}

static void CheckFormatSupport(void *device, u32 format, u32 *support) {
    (void)device, (void)format;
    /* Buffer, vertex/index, textures, shader load/sample, mip, render target, blend, CPU lock. */
    *support = 0x1 | 0x2 | 0x4 | 0x10 | 0x20 | 0x40 | 0x80 | 0x100 | 0x200 | 0x1000 | 0x4000 |
               0x8000 | 0x20000;
}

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
    /* Places in D3D10DDI_DEVICEFUNCS. */
    a->functions[0] = (void *)ConstantUpdate;
    a->functions[7] = (void *)Draw;
    a->functions[8] = (void *)DynamicMap;
    a->functions[9] = (void *)ResourceUnmap;
    a->functions[11] = (void *)DynamicMap;
    a->functions[19] = (void *)DynamicMap;
    a->functions[15] = (void *)SetVertexBuffers;
    a->functions[20] = (void *)ResourceUnmap;
    a->functions[30] = (void *)SetRenderTargets;
    a->functions[39] = (void *)ResourceUpdate;
    a->functions[44] = (void *)ClearRenderTargetView;
    a->functions[48] = (void *)Flush;
    a->functions[52] = (void *)ResourceMap;
    a->functions[53] = (void *)ResourceUnmap;
    a->functions[56] = (void *)CalcPrivateResourceSize;
    a->functions[57] = (void *)CalcPrivateOpenedResourceSize;
    a->functions[58] = (void *)CreateResource;
    a->functions[59] = (void *)OpenResource;
    a->functions[60] = (void *)DestroyResource;
    a->functions[64] = (void *)CalcPrivateRenderTargetViewSize;
    a->functions[65] = (void *)CreateRenderTargetView;
    a->functions[95] = (void *)CheckFormatSupport;
    /* DXGI_DDI_BASE_FUNCTIONS has seven slots: Present, then Blt last. The device asked for
     * the 10.0 interface, so writing past those seven would spoil the runtime's table. */
    if (a->dxgi_functions) {
        for (int i = 0; i < 7; i++) a->dxgi_functions[i] = (void *)DxgiOk;
        a->dxgi_functions[0] = (void *)Present;
        a->dxgi_functions[6] = (void *)Blt;
    }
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
