// Blood 0.0.28 supports Windows cdylib, but not staticlib. Resolve transport
// callbacks from the executable itself, never from a DLL on the search path.
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <windows.h>
typedef uint64_t U;
#define SLICE(n) const char *n, size_t n##Len
#define PAIR(n) n, n##Len
#define BRIDGE(result, name, params, args)                                                              \
    result name params {                                                                                \
        typedef result(*Host) params;                                                                   \
        Host fn = (Host)GetProcAddress(GetModuleHandleW(NULL), #name);                                  \
        if (!fn)                                                                                        \
            abort();                                                                                    \
        return fn args;                                                                                 \
    }

BRIDGE(U, pg_read, (U n, SLICE(k), char *dst, size_t cap), (n, PAIR(k), dst, cap))
BRIDGE(void, pg_set, (U n, SLICE(k), SLICE(v)), (n, PAIR(k), PAIR(v)))
BRIDGE(void, pg_reply, (U n, SLICE(k), SLICE(v)), (n, PAIR(k), PAIR(v)))
BRIDGE(bool, pg_check, (U n, SLICE(k), SLICE(v)), (n, PAIR(k), PAIR(v)))
BRIDGE(bool, pg_publish, (SLICE(a), SLICE(b), SLICE(c), U n, bool save),
       (PAIR(a), PAIR(b), PAIR(c), n, save))
BRIDGE(U, pg_now, (void), ())
BRIDGE(U, pg_http, (U n, SLICE(k), SLICE(v)), (n, PAIR(k), PAIR(v)))
BRIDGE(void, pg_count, (U a, U b, U c, U d, SLICE(v)), (a, b, c, d, PAIR(v)))
BRIDGE(bool, pg_socket, (U n, SLICE(k), SLICE(v)), (n, PAIR(k), PAIR(v)))
#endif
