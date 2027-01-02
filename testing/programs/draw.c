/* A Windows (ARM32) drawing program of our own. It paints frames into its own memory and puts
 * them on the screen with the DirectX kernel calls in the image's gdi32.dll, which are all the
 * drawing that library offers on a phone. The structures follow the public Windows Driver Kit
 * declarations (d3dkmthk.h), cut to what is used. */
typedef unsigned short wchar16;
typedef unsigned int u32;
typedef long status_t;

__declspec(dllimport) status_t NtTerminateProcess(void *process, status_t status);
__declspec(dllimport) status_t NtAllocateVirtualMemory(void *process, void **base, u32 zero_bits,
                                                       u32 *size, u32 type, u32 protect);

typedef struct { u32 adapter, luid_low, luid_high, sources, precise; } adapter_info;
typedef struct { u32 count; adapter_info adapters[16]; } enum_adapters;
typedef struct {
    u32 adapter, flags, device;
    void *commands; u32 commands_size;
    void *allocations; u32 allocations_size;
    void *patches; u32 patches_size;
} create_device;
typedef struct { u32 width, height; } surface_description; /* our driver's private data */
typedef struct {
    u32 allocation;
    const void *memory;
    void *private_data; u32 private_size;
    u32 source, flags;
} allocation_info;
typedef struct {
    u32 device, resource, global_share;
    const void *runtime_data; u32 runtime_data_size;
    void *driver_data; u32 driver_data_size;
    u32 count; allocation_info *info;
    u32 flags; void *runtime_resource;
} create_allocation;
typedef struct {
    u32 device;
    void *window;
    u32 source, surface, destination_surface, color;
    int destination[4], source_rect[4];
    u32 sub_rects; const void *rects;
    u32 present_count, flip_interval, flags;
    u32 rest[32];
} present;

__declspec(dllimport) status_t D3DKMTEnumAdapters(enum_adapters *);
__declspec(dllimport) status_t D3DKMTCreateDevice(create_device *);
__declspec(dllimport) status_t D3DKMTCreateAllocation(create_allocation *);
__declspec(dllimport) status_t D3DKMTPresent(present *);

enum { WIDTH = 720, HEIGHT = 1280, FRAMES = 300 };

static void check(status_t status, int step) {
    if (status < 0) NtTerminateProcess((void *)-1, step);
}

static void fill(u32 *screen, int x, int y, int w, int h, u32 color) {
    for (int row = y; row < y + h; row++)
        for (int column = x; column < x + w; column++)
            if ((unsigned)row < HEIGHT && (unsigned)column < WIDTH) screen[row * WIDTH + column] = color;
}

/* Our own 5x7 letters, one byte a row. */
static const unsigned char letters[][7] = {
    {30, 17, 17, 30, 20, 18, 17}, /* R */ {14, 17, 17, 17, 17, 17, 14}, /* O */
    {30, 17, 17, 30, 17, 17, 30}, /* B */ {31, 4, 4, 4, 4, 4, 4},       /* T */
    {7, 2, 2, 2, 2, 18, 12},      /* J */ {31, 16, 16, 30, 16, 16, 31}, /* E */
    {14, 17, 17, 31, 17, 17, 17}, /* A */ {17, 25, 21, 19, 17, 17, 17}, /* N */
    {15, 16, 16, 14, 1, 1, 30},   /* S */
};
static const int title[] = {0, 1, 2, 1, 3, -1, 4, 5, 6, 7, 8}; /* ROBOT JEANS */

static void draw(u32 *screen, int frame) {
    for (int y = 0; y < HEIGHT; y++) { /* a denim-blue gradient that scrolls */
        u32 shade = (u32)((y + frame * 4) & 511);
        if (shade > 255) shade = 511 - shade;
        u32 color = 0xFF000000u | (20 + shade / 8) << 16 | (40 + shade / 5) << 8 | (90 + shade / 2);
        for (int x = 0; x < WIDTH; x++) screen[y * WIDTH + x] = color;
    }
    for (int i = 0; i < (int)(sizeof title / sizeof *title); i++) {
        if (title[i] < 0) continue;
        for (int row = 0; row < 7; row++)
            for (int bit = 0; bit < 5; bit++)
                if (letters[title[i]][row] & (16 >> bit))
                    fill(screen, 30 + i * 60 + bit * 10, 200 + row * 10, 9, 9, 0xFFFFFFFFu);
    }
    int x = frame * 7 % (2 * (WIDTH - 160)), y = frame * 11 % (2 * (HEIGHT - 560));
    if (x > WIDTH - 160) x = 2 * (WIDTH - 160) - x;
    if (y > HEIGHT - 560) y = 2 * (HEIGHT - 560) - y;
    fill(screen, x, 400 + y, 160, 160, 0xFFE8A33Du); /* a bouncing square, stitch orange */
}

void NtProcessStartup(void *peb) {
    (void)peb;
    static enum_adapters adapters;
    check(D3DKMTEnumAdapters(&adapters), 1);
    static create_device device;
    device.adapter = adapters.adapters[0].adapter;
    check(D3DKMTCreateDevice(&device), 2);

    void *screen = 0;
    u32 size = WIDTH * HEIGHT * 4;
    check(NtAllocateVirtualMemory((void *)-1, &screen, 0, &size, 0x3000, 4), 3);
    static surface_description description = {WIDTH, HEIGHT};
    static allocation_info info;
    info.memory = screen;
    info.private_data = &description;
    info.private_size = sizeof description;
    static create_allocation allocation;
    allocation.device = device.device;
    allocation.count = 1;
    allocation.info = &info;
    check(D3DKMTCreateAllocation(&allocation), 4);

    static present show;
    show.device = device.device;
    show.surface = info.allocation;
    for (int frame = 0; frame < FRAMES; frame++) {
        draw(screen, frame);
        check(D3DKMTPresent(&show), 5);
    }
    NtTerminateProcess((void *)-1, 0);
}
