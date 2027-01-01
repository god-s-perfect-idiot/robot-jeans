/* A native Windows (ARM32) test program of our own. It imports only from ntdll.dll and uses a
 * few parts of it that have to work: the process heap, string formatting, virtual memory. */
typedef unsigned short wchar16;
typedef unsigned long u32;
typedef long status_t;

typedef struct {
    unsigned short length, maximum;
    wchar16 *buffer;
} unicode_string;

__declspec(dllimport) status_t NtDisplayString(unicode_string *text);
__declspec(dllimport) status_t NtTerminateProcess(void *process, status_t status);
__declspec(dllimport) status_t NtAllocateVirtualMemory(void *process, void **base, u32 zero_bits,
                                                       u32 *size, u32 type, u32 protect);
__declspec(dllimport) void *RtlAllocateHeap(void *heap, u32 flags, u32 size);
__declspec(dllimport) unsigned char RtlFreeHeap(void *heap, u32 flags, void *block);
__declspec(dllimport) void RtlInitUnicodeString(unicode_string *s, const wchar16 *text);
__declspec(dllimport) int _snwprintf(wchar16 *out, unsigned int count, const wchar16 *format, ...);

void NtProcessStartup(unsigned char *peb) {
    void *heap = *(void **)(peb + 0x18);
    u32 sum = 0;

    for (u32 i = 1; i <= 200; i++) { /* exercise the Windows heap */
        u32 *p = RtlAllocateHeap(heap, 0, 16 + i * 40);
        if (!p) NtTerminateProcess((void *)-1, 1);
        p[0] = i;
        p[3] = i * 2;
        sum += p[0] + p[3];
        RtlFreeHeap(heap, 0, p);
    }

    void *base = 0;
    u32 size = 1 << 20;
    if (NtAllocateVirtualMemory((void *)-1, &base, 0, &size, 0x3000, 4) < 0)
        NtTerminateProcess((void *)-1, 2);
    ((volatile u32 *)base)[1000] = sum;

    wchar16 *line = RtlAllocateHeap(heap, 8, 512);
    _snwprintf(line, 255, L"Hello from Windows on ARM32: heap sum %u, new memory reads %u\n",
               (unsigned)sum, (unsigned)((volatile u32 *)base)[1000]);
    unicode_string text;
    RtlInitUnicodeString(&text, line);
    NtDisplayString(&text);
    NtTerminateProcess((void *)-1, 0);
}
