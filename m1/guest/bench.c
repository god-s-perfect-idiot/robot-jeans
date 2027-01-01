/* Benchmark kernels. Built twice from this one file: as a flat ARM32 (Thumb-2) image that
 * runs through the translator, and natively as the reference. No libc and no globals, so the
 * image needs no loader: each kernel takes a scratch buffer and returns a checksum. */
#include <stdint.h>
#include "bench.h"

#define NOINLINE __attribute__((noinline))

static uint32_t rng(uint32_t *s) {
    uint32_t x = *s;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return *s = x;
}

static uint32_t k_integer(uint8_t *scratch) {
    (void)scratch;
    uint32_t s = 0x12345678u, h = 0;
    for (uint32_t i = 1; i < 6000000u; i++) {
        uint32_t x = rng(&s);
        h = (h ^ x) * 0x01000193u;
        h += x / (i | 1u);
        h = (h << 7) | (h >> 25);
    }
    return h;
}

static uint32_t k_copy(uint8_t *scratch) {
    uint32_t *a = (uint32_t *)scratch, *b = a + (1u << 20);
    const uint32_t n = 1u << 20; /* 4 MB each */
    uint32_t sum = 0;
    for (uint32_t i = 0; i < n; i++) a[i] = i * 2654435761u;
    for (uint32_t pass = 0; pass < 8; pass++) {
        for (uint32_t i = 0; i < n; i++) b[i] = a[i] + pass;
        for (uint32_t i = 0; i < n; i++) sum += b[i];
    }
    return sum;
}

static uint32_t k_chase(uint8_t *scratch) {
    uint32_t *next = (uint32_t *)scratch;
    const uint32_t n = 1u << 18; /* 1 MB, one random cycle */
    uint32_t s = 7, p = 0;
    for (uint32_t i = 0; i < n; i++) next[i] = i;
    for (uint32_t i = n - 1; i > 0; i--) {
        uint32_t j = rng(&s) % i, t = next[i];
        next[i] = next[j];
        next[j] = t;
    }
    for (uint32_t i = 0; i < 4000000u; i++) p = next[p];
    return p;
}

static uint32_t k_float(uint8_t *scratch) {
    enum { N = 128 };
    float *a = (float *)scratch, *b = a + N * N, *c = b + N * N;
    for (int i = 0; i < N * N; i++) {
        a[i] = (float)(i % 17) * 0.25f;
        b[i] = (float)(i % 13) * 0.5f;
    }
    float total = 0.0f;
    for (int pass = 0; pass < 6; pass++) {
        for (int i = 0; i < N; i++)
            for (int j = 0; j < N; j++) {
                float acc = 0.0f;
                for (int k = 0; k < N; k++) acc += a[i * N + k] * b[k * N + j];
                c[i * N + j] = acc;
            }
        total += c[pass * (N + 1)];
    }
    union { float f; uint32_t u; } bits = { total };
    return bits.u;
}

/* A switch-based interpreter: unpredictable branches. */
static uint32_t k_branch(uint8_t *scratch) {
    uint8_t *code = scratch;
    uint32_t s = 99, acc = 1;
    for (uint32_t i = 0; i < 4096; i++) code[i] = rng(&s) & 7;
    for (uint32_t i = 0; i < 4000000u; i++) {
        switch (code[(i ^ (acc & 63)) & 4095]) {
        case 0: acc += i; break;
        case 1: acc ^= acc << 3; break;
        case 2: acc *= 33; break;
        case 3: acc -= i >> 2; break;
        case 4: acc = (acc >> 11) | (acc << 21); break;
        case 5: if (acc & 1) acc += 7; else acc >>= 1; break;
        case 6: acc += code[acc & 4095]; break;
        default: acc = ~acc; break;
        }
    }
    return acc;
}

/* Indirect calls and returns, as in COM-heavy Windows code. */
typedef uint32_t (*op_fn)(uint32_t);
static NOINLINE uint32_t op0(uint32_t x) { return x + 0x9e3779b9u; }
static NOINLINE uint32_t op1(uint32_t x) { return x ^ (x >> 15); }
static NOINLINE uint32_t op2(uint32_t x) { return x * 0x85ebca6bu; }
static NOINLINE uint32_t op3(uint32_t x) { return x ^ (x << 9); }

static uint32_t k_calls(uint8_t *scratch) {
    op_fn *table = (op_fn *)scratch;
    table[0] = op0;
    table[1] = op1;
    table[2] = op2;
    table[3] = op3;
    uint32_t x = 5;
    for (uint32_t i = 0; i < 3000000u; i++) x = table[(x >> 7) & 3](x) + i;
    return x;
}

static NOINLINE void quicksort(uint32_t *v, int lo, int hi) {
    while (lo < hi) {
        uint32_t pivot = v[lo + (hi - lo) / 2];
        int i = lo, j = hi;
        while (i <= j) {
            while (v[i] < pivot) i++;
            while (v[j] > pivot) j--;
            if (i <= j) {
                uint32_t t = v[i];
                v[i++] = v[j];
                v[j--] = t;
            }
        }
        if (j - lo < hi - i) {
            quicksort(v, lo, j);
            lo = i;
        } else {
            quicksort(v, i, hi);
            hi = j;
        }
    }
}

static uint32_t k_sort(uint8_t *scratch) {
    uint32_t *v = (uint32_t *)scratch;
    const int n = 300000;
    uint32_t s = 2026, h = 0;
    for (int i = 0; i < n; i++) v[i] = rng(&s);
    quicksort(v, 0, n - 1);
    for (int i = 0; i < n; i += 97) h = h * 31 + v[i];
    return h;
}

/* In the ARM32 image this table is the first thing in the file. */
#ifdef __arm__
__attribute__((section(".entries"), used))
#endif
const kernel_fn bench_kernels[BENCH_COUNT] = {
    k_integer, k_copy, k_chase, k_float, k_branch, k_calls, k_sort,
};
