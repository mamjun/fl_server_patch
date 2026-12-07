#pragma once

#include <cstdio>

// Non-CMake consumers default to production behavior.
#ifndef FL_SERVER_PATCH_DIAGNOSTICS
#define FL_SERVER_PATCH_DIAGNOSTICS 0
#endif

namespace fl_server_patch {
void open_install_log();
void log_install(const char* format, ...) __attribute__((format(printf, 1, 2)));
}

// Intermediate preparation steps are debug-only unless they fail.
#define FL_PATCH_STATUS_LOG(success, ...) do { \
    if (!(success) || FL_SERVER_PATCH_DIAGNOSTICS) std::fprintf(__VA_ARGS__); \
} while (false)

#if FL_SERVER_PATCH_DIAGNOSTICS
#define FL_PATCH_DEBUG_LOG(...) std::fprintf(__VA_ARGS__)
#define FL_PATCH_DEBUG_ONLY(...) do { __VA_ARGS__; } while (false)
#else
// Do not evaluate diagnostic arguments in production builds.
#define FL_PATCH_DEBUG_LOG(...) ((void)0)
#define FL_PATCH_DEBUG_ONLY(...) ((void)0)
#endif
