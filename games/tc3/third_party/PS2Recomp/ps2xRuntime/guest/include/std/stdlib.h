#pragma once
// [cz-recomp] 2026-11-26: see <cstdint> here. Clang's own intrinsics headers (mm_malloc.h) include <stdlib.h> for an
// aligned-allocation helper the game code never calls; declarations only, so a call would fail to link.
#include <cstdint>
#ifdef __cplusplus
extern "C" {
#endif
void *malloc(size_t size);
void *calloc(size_t count, size_t size);
void *realloc(void *pointer, size_t size);
void free(void *pointer);
void *_aligned_malloc(size_t size, size_t alignment);
void _aligned_free(void *pointer);
int posix_memalign(void **pointer, size_t alignment, size_t size);
void abort(void);
#ifdef __cplusplus
}
#endif
