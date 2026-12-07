#include "workshop_manifest.hpp"
#include "workshop_manifest_script.hpp"
#include "diagnostics.hpp"
#include "startup_identity.hpp"

#include <cerrno>
#include <charconv>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <spawn.h>
#include <string>
#include <sys/wait.h>
#include <unistd.h>

namespace fl_server_patch::workshop_manifest {
namespace {
namespace fs = std::filesystem;
fs::path root;
constexpr char journal[] = ".fl-workshop-repair-322330";

bool run(const char* mode)
{
    const char* home = std::getenv("HOME");
    const char* steam = std::getenv("STEAM_COMPAT_CLIENT_INSTALL_PATH");
    const char* args[] = {"python3", "-I", "-c", script, mode, root.c_str(), home ? home : "", steam ? steam : "", nullptr};
    char path[] = "PATH=/usr/bin:/bin";
    char* env[] = {path, nullptr};
    pid_t pid;
    int err = posix_spawn(&pid, "/usr/bin/python3", nullptr, nullptr, const_cast<char**>(args), env);
    if (err) {
        log_install("[fl_server_patch] cannot start Workshop manifest check: %s\n", std::strerror(err));
        return false;
    }
    int status;
    while (waitpid(pid, &status, 0) < 0) if (errno != EINTR) return false;
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}
}

bool prepare(int argc, char** argv, std::vector<std::uint64_t>& repairs)
{
    startup_identity::Arguments identity;
    const char* reason = nullptr;
    if (!startup_identity::read(identity, reason)) return false;
    root = fs::path("../ugc_mods") / identity.cluster.data() / identity.shard.data();
    for (int i = 1; i + 1 < argc; ++i)
        if (std::strcmp(argv[i], "-ugc_directory") == 0) root = argv[++i];
    if (root.empty()) return false;
    std::error_code error;
    root = fs::absolute(root, error);
    if (error) return false;
    log_install("[fl_server_patch] Checking Steam manifests in %s. 手动修改 Mod 前请关闭 workshop_manifest_verify，否则修改会被覆盖。\n", root.c_str());
    if (!run("scan")) return false;
    const auto file = root / journal;
    if (!fs::exists(file, error)) return !error;
    std::ifstream input(file);
    if (!input) return false;
    std::string line;
    while (std::getline(input, line)) {
        std::uint64_t id = 0;
        const char* end = line.data() + line.size();
        const auto parsed = std::from_chars(line.data(), end, id);
        if (!id || parsed.ptr != end || parsed.ec != std::errc{}) return false;
        repairs.push_back(id);
        log_install("[fl_server_patch] Workshop Mod %llu queued for manifest repair\n", static_cast<unsigned long long>(id));
    }
    return input.eof() && !input.bad();
}

bool confirm(const std::vector<std::uint64_t>& repairs)
{
    if (repairs.empty()) return true;
    if (!run("confirm")) return false;
    return unlink((root / journal).c_str()) == 0;
}
}
