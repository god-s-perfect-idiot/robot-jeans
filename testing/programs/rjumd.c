/* The start of our own Direct3D user-mode driver (ARM32). The image's D3D11.DLL loads it because
 * our kernel names it as the display driver. It offers the Direct3D 10.0 interface, which is the
 * smaller one and enough for feature level 10. It can make buffers and textures, map them, clear a
 * render target, accept shader model 4 programs, and draw a triangle from a vertex buffer. Every
 * other drawing function only reports, by its place in the table, that the runtime called it. The
 * drawing itself is done by our kernel.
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
typedef struct {
    u32 *tokens;
    u32 count;
} shader;
typedef struct {
    u32 offset, format, reg;
} layout;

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
static shader *bound_vs, *bound_ps;
static layout *bound_layout;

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

/* Shader model 4: opcode in bits 0-10, length in bits 24-30. Operands name a register file,
 * a write mask or swizzle, and an immediate index. This runs mov, dcl and ret only. */
enum { REG_TEMP = 0, REG_INPUT = 1, REG_OUTPUT = 2, REG_IMM = 4 };

static u32 operand_words(const u32 *tokens, u32 at) {
    u32 token = tokens[at], n = 1;
    u32 comps = token & 3, type = (token >> 12) & 0xff, dims = (token >> 20) & 3;
    if (token >> 31) n++;
    if (type == REG_IMM) n += comps == 1 ? 1 : 4;
    else n += dims;
    return n;
}

static void read_operand(const u32 *tokens, u32 at, float regs[3][16][4], float out[4]) {
    u32 token = tokens[at], comps = token & 3, mode = (token >> 2) & 3;
    u32 type = (token >> 12) & 0xff, dims = (token >> 20) & 3;
    u32 index_at = at + 1 + (token >> 31);
    float raw[4] = {0, 0, 0, 0};
    if (type == REG_IMM) {
        u32 n = comps == 1 ? 1 : 4;
        for (u32 i = 0; i < n; i++) raw[i] = ((const float *)tokens)[index_at + i];
        if (n == 1) raw[1] = raw[2] = raw[3] = raw[0];
    } else if (type <= REG_OUTPUT && dims) {
        u32 reg = tokens[index_at];
        if (reg < 16) copy_bytes((unsigned char *)raw, (const unsigned char *)regs[type][reg], 16);
    }
    if (comps == 2 && mode == 1) {
        for (u32 i = 0; i < 4; i++) out[i] = raw[(token >> (4 + 2 * i)) & 3];
    } else if (comps == 2 && mode == 2) {
        float v = raw[(token >> 4) & 3];
        out[0] = out[1] = out[2] = out[3] = v;
    } else {
        for (u32 i = 0; i < 4; i++) out[i] = raw[i];
    }
}

static void write_operand(const u32 *tokens, u32 at, float regs[3][16][4], const float value[4]) {
    u32 token = tokens[at], type = (token >> 12) & 0xff, dims = (token >> 20) & 3;
    u32 mask = (token >> 4) & 0xf, index_at = at + 1 + (token >> 31);
    if (type > REG_OUTPUT || !dims) return;
    u32 reg = tokens[index_at];
    if (reg >= 16) return;
    for (u32 i = 0; i < 4; i++)
        if (mask & (1u << i)) regs[type][reg][i] = value[i];
}

static int run_shader(const shader *s, float regs[3][16][4]) {
    if (!s || !s->tokens || s->count < 2) return 0;
    u32 i = 2;
    while (i < s->count) {
        u32 token = s->tokens[i], op = token & 0x7ff, length = (token >> 24) & 0x7f;
        if (!length || i + length > s->count) return 0;
        if (op == 0x36) { /* mov */
            u32 dest = i + 1, src = dest + operand_words(s->tokens, dest);
            float value[4];
            read_operand(s->tokens, src, regs, value);
            write_operand(s->tokens, dest, regs, value);
        } else if (op != 0x3e && (op < 0x5f || op > 0x68)) {
            return 0; /* not ret or a declaration */
        }
        if (op == 0x3e) return 1;
        i += length;
    }
    return 1;
}

static u32 CalcPrivateShaderSize(void *device, const u32 *code, const void *signatures) {
    (void)device, (void)code, (void)signatures;
    return sizeof(shader);
}

static void CreateShader(void *device, const u32 *code, shader *s, void *runtime, const void *signatures) {
    (void)device, (void)runtime, (void)signatures;
    s->tokens = 0;
    s->count = 0;
    if (!code) return;
    const u32 *tokens = code;
    if (code[0] == 0x43425844) { /* DXBC container: find the SHDR program */
        u32 bytes = code[6], chunks = code[7];
        if (bytes < 32 || bytes > 0x10000 || chunks > 16) return;
        tokens = 0;
        for (u32 i = 0; i < chunks; i++) {
            u32 offset = code[8 + i];
            if (offset + 8 > bytes) return;
            const u32 *chunk = (const u32 *)((const unsigned char *)code + offset);
            if (chunk[0] == 0x52444853) { /* SHDR */
                tokens = chunk + 2;
                break;
            }
        }
        if (!tokens) return;
    }
    u32 count = tokens[1];
    if (count < 2 || count > 4096) return;
    s->tokens = (u32 *)alloc_bytes(count * 4);
    if (!s->tokens) return;
    copy_bytes((unsigned char *)s->tokens, (const unsigned char *)tokens, count * 4);
    s->count = count;
}

static void DestroyShader(void *device, shader *s) {
    (void)device;
    if (s) s->tokens = 0;
}

static void SetVertexShader(void *device, shader *s) {
    (void)device;
    bound_vs = s;
}

static void SetPixelShader(void *device, shader *s) {
    (void)device;
    bound_ps = s;
}

static u32 CalcPrivateElementLayoutSize(void *device, const void *a) {
    (void)device, (void)a;
    return sizeof(layout);
}

typedef struct {
    u32 slot, offset, format, klass, step, reg;
} element_desc;
typedef struct {
    const element_desc *elements;
    u32 count;
} create_layout;

static void CreateElementLayout(void *device, const create_layout *a, layout *l, void *runtime) {
    (void)device, (void)runtime;
    l->offset = 0;
    l->format = 0;
    l->reg = 0;
    if (a && a->count && a->elements) {
        l->offset = a->elements[0].offset;
        l->format = a->elements[0].format;
        l->reg = a->elements[0].reg;
    }
}

static void SetInputLayout(void *device, layout *l) {
    (void)device;
    bound_layout = l;
}

static void Draw(void *device, u32 vertices, u32 start) {
    (void)device;
    resource *target = bound_target && bound_target->id ? bound_target : unshown;
    if (!target || !target->id || !bound_vertices || !bound_vertices->memory || vertices < 3) return;
    if (bound_stride < 8) return;
    float xy[16];
    float colour[4] = {1.f, 1.f, 1.f, 1.f};
    if (vertices > 8) vertices = 8;
    for (u32 i = 0; i < vertices; i++) {
        const unsigned char *base = bound_vertices->memory + bound_offset + (start + i) * bound_stride;
        if (bound_layout) base += bound_layout->offset;
        const float *v = (const float *)base;
        if (bound_vs) {
            float regs[3][16][4];
            for (u32 a = 0; a < 3; a++)
                for (u32 b = 0; b < 16; b++)
                    for (u32 c = 0; c < 4; c++) regs[a][b][c] = 0;
            u32 reg = bound_layout ? bound_layout->reg : 0;
            regs[REG_INPUT][reg][0] = v[0];
            regs[REG_INPUT][reg][1] = v[1];
            if (!run_shader(bound_vs, regs)) return;
            xy[i * 2] = regs[REG_OUTPUT][0][0];
            xy[i * 2 + 1] = regs[REG_OUTPUT][0][1];
        } else {
            xy[i * 2] = v[0];
            xy[i * 2 + 1] = v[1];
        }
    }
    if (bound_ps) {
        float regs[3][16][4];
        for (u32 a = 0; a < 3; a++)
            for (u32 b = 0; b < 16; b++)
                for (u32 c = 0; c < 4; c++) regs[a][b][c] = 0;
        if (!run_shader(bound_ps, regs)) return;
        for (u32 i = 0; i < 4; i++) colour[i] = regs[REG_OUTPUT][0][i];
    }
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
    a->functions[3] = (void *)SetPixelShader;
    a->functions[5] = (void *)SetVertexShader;
    a->functions[7] = (void *)Draw;
    a->functions[8] = (void *)DynamicMap;
    a->functions[9] = (void *)ResourceUnmap;
    a->functions[11] = (void *)DynamicMap;
    a->functions[14] = (void *)SetInputLayout;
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
    a->functions[71] = (void *)CalcPrivateElementLayoutSize;
    a->functions[72] = (void *)CreateElementLayout;
    a->functions[81] = (void *)CalcPrivateShaderSize;
    a->functions[82] = (void *)CreateShader;
    a->functions[83] = (void *)CreateShader;
    a->functions[84] = (void *)CreateShader;
    a->functions[85] = (void *)CreateShader;
    a->functions[87] = (void *)DestroyShader;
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
