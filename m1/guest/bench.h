#pragma once
#include <stdint.h>

#define BENCH_COUNT 7
#define BENCH_SCRATCH_BYTES (8u << 20)

typedef uint32_t (*kernel_fn)(uint8_t *scratch);

#ifdef __cplusplus
extern "C"
#else
extern
#endif
const kernel_fn bench_kernels[BENCH_COUNT];
