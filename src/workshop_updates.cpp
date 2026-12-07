#include "diagnostics.hpp"
#include "cache_coordinator.hpp"
#include "workshop_download.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <unistd.h>

namespace {
using Main = int (*)(int, char**, char**);
using Init = void (*)(int, char**, char**);
using Fini = void (*)();
Main game_main = nullptr;
char skip_update[] = "-skip_update_server_mods";

bool has_switch(int argc, char** argv, const char* name)
{
    for (int i = 1; i < argc; ++i)
        if (std::strcmp(argv[i], name) == 0) return true;
    return false;
}

int start_game(int argc, char** argv, char** envp)
{
    namespace cache = fl_server_patch::cache_coordinator;
    const bool only_update = has_switch(argc, argv, "-only_update_server_mods");
    const bool skip_updates = has_switch(argc, argv, skip_update);
    const bool coordinated = fl_server_patch::workshop_download::enabled();
    const bool verify = !skip_updates && fl_server_patch::workshop_download::verifies_manifest();
    const bool writer = coordinated
        && (cache::is_manager() || only_update || verify
            || (!skip_updates && !cache::reader_skip_workshop_updates_enabled()));
    if (writer && !cache::begin_workshop_writer(!only_update)) {
        std::fputs("[fl_server_patch] Workshop: cannot register shared UGC writer\n", stderr);
        _exit(EXIT_FAILURE);
    }
    fl_server_patch::workshop_download::before_main();
    if (coordinated) {
        const bool acquired = writer ? cache::acquire_workshop_writer()
                                     : cache::acquire_workshop_reader();
        if (!acquired) {
            std::fputs("[fl_server_patch] Workshop: shared UGC role acquisition failed; stopping startup\n", stderr);
            _exit(EXIT_FAILURE);
        }
    }
    if (verify) fl_server_patch::workshop_download::check_manifest(argc, argv);
    if (verify || only_update || skip_updates) return game_main(argc, argv, envp);
    if (!cache::skip_reader_workshop_updates())
        return game_main(argc, argv, envp);
    // Keep libc's initial stack and environ intact. Only game main sees the option.
    // Keep argv valid for exit handlers, just like the initial process argv.
    auto** args = static_cast<char**>(std::calloc(static_cast<std::size_t>(argc) + 2, sizeof(char*)));
    if (!args) {
        if (fl_server_patch::workshop_download::enabled()) {
            std::perror("[fl_server_patch] Workshop reader argv");
            _exit(EXIT_FAILURE);
        }
        return game_main(argc, argv, envp);
    }
    std::copy_n(argv, argc, args);
    args[argc] = skip_update;
    fl_server_patch::log_install("[fl_server_patch] Workshop: cache reader using -skip_update_server_mods\n");
    return game_main(argc + 1, args, envp);
}
} // namespace

// The target Linux x86-64 executable enters via glibc after preload constructors.
extern "C" __attribute__((visibility("default"))) int __libc_start_main(
    Main main_fn, int argc, char** argv, Init init, Fini fini, Fini rtld_fini, void* stack_end)
{
    const auto start = reinterpret_cast<decltype(&__libc_start_main)>(dlsym(RTLD_NEXT, "__libc_start_main"));
    if (!start) _exit(127);
    // Decide the role inside the wrapped main, after preload initialization.
    game_main = main_fn;
    return start(start_game, argc, argv, init, fini, rtld_fini, stack_end);
}
