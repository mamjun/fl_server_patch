#include "diagnostics.hpp"
#include "cache_coordinator.hpp"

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

int start_reader(int argc, char** argv, char** envp)
{
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "-only_update_server_mods") == 0 ||
            std::strcmp(argv[i], skip_update) == 0)
            return game_main(argc, argv, envp);
    }
    // Keep libc's initial stack and environ intact. Only game main sees the option.
    // Keep argv valid for exit handlers, just like the initial process argv.
    auto** args = static_cast<char**>(std::calloc(static_cast<std::size_t>(argc) + 2, sizeof(char*)));
    if (!args) return game_main(argc, argv, envp);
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
    if (fl_server_patch::cache_coordinator::skip_reader_workshop_updates()) {
        game_main = main_fn;
        main_fn = start_reader;
    }
    return start(main_fn, argc, argv, init, fini, rtld_fini, stack_end);
}
