/* The start of our own Direct3D user-mode driver (ARM32). The image's D3D11.DLL loads it because
 * our kernel names it as the display driver. It offers the Direct3D 10.0 interface, which is the
 * smaller one and enough for feature level 10. It can make buffers and textures, map them, clear a
 * render target, accept shader model 4 programs, and draw a triangle whose pixel shader samples a
 * texture, loops, branches on a texture coordinate, blends, and depth-tests. Every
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
enum { RJ_CREATE_TARGET = 1, RJ_CLEAR = 2, RJ_SHOW = 3, RJ_DRAW = 4, RJ_WRITE = 5 };
__attribute__((naked, noinline)) static long rj_graphics(u32 operation, u32 target, u32 a, u32 b) {
    __asm__ volatile("movw r12, #0x1f00\n svc #1\n bx lr\n");
}
__attribute__((naked, noinline)) static long rj_draw(u32 target, const float *xy, u32 vertices, const float *colour) {
    __asm__ volatile("push {r3}\n mov r3, r2\n mov r2, r1\n mov r1, r0\n movs r0, #4\n"
                     "movw r12, #0x1f00\n svc #1\n add sp, #4\n bx lr\n");
}
__attribute__((naked, noinline)) static long rj_write(u32 target, const u32 *pixels) {
    __asm__ volatile("mov r2, r1\n mov r1, r0\n movs r0, #5\n movw r12, #0x1f00\n svc #1\n bx lr\n");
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
    u32 count, offset[4], format[4], reg[4];
} layout;
typedef struct { resource *texture; } shader_view;
typedef struct {
    u32 enable, src, dest, op, src_alpha, dest_alpha, op_alpha, write_mask;
} blend_state;
typedef struct { resource *target; } depth_view;
typedef struct { u32 enable, write, func; } depth_state;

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
static resource *bound_vs_cb[4], *bound_ps_cb[4];
static resource *bound_ps_texture;
static u32 shader_stage; /* 0 vertex, 1 pixel */
static float last_clear[4] = {0, 0, 0, 1};
static u32 *frame_pixels;
static blend_state *bound_blend;
static float blend_factor[4] = {1, 1, 1, 1};
static depth_view *bound_depth_view;
static depth_state *bound_depth;
static u32 frame_fresh = 1;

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
    if (color) {
        last_clear[0] = color[0];
        last_clear[1] = color[1];
        last_clear[2] = color[2];
        last_clear[3] = color[3];
    }
    unshown = view->target;
    frame_fresh = 1;
}

static void SetTopology(void *device, u32 topology) {
    (void)device, (void)topology;
}

static void SetRenderTargets(void *device, target_view *const *views, u32 count, u32 keep, depth_view *depth) {
    (void)device, (void)keep;
    bound_target = count && views && views[0] ? views[0]->target : 0;
    bound_depth_view = depth;
}

static void SetVertexBuffers(void *device, u32 start, u32 count, resource *const *buffers, const u32 *strides,
                             const u32 *offsets) {
    (void)device, (void)start;
    bound_vertices = count && buffers ? buffers[0] : 0;
    bound_stride = strides ? strides[0] : 0;
    bound_offset = offsets ? offsets[0] : 0;
}

/* Shader model 4: opcode in bits 0-10, length in bits 24-30. Operands name a register file,
 * a write mask or swizzle, and an immediate index. */
enum { REG_TEMP = 0, REG_INPUT = 1, REG_OUTPUT = 2, REG_IMM = 4, REG_SAMPLER = 6, REG_TEXTURE = 7, REG_CB = 8 };

static u32 operand_words(const u32 *tokens, u32 at) {
    u32 token = tokens[at], n = 1;
    u32 comps = token & 3, type = (token >> 12) & 0xff, dims = (token >> 20) & 3;
    if (token >> 31) n++;
    if (type == REG_IMM) n += comps == 1 ? 1 : 4;
    else n += dims;
    return n;
}

static void sample_texture(float u, float v, float out[4]) {
    resource *t = bound_ps_texture;
    out[0] = out[1] = out[2] = 1.f;
    out[3] = 1.f;
    if (!t || !t->memory || !t->width || !t->height) {
        out[0] = 1.f;
        out[1] = 0.f;
        out[2] = 1.f;
        return;
    }
    if (u < 0.f) u = 0.f;
    if (v < 0.f) v = 0.f;
    if (u > 0.999f) u = 0.999f;
    if (v > 0.999f) v = 0.999f;
    u32 x = (u32)(u * t->width), y = (u32)(v * t->height);
    const unsigned char *p = t->memory + y * t->pitch + x * 4;
    out[0] = p[0] / 255.f;
    out[1] = p[1] / 255.f;
    out[2] = p[2] / 255.f;
    out[3] = p[3] / 255.f;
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
    } else if (type == REG_CB && dims >= 2) {
        u32 slot = tokens[index_at], vec = tokens[index_at + 1];
        resource **cbs = shader_stage ? bound_ps_cb : bound_vs_cb;
        resource *cb = slot < 4 ? cbs[slot] : 0;
        if (cb && cb->memory && (vec + 1) * 16 <= cb->bytes)
            copy_bytes((unsigned char *)raw, cb->memory + vec * 16, 16);
    }
    if (comps == 2 && mode == 1) {
        u32 swizzle = (token >> 4) & 0xff;
        for (u32 i = 0; i < 4; i++) out[i] = raw[swizzle ? ((token >> (4 + 2 * i)) & 3) : i];
    } else if ((comps == 2 && mode == 2) || (comps == 1 && mode == 2)) {
        float v = raw[(token >> 4) & 3];
        out[0] = out[1] = out[2] = out[3] = v;
    } else {
        for (u32 i = 0; i < 4; i++) out[i] = raw[i];
    }
}

static float bits_as_float(u32 bits) {
    union { u32 u; float f; } v;
    v.u = bits;
    return v.f;
}

static u32 float_as_bits(float value) {
    union { u32 u; float f; } v;
    v.f = value;
    return v.u;
}

static float compare_result(int truth) {
    return bits_as_float(truth ? 0xffffffffu : 0);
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

static float int_as_float(int value) {
    return bits_as_float((u32)value);
}

static int float_as_int(float value) {
    return (int)float_as_bits(value);
}

static float shader_sqrt(float x) {
    if (x <= 0.f) return 0.f;
    float g = x > 1.f ? x : 1.f;
    for (int i = 0; i < 16; i++) g = 0.5f * (g + x / g);
    return g;
}

static float shader_floor(float x) {
    int n = (int)x;
    float t = (float)n;
    if (x < 0.f && t != x) t -= 1.f;
    return t;
}

static u32 loop_end(const shader *s, u32 from) {
    u32 nest = 1, p = from;
    while (p < s->count) {
        u32 token = s->tokens[p], op = token & 0x7ff, length = (token >> 24) & 0x7f;
        if (!length || p + length > s->count) return 0xffffffffu;
        if (op == 0x30) nest++;
        else if (op == 0x16 && !--nest) return p;
        p += length;
    }
    return 0xffffffffu;
}

static int take_test(u32 token, float cond) {
    return ((token >> 18) & 1) ? float_as_bits(cond) != 0 : float_as_bits(cond) == 0;
}

static int run_shader(const shader *s, float regs[3][16][4]) {
    if (!s || !s->tokens || s->count < 2) return 0;
    int live[9];
    u32 depth = 0, i = 2, steps = 0, loop_sp = 0;
    u32 loop_body[8];
    live[0] = 1;
    while (i < s->count) {
        u32 token = s->tokens[i], op = token & 0x7ff, length = (token >> 24) & 0x7f;
        int running = 1;
        if (!length || i + length > s->count) return 0;
        if (++steps > 8192) return 0;
        for (u32 d = 0; d <= depth; d++)
            if (!live[d]) running = 0;
        if (op == 0x1f) { /* if */
            int take = 0;
            if (running) {
                float cond[4];
                read_operand(s->tokens, i + 1, regs, cond);
                take = take_test(token, cond[0]);
            }
            if (depth + 1 >= 9) return 0;
            live[++depth] = running && take;
        } else if (op == 0x12) { /* else */
            if (!depth) return 0;
            live[depth] = !live[depth];
            for (u32 d = 0; d < depth; d++)
                if (!live[d]) live[depth] = 0;
        } else if (op == 0x15) { /* endif */
            if (!depth) return 0;
            depth--;
        } else if (op == 0x30) { /* loop */
            if (!running) {
                u32 end = loop_end(s, i + length);
                if (end == 0xffffffffu) return 0;
                i = end + ((s->tokens[end] >> 24) & 0x7f);
                continue;
            }
            if (loop_sp >= 8) return 0;
            loop_body[loop_sp++] = i + length;
        } else if (op == 0x16) { /* endloop */
            if (!loop_sp) return 0;
            i = loop_body[loop_sp - 1];
            continue;
        } else if (op == 0x02 || op == 0x03 || op == 0x07 || op == 0x08) { /* break, breakc, continue, continuec */
            int take = op == 0x02 || op == 0x07;
            if (running && (op == 0x03 || op == 0x08)) {
                float cond[4];
                read_operand(s->tokens, i + 1, regs, cond);
                take = take_test(token, cond[0]);
            }
            if (running && take) {
                u32 end;
                if (!loop_sp) return 0;
                end = loop_end(s, i + length);
                if (end == 0xffffffffu) return 0;
                if (op == 0x02 || op == 0x03) {
                    loop_sp--;
                    i = end + ((s->tokens[end] >> 24) & 0x7f);
                } else {
                    i = end;
                }
                continue;
            }
        } else if (running && (op == 0x36 || op == 0x00 || op == 0x38 || op == 0x32 || op == 0x0e ||
                               op == 0x33 || op == 0x34 || op == 0x18 || op == 0x1d || op == 0x31 ||
                               op == 0x39 || op == 0x0f || op == 0x10 || op == 0x11 || op == 0x37 ||
                               op == 0x01 || op == 0x3c || op == 0x57 || op == 0x1e || op == 0x26 ||
                               op == 0x20 || op == 0x21 || op == 0x22 || op == 0x27)) {
            /* mov, add, mul, mad, div, min, max, compares, movc, and, or, xor, integer add/mul/compares */
            u32 dest = i + 1, src0 = dest + operand_words(s->tokens, dest);
            float a[4], b[4], c[4], value[4];
            read_operand(s->tokens, src0, regs, a);
            if (op == 0x36) {
                for (u32 k = 0; k < 4; k++) value[k] = a[k];
            } else {
                u32 src1 = src0 + operand_words(s->tokens, src0);
                read_operand(s->tokens, src1, regs, b);
                if (op == 0x32 || op == 0x37) {
                    u32 src2 = src1 + operand_words(s->tokens, src1);
                    read_operand(s->tokens, src2, regs, c);
                }
                if (op == 0x0f || op == 0x10 || op == 0x11) {
                    u32 n = op == 0x0f ? 2 : op == 0x10 ? 3 : 4;
                    float dot = 0;
                    for (u32 k = 0; k < n; k++) dot += a[k] * b[k];
                    for (u32 k = 0; k < 4; k++) value[k] = dot;
                } else {
                    for (u32 k = 0; k < 4; k++) {
                        int ia = float_as_int(a[k]), ib = float_as_int(b[k]);
                        if (op == 0x00) value[k] = a[k] + b[k];
                        else if (op == 0x38) value[k] = a[k] * b[k];
                        else if (op == 0x0e) value[k] = a[k] / b[k];
                        else if (op == 0x33) value[k] = a[k] < b[k] ? a[k] : b[k];
                        else if (op == 0x34) value[k] = a[k] > b[k] ? a[k] : b[k];
                        else if (op == 0x18) value[k] = compare_result(a[k] == b[k]);
                        else if (op == 0x1d) value[k] = compare_result(a[k] >= b[k]);
                        else if (op == 0x31) value[k] = compare_result(a[k] < b[k]);
                        else if (op == 0x39) value[k] = compare_result(a[k] != b[k]);
                        else if (op == 0x37) value[k] = float_as_bits(a[k]) ? b[k] : c[k];
                        else if (op == 0x01) value[k] = bits_as_float(float_as_bits(a[k]) & float_as_bits(b[k]));
                        else if (op == 0x3c) value[k] = bits_as_float(float_as_bits(a[k]) | float_as_bits(b[k]));
                        else if (op == 0x57) value[k] = bits_as_float(float_as_bits(a[k]) ^ float_as_bits(b[k]));
                        else if (op == 0x1e) value[k] = int_as_float(ia + ib);
                        else if (op == 0x26) value[k] = int_as_float(ia * ib);
                        else if (op == 0x20) value[k] = compare_result(ia == ib);
                        else if (op == 0x21) value[k] = compare_result(ia >= ib);
                        else if (op == 0x22) value[k] = compare_result(ia < ib);
                        else if (op == 0x27) value[k] = compare_result(ia != ib);
                        else value[k] = a[k] * b[k] + c[k];
                    }
                }
            }
            write_operand(s->tokens, dest, regs, value);
        } else if (running && (op == 0x1a || op == 0x1b || op == 0x2b || op == 0x3b || op == 0x43 ||
                               op == 0x4a || op == 0x4b)) {
            /* frc, ftoi, itof, not, round_z, rsq, sqrt */
            u32 dest = i + 1, src0 = dest + operand_words(s->tokens, dest);
            float a[4], value[4];
            read_operand(s->tokens, src0, regs, a);
            for (u32 k = 0; k < 4; k++) {
                if (op == 0x1a) value[k] = a[k] - shader_floor(a[k]);
                else if (op == 0x1b) value[k] = int_as_float((int)a[k]);
                else if (op == 0x2b) value[k] = (float)float_as_int(a[k]);
                else if (op == 0x3b) value[k] = bits_as_float(~float_as_bits(a[k]));
                else if (op == 0x43) value[k] = (float)(int)a[k];
                else if (op == 0x4b) value[k] = shader_sqrt(a[k]);
                else value[k] = 1.f / shader_sqrt(a[k] > 0.f ? a[k] : 0.f);
            }
            write_operand(s->tokens, dest, regs, value);
        } else if (running && op == 0x45) { /* sample */
            u32 dest = i + 1, coord = dest + operand_words(s->tokens, dest);
            float uv[4], value[4];
            read_operand(s->tokens, coord, regs, uv);
            sample_texture(uv[0], uv[1], value);
            write_operand(s->tokens, dest, regs, value);
        } else if (running && (op == 0x0d || op == 0x3f)) { /* discard, retc */
            float cond[4];
            read_operand(s->tokens, i + 1, regs, cond);
            if (take_test(token, cond[0])) return op == 0x0d ? 2 : 1;
        } else if (running && op == 0x3e) {
            return 1;
        } else if (running && op != 0x3a && op != 0x3e && (op < 0x58 || op > 0x68)) {
            return 0; /* not nop, ret or a declaration */
        }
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
    l->count = 0;
    if (!a || !a->elements) return;
    l->count = a->count > 4 ? 4 : a->count;
    for (u32 i = 0; i < l->count; i++) {
        l->offset[i] = a->elements[i].offset;
        l->format[i] = a->elements[i].format;
        l->reg[i] = a->elements[i].reg;
    }
}

static void SetConstantBuffers(resource **bound, u32 start, u32 count, resource *const *buffers) {
    for (u32 i = 0; i < count && start + i < 4; i++)
        bound[start + i] = buffers ? buffers[i] : 0;
}

static void VsSetConstantBuffers(void *device, u32 start, u32 count, resource *const *buffers) {
    (void)device;
    SetConstantBuffers(bound_vs_cb, start, count, buffers);
}

static void PsSetConstantBuffers(void *device, u32 start, u32 count, resource *const *buffers) {
    (void)device;
    SetConstantBuffers(bound_ps_cb, start, count, buffers);
}

static u32 CalcPrivateShaderResourceViewSize(void *device, const void *a) {
    (void)device, (void)a;
    return sizeof(shader_view);
}

static void CreateShaderResourceView(void *device, resource *const *a, shader_view *view, void *runtime) {
    (void)device, (void)runtime;
    view->texture = a ? *a : 0;
}

static void PsSetShaderResources(void *device, u32 start, u32 count, shader_view *const *views) {
    (void)device, (void)start;
    bound_ps_texture = count && views && views[0] ? views[0]->texture : 0;
}

static u32 CalcPrivateSamplerSize(void *device, const void *a) {
    (void)device, (void)a;
    return 16;
}

static void CreateSampler(void *device, const void *a, void *sampler, void *runtime) {
    (void)device, (void)a, (void)sampler, (void)runtime;
}

static void PsSetSamplers(void *device, u32 start, u32 count, void *const *samplers) {
    (void)device, (void)start, (void)count, (void)samplers;
}

static void SetInputLayout(void *device, layout *l) {
    (void)device;
    bound_layout = l;
}

static u32 CalcPrivateBlendStateSize(void *device, const void *a) {
    (void)device, (void)a;
    return sizeof(blend_state);
}

static void CreateBlendState(void *device, const u32 *desc, blend_state *state, void *runtime) {
    (void)device, (void)runtime;
    state->enable = 0;
    state->src = 2;
    state->dest = 1;
    state->op = 1;
    state->src_alpha = 2;
    state->dest_alpha = 1;
    state->op_alpha = 1;
    state->write_mask = 0xf;
    if (!desc) return;
    /* This runtime passes the 10.1 blend description: two flags, then one target's fields. */
    state->enable = desc[2];
    state->src = desc[3];
    state->dest = desc[4];
    state->op = desc[5];
    state->src_alpha = desc[6];
    state->dest_alpha = desc[7];
    state->op_alpha = desc[8];
    state->write_mask = desc[9] & 0xf;
}

static void DestroyBlendState(void *device, blend_state *state) {
    (void)device, (void)state;
}

static u32 CalcPrivateDepthStencilViewSize(void *device, const void *a) {
    (void)device, (void)a;
    return sizeof(depth_view);
}

static void CreateDepthStencilView(void *device, resource *const *a, depth_view *view, void *runtime) {
    (void)device, (void)runtime;
    view->target = a ? *a : 0;
}

static void DestroyDepthStencilView(void *device, depth_view *view) {
    (void)device, (void)view;
}

static u32 CalcPrivateDepthStencilStateSize(void *device, const void *a) {
    (void)device, (void)a;
    return sizeof(depth_state);
}

static void CreateDepthStencilState(void *device, const u32 *desc, depth_state *state, void *runtime) {
    (void)device, (void)runtime;
    state->enable = 0;
    state->write = 1;
    state->func = 2;
    if (!desc) return;
    state->enable = desc[0];
    state->write = desc[1];
    state->func = desc[2];
}

static void DestroyDepthStencilState(void *device, depth_state *state) {
    (void)device, (void)state;
}

static void SetDepthStencilState(void *device, depth_state *state, u32 stencil_ref) {
    (void)device, (void)stencil_ref;
    bound_depth = state;
}

static void ClearDepthStencilView(void *device, depth_view *view, u32 flags, float depth, u32 stencil) {
    (void)device, (void)stencil;
    resource *r = view ? view->target : 0;
    if (!r || !r->memory || !(flags & 1)) return;
    if (depth < 0.f || depth > 1.f) depth = 1.f;
    float *values = (float *)r->memory;
    u32 count = r->bytes / 4;
    for (u32 i = 0; i < count; i++) values[i] = depth;
}

static int depth_pass(float z, float stored, u32 func) {
    if (func == 1) return 0;
    if (func == 2) return z < stored;
    if (func == 3) return z == stored;
    if (func == 4) return z <= stored;
    if (func == 5) return z > stored;
    if (func == 6) return z != stored;
    if (func == 7) return z >= stored;
    return 1;
}

static void SetBlendState(void *device, blend_state *state, const float *factor, u32 mask) {
    (void)device, (void)mask;
    bound_blend = state;
    if (factor) {
        blend_factor[0] = factor[0];
        blend_factor[1] = factor[1];
        blend_factor[2] = factor[2];
        blend_factor[3] = factor[3];
    }
}

static u32 pack_colour(const float rgba[4]);

static float blend_channel(u32 factor, float src, float dest, float src_a, float dest_a, u32 channel) {
    if (factor == 1) return 0;
    if (factor == 2) return 1;
    if (factor == 3) return src;
    if (factor == 4) return 1.f - src;
    if (factor == 5) return src_a;
    if (factor == 6) return 1.f - src_a;
    if (factor == 7) return dest_a;
    if (factor == 8) return 1.f - dest_a;
    if (factor == 9) return dest;
    if (factor == 10) return 1.f - dest;
    if (factor == 14) return blend_factor[channel];
    if (factor == 15) return 1.f - blend_factor[channel];
    return 1;
}

static u32 blend_pixel(u32 dest_packed, const float src[4]) {
    float d[4], out[4];
    d[0] = ((dest_packed >> 16) & 255) / 255.f;
    d[1] = ((dest_packed >> 8) & 255) / 255.f;
    d[2] = (dest_packed & 255) / 255.f;
    d[3] = (dest_packed >> 24) / 255.f;
    if (!bound_blend || !bound_blend->enable) return pack_colour(src);
    for (u32 i = 0; i < 3; i++) {
        float s = src[i] * blend_channel(bound_blend->src, src[i], d[i], src[3], d[3], i);
        float t = d[i] * blend_channel(bound_blend->dest, src[i], d[i], src[3], d[3], i);
        if (bound_blend->op == 2) out[i] = s - t;
        else if (bound_blend->op == 3) out[i] = t - s;
        else if (bound_blend->op == 4) out[i] = s < t ? s : t;
        else if (bound_blend->op == 5) out[i] = s > t ? s : t;
        else out[i] = s + t;
    }
    {
        float s = src[3] * blend_channel(bound_blend->src_alpha, src[3], d[3], src[3], d[3], 3);
        float t = d[3] * blend_channel(bound_blend->dest_alpha, src[3], d[3], src[3], d[3], 3);
        if (bound_blend->op_alpha == 2) out[3] = s - t;
        else if (bound_blend->op_alpha == 3) out[3] = t - s;
        else out[3] = s + t;
    }
    if (!(bound_blend->write_mask & 1)) out[0] = d[0];
    if (!(bound_blend->write_mask & 2)) out[1] = d[1];
    if (!(bound_blend->write_mask & 4)) out[2] = d[2];
    if (!(bound_blend->write_mask & 8)) out[3] = d[3];
    return pack_colour(out);
}

static void clear_regs(float regs[3][16][4]) {
    for (u32 a = 0; a < 3; a++)
        for (u32 b = 0; b < 16; b++)
            for (u32 c = 0; c < 4; c++) regs[a][b][c] = 0;
}

static u32 pack_colour(const float rgba[4]) {
    u32 c[4];
    for (u32 i = 0; i < 4; i++) {
        float v = rgba[i];
        if (v < 0.f) v = 0.f;
        if (v > 1.f) v = 1.f;
        c[i] = (u32)(v * 255.f + 0.5f);
    }
    return c[3] << 24 | c[0] << 16 | c[1] << 8 | c[2];
}

static void Draw(void *device, u32 vertices, u32 start) {
    (void)device;
    resource *target = bound_target && bound_target->id ? bound_target : unshown;
    if (!target || !target->id || !bound_vertices || !bound_vertices->memory || vertices < 3) return;
    if (bound_stride < 8) return;
    float xy[16], uv[16], zz[8];
    float colour[4] = {1.f, 1.f, 1.f, 1.f};
    if (vertices > 8) vertices = 8;
    shader_stage = 0;
    for (u32 i = 0; i < vertices; i++) {
        const unsigned char *base = bound_vertices->memory + bound_offset + (start + i) * bound_stride;
        const float *v = (const float *)base;
        const float *t = bound_stride >= 16 ? (const float *)(base + 8) : v;
        float z = bound_stride >= 20 ? v[2] : 0.f;
        if (bound_layout && bound_layout->count) {
            v = (const float *)(base + bound_layout->offset[0]);
            if (bound_layout->count > 1) t = (const float *)(base + bound_layout->offset[1]);
            z = bound_layout->format[0] == 6 ? v[2] : 0.f;
        }
        uv[i * 2] = t[0];
        uv[i * 2 + 1] = t[1];
        zz[i] = z;
        if (bound_vs) {
            float regs[3][16][4];
            clear_regs(regs);
            u32 pos = bound_layout && bound_layout->count ? bound_layout->reg[0] : 0;
            u32 tex = bound_layout && bound_layout->count > 1 ? bound_layout->reg[1] : 1;
            if (pos >= 16) pos = 0;
            if (tex >= 16) tex = 1;
            regs[REG_INPUT][pos][0] = v[0];
            regs[REG_INPUT][pos][1] = v[1];
            regs[REG_INPUT][pos][2] = z;
            regs[REG_INPUT][tex][0] = t[0];
            regs[REG_INPUT][tex][1] = t[1];
            if (!run_shader(bound_vs, regs)) return;
            xy[i * 2] = regs[REG_OUTPUT][0][0];
            xy[i * 2 + 1] = regs[REG_OUTPUT][0][1];
            zz[i] = regs[REG_OUTPUT][0][3] != 0.f ? regs[REG_OUTPUT][0][2] / regs[REG_OUTPUT][0][3]
                                                 : regs[REG_OUTPUT][0][2];
            uv[i * 2] = regs[REG_OUTPUT][1][0];
            uv[i * 2 + 1] = regs[REG_OUTPUT][1][1];
        } else {
            xy[i * 2] = v[0];
            xy[i * 2 + 1] = v[1];
        }
    }
    if (bound_ps && bound_ps_texture) {
        if (!frame_pixels) frame_pixels = (u32 *)alloc_bytes(720 * 1280 * 4);
        if (!frame_pixels) return;
        if (frame_fresh) {
            u32 clear = pack_colour(last_clear);
            for (u32 i = 0; i < 720 * 1280; i++) frame_pixels[i] = clear;
            frame_fresh = 0;
        }
        shader_stage = 1;
        for (u32 tri = 1; tri + 1 < vertices; tri++) {
            float x0 = (xy[0] * 0.5f + 0.5f) * 720.f, y0 = (0.5f - xy[1] * 0.5f) * 1280.f;
            float x1 = (xy[tri * 2] * 0.5f + 0.5f) * 720.f, y1 = (0.5f - xy[tri * 2 + 1] * 0.5f) * 1280.f;
            float x2 = (xy[tri * 2 + 2] * 0.5f + 0.5f) * 720.f, y2 = (0.5f - xy[tri * 2 + 3] * 0.5f) * 1280.f;
            float area = (x2 - x0) * (y1 - y0) - (y2 - y0) * (x1 - x0);
            if (area == 0.f) continue;
            float minx = x0 < x1 ? x0 : x1, maxx = x0 > x1 ? x0 : x1;
            float miny = y0 < y1 ? y0 : y1, maxy = y0 > y1 ? y0 : y1;
            if (x2 < minx) minx = x2;
            if (x2 > maxx) maxx = x2;
            if (y2 < miny) miny = y2;
            if (y2 > maxy) maxy = y2;
            int x0i = (int)minx - 1, y0i = (int)miny - 1, x1i = (int)maxx + 1, y1i = (int)maxy + 1;
            if (x0i < 0) x0i = 0;
            if (y0i < 0) y0i = 0;
            if (x1i > 719) x1i = 719;
            if (y1i > 1279) y1i = 1279;
            for (int y = y0i; y <= y1i; y++) {
                for (int x = x0i; x <= x1i; x++) {
                    float px = x + 0.5f, py = y + 0.5f;
                    float w0 = (px - x1) * (y2 - y1) - (py - y1) * (x2 - x1);
                    float w1 = (px - x2) * (y0 - y2) - (py - y2) * (x0 - x2);
                    float w2 = (px - x0) * (y1 - y0) - (py - y0) * (x1 - x0);
                    if (!((w0 >= 0 && w1 >= 0 && w2 >= 0) || (w0 <= 0 && w1 <= 0 && w2 <= 0))) continue;
                    float a0 = w0 / area, a1 = w1 / area, a2 = w2 / area;
                    float z = a0 * zz[0] + a1 * zz[tri] + a2 * zz[tri + 1];
                    resource *depth = bound_depth_view ? bound_depth_view->target : 0;
                    float *depth_values = depth && depth->memory ? (float *)depth->memory : 0;
                    u32 depth_at = (u32)y * 720 + (u32)x;
                    if (depth_values && bound_depth && bound_depth->enable && depth_at < depth->bytes / 4 &&
                        !depth_pass(z, depth_values[depth_at], bound_depth->func))
                        continue;
                    float regs[3][16][4];
                    clear_regs(regs);
                    regs[REG_INPUT][1][0] = a0 * uv[0] + a1 * uv[tri * 2] + a2 * uv[tri * 2 + 2];
                    regs[REG_INPUT][1][1] = a0 * uv[1] + a1 * uv[tri * 2 + 1] + a2 * uv[tri * 2 + 3];
                    {
                        int ran = run_shader(bound_ps, regs);
                        if (!ran) return;
                        if (ran == 2) continue;
                    }
                    if (depth_values && bound_depth && bound_depth->enable && bound_depth->write &&
                        depth_at < depth->bytes / 4)
                        depth_values[depth_at] = z;
                    frame_pixels[y * 720 + x] = blend_pixel(frame_pixels[y * 720 + x], regs[REG_OUTPUT][0]);
                }
            }
        }
        rj_write(target->id, frame_pixels);
        unshown = target;
        return;
    }
    if (bound_ps) {
        float regs[3][16][4];
        clear_regs(regs);
        shader_stage = 1;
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
               0x8000 | 0x10000 | 0x20000;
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
    a->functions[1] = (void *)VsSetConstantBuffers;
    a->functions[2] = (void *)PsSetShaderResources;
    a->functions[3] = (void *)SetPixelShader;
    a->functions[4] = (void *)PsSetSamplers;
    a->functions[5] = (void *)SetVertexShader;
    a->functions[7] = (void *)Draw;
    a->functions[13] = (void *)PsSetConstantBuffers;
    a->functions[8] = (void *)DynamicMap;
    a->functions[9] = (void *)ResourceUnmap;
    a->functions[11] = (void *)DynamicMap;
    a->functions[14] = (void *)SetInputLayout;
    a->functions[19] = (void *)DynamicMap;
    a->functions[15] = (void *)SetVertexBuffers;
    a->functions[20] = (void *)ResourceUnmap;
    a->functions[23] = (void *)SetTopology;
    a->functions[30] = (void *)SetRenderTargets;
    a->functions[33] = (void *)SetBlendState;
    a->functions[34] = (void *)SetDepthStencilState;
    a->functions[39] = (void *)ResourceUpdate;
    a->functions[44] = (void *)ClearRenderTargetView;
    a->functions[45] = (void *)ClearDepthStencilView;
    a->functions[48] = (void *)Flush;
    a->functions[52] = (void *)ResourceMap;
    a->functions[53] = (void *)ResourceUnmap;
    a->functions[56] = (void *)CalcPrivateResourceSize;
    a->functions[57] = (void *)CalcPrivateOpenedResourceSize;
    a->functions[58] = (void *)CreateResource;
    a->functions[59] = (void *)OpenResource;
    a->functions[60] = (void *)DestroyResource;
    a->functions[61] = (void *)CalcPrivateShaderResourceViewSize;
    a->functions[62] = (void *)CreateShaderResourceView;
    a->functions[64] = (void *)CalcPrivateRenderTargetViewSize;
    a->functions[65] = (void *)CreateRenderTargetView;
    a->functions[67] = (void *)CalcPrivateDepthStencilViewSize;
    a->functions[68] = (void *)CreateDepthStencilView;
    a->functions[69] = (void *)DestroyDepthStencilView;
    a->functions[70] = (void *)CalcPrivateElementLayoutSize;
    a->functions[71] = (void *)CreateElementLayout;
    a->functions[73] = (void *)CalcPrivateBlendStateSize;
    a->functions[74] = (void *)CreateBlendState;
    a->functions[75] = (void *)DestroyBlendState;
    a->functions[76] = (void *)CalcPrivateDepthStencilStateSize;
    a->functions[77] = (void *)CreateDepthStencilState;
    a->functions[78] = (void *)DestroyDepthStencilState;
    a->functions[82] = (void *)CalcPrivateShaderSize;
    a->functions[83] = (void *)CreateShader;
    a->functions[84] = (void *)CreateShader;
    a->functions[85] = (void *)CreateShader;
    a->functions[88] = (void *)DestroyShader;
    a->functions[89] = (void *)CalcPrivateSamplerSize;
    a->functions[90] = (void *)CreateSampler;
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
