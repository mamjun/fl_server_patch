#include "diagnostics.hpp"
#include "startup_identity.hpp"

#include <cerrno>
#include <cstdarg>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

namespace fl_server_patch {
namespace {
int install_fd = -1;
}

void open_install_log()
{
    startup_identity::Arguments args{};
    const char* error = nullptr;
    if (!startup_identity::read(args, error)) return;

    char path[PATH_MAX];
    const int size = std::snprintf(path, sizeof(path), "%s/%s/%s/%s/fl_server_patch_startup.log",
        args.root.data(), args.conf.data(), args.cluster.data(), args.shard.data());
    if (size < 0 || static_cast<std::size_t>(size) >= sizeof(path)) return;

    install_fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0640);
    if (install_fd < 0) {
        std::fprintf(stderr, "[fl_server_patch] cannot open startup log %s: %s\n", path, std::strerror(errno));
        return;
    }
    dprintf(install_fd, "[fl_server_patch] shard=%s pid=%ld\n", args.shard.data(), static_cast<long>(getpid()));
}

void log_install(const char* format, ...)
{
    va_list args;
    va_start(args, format);
    std::vfprintf(stderr, format, args);
    va_end(args);
    if (install_fd >= 0) {
        va_start(args, format);
        vdprintf(install_fd, format, args);
        va_end(args);
    }
}
}
