/* runtime/platform/platform.c - runtime-side platform bits.
 * (compile-time platform constants like platform.os() are emitted by the
 * compiler itself; this file provides runtime linkable symbols for tests.) */
#include "../runtime.h"

const char *zag_platform_os(void) {
#if defined(__linux__)
    return "linux";
#elif defined(__APPLE__)
    return "macos";
#elif defined(_WIN32)
    return "windows";
#else
    return "unknown";
#endif
}

const char *zag_platform_arch(void) {
#if defined(__x86_64__) || defined(_M_X64)
    return "x86_64";
#elif defined(__aarch64__) || defined(_M_ARM64)
    return "aarch64";
#else
    return "unknown";
#endif
}
