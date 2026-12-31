// GNU ld wrappers are linked only into the allocation probe, never the timer.
#include <cstddef>

extern size_t allocations, bytes;
extern "C" void *__real_malloc(size_t);
extern "C" void *__real_calloc(size_t, size_t);
extern "C" void *__real_realloc(void *, size_t);
extern "C" void *__wrap_malloc(size_t n) {
    ++allocations;
    bytes += n;
    return __real_malloc(n);
}
extern "C" void *__wrap_calloc(size_t count, size_t size) {
    ++allocations;
    bytes += count * size;
    return __real_calloc(count, size);
}
extern "C" void *__wrap_realloc(void *p, size_t n) {
    ++allocations;
    bytes += n;
    return __real_realloc(p, n);
}
