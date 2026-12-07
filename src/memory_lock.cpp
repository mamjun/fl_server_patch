#include "diagnostics.hpp"
#include "memory_lock.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <sys/mman.h>
#include <sys/resource.h>

namespace fl_server_patch {
void initialize_memory_lock(bool enabled)
{
    if (!enabled) {
        FL_PATCH_DEBUG_LOG(stderr,"[fl_server_patch] memory-lock-v1 disabled\n");
        return;
    }
    struct rlimit previous{};
    if (getrlimit(RLIMIT_MEMLOCK,&previous)!=0) {
        const int error=errno;
        std::fprintf(stderr,"[fl_server_patch] memory-lock-v1 skipped: getrlimit: %s\n",
                     std::strerror(error));
        return;
    }
    bool changed=false;
    if (previous.rlim_cur!=RLIM_INFINITY || previous.rlim_max!=RLIM_INFINITY) {
        // Remove the per-process memlock quota before enabling future locks.
        const struct rlimit requested{RLIM_INFINITY,RLIM_INFINITY};
        if (setrlimit(RLIMIT_MEMLOCK,&requested)!=0) {
            const int error=errno;
            std::fprintf(stderr,"[fl_server_patch] memory-lock-v1 skipped: cannot set unlimited "
                         "RLIMIT_MEMLOCK (soft=%llu hard=%llu bytes): %s; "
                         "configure the launcher's memlock limit or disable memory_lock\n",
                         static_cast<unsigned long long>(previous.rlim_cur),
                         static_cast<unsigned long long>(previous.rlim_max),std::strerror(error));
            return;
        }
        changed=true;
    }
    // Eagerly fault/lock current mappings, and lock subsequent mappings too.
    // Do not use MCL_ONFAULT: the requested policy is physical residency.
    if (mlockall(MCL_CURRENT|MCL_FUTURE)!=0) {
        const int error=errno;
        std::fprintf(stderr,"[fl_server_patch] memory-lock-v1 skipped: mlockall: %s\n",
                     std::strerror(error));
        if (changed && setrlimit(RLIMIT_MEMLOCK,&previous)!=0) {
            const int restore_error=errno;
            std::fprintf(stderr,"[fl_server_patch] memory-lock-v1 cannot restore previous "
                         "memlock limit: %s\n",std::strerror(restore_error));
        }
        return;
    }
    // No munlockall at library destruction: other preload modules may still
    // run. The kernel releases these locks when the process exits.
    fl_server_patch::log_install("[fl_server_patch] memory-lock-v1 active: "
                 "MCL_CURRENT|MCL_FUTURE; RLIMIT_MEMLOCK soft/hard=unlimited\n");
}
}
