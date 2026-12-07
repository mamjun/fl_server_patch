#include "cpu_affinity.hpp"
#include "cpu_affinity_detail.hpp"
#include "patch_config.hpp"
#include "diagnostics.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <linux/mempolicy.h>
#include <new>
#include <pthread.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace fl_server_patch::cpu {
namespace {

using Create = int (*)(pthread_t*, const pthread_attr_t*, void* (*)(void*), void*);
std::atomic<Create> next_create{nullptr};
thread_local bool resolving_create = false;

Create resolve_create()
{
    auto result = next_create.load(std::memory_order_acquire);
    if (result) return result;
    if (resolving_create) return nullptr;
    resolving_create = true;
    // RTLD_NEXT preserves other preload libraries in the interposition chain.
    result = reinterpret_cast<Create>(dlsym(RTLD_NEXT, "pthread_create"));
    resolving_create = false;
    if (result) next_create.store(result, std::memory_order_release);
    return result;
}

struct Entry {
    pid_t tid = 0;
    unsigned long long birth = 0;
    std::string name;
    Mask original;
    bool original_known = false;
};

struct Runtime;
struct Start {
    Runtime* runtime;
    void* (*function)(void*);
    void* argument;
};

struct Runtime {
    Plan plan;
    Identity identity;
    std::size_t selected = 0;
    Lease lease;
    pid_t owner = 0;
    Mask initial;
    std::vector<Entry> entries; // Startup snapshot for reporting and restoration.
    bool memory_changed = false;
    int old_memory_mode = MPOL_DEFAULT;
    unsigned long old_memory_mask[CPU_SETSIZE / (8 * sizeof(unsigned long))]{};
};

// Runtime stays allocated through process teardown. A concurrent pthread_create
// may have observed it just before shutdown clears this pointer (NODELETE DSO).
std::atomic<Runtime*> active{nullptr};

bool inspect(pid_t tid, Entry& entry)
{
    char path[96];
    std::snprintf(path, sizeof(path), "/proc/self/task/%d/stat", tid);
    std::string text;
    if (!read_text(path, text, 16384)) return false;
    const auto first = text.find('('), last = text.rfind(')');
    if (first == std::string::npos || last == std::string::npos || last <= first) return false;
    const char* token = text.c_str() + last + 1;
    // First token after comm is field 3 (state); starttime is field 22.
    for (unsigned int i = 0; i <= 19; ++i) {
        while (*token == ' ') ++token;
        if (!*token) return false;
        if (i == 19) {
            char* end = nullptr;
            errno = 0;
            entry.birth = std::strtoull(token, &end, 10);
            if (errno || end == token) return false;
            break;
        }
        while (*token && *token != ' ') ++token;
    }
    entry.tid = tid;
    entry.name = text.substr(first + 1, last - first - 1);
    return true;
}

bool apply(const Runtime& runtime, pid_t tid, const Mask& wanted)
{
    Mask current;
    if (sched_getaffinity(tid, sizeof(current.bits), &current.bits) != 0) return errno == ESRCH;
    if (current == wanted) return true;
    errno = 0;
    if (sched_setaffinity(tid, sizeof(wanted.bits), &wanted.bits) != 0
        || sched_getaffinity(tid, sizeof(current.bits), &current.bits) != 0
        || !(current == wanted)) {
        if (errno == ESRCH) return true;
        log("world=%s tid=%d cannot enforce CPUs=%s (offline/cgroup/permission restriction)",
            runtime.identity.world_id.c_str(), tid, wanted.text().c_str());
        return false;
    }
    FL_PATCH_DEBUG_ONLY(log("world=%s tid=%d cpus=%s", runtime.identity.world_id.c_str(), tid, wanted.text().c_str()));
    return true;
}

void report_threads(Runtime& runtime)
{
    if (runtime.lease.directory < 0) return;
    std::string report = "world=" + runtime.identity.world_id + " shard=" + runtime.identity.shard
        + " pid=" + std::to_string(runtime.owner) + "\nTID\tROLE\tCPUS\tNAME\n";
    for (const auto& entry : runtime.entries) {
        Mask actual;
        if (sched_getaffinity(entry.tid, sizeof(actual.bits), &actual.bits) != 0) continue;
        auto name = entry.name;
        for (auto& c : name) if (c == '\n' || c == '\r' || c == '\t') c = ' ';
        report += std::to_string(entry.tid) + '\t'
            + (entry.tid == runtime.owner ? "main" : "worker")
            + '\t' + actual.text() + '\t' + name + '\n';
    }
    char name[64], temporary[64];
    std::snprintf(name, sizeof(name), "world-%zu.threads", runtime.selected);
    std::snprintf(temporary, sizeof(temporary), "threads-%d.tmp", runtime.owner);
    const int fd = openat(runtime.lease.directory, temporary, O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return;
    std::size_t offset = 0;
    while (offset < report.size()) {
        const auto size = write(fd, report.data() + offset, report.size() - offset);
        if (size < 0 && errno == EINTR) continue;
        if (size <= 0) break;
        offset += static_cast<std::size_t>(size);
    }
    const bool closed = close(fd) == 0;
    if (offset != report.size() || !closed
        || renameat(runtime.lease.directory, temporary, runtime.lease.directory, name) != 0)
        unlinkat(runtime.lease.directory, temporary, 0);
}

bool enumerate(Runtime& runtime)
{
    DIR* directory = opendir("/proc/self/task");
    if (!directory) return false;
    while (const auto* task = readdir(directory)) {
        char* end = nullptr;
        const long tid = std::strtol(task->d_name, &end, 10);
        if (!end || *end || tid <= 0) continue;
        Entry entry;
        if (!inspect(static_cast<pid_t>(tid), entry)) continue;
        entry.original_known = sched_getaffinity(entry.tid, sizeof(entry.original.bits), &entry.original.bits) == 0;
        runtime.entries.push_back(entry);
        if (runtime.entries.size() >= 16384) break;
    }
    closedir(directory);
    std::sort(runtime.entries.begin(), runtime.entries.end(),
        [](const Entry& a, const Entry& b) { return a.tid < b.tid; });
    return std::any_of(runtime.entries.begin(), runtime.entries.end(),
        [&runtime](const Entry& entry) { return entry.tid == runtime.owner; });
}

void prefer_memory(Runtime& runtime, bool save)
{
    const int node = runtime.plan.worlds[runtime.selected].numa_node;
    if (node < 0) return;
    if (!save && !runtime.memory_changed) return;
    if (save && syscall(SYS_get_mempolicy, &runtime.old_memory_mode, runtime.old_memory_mask,
                        CPU_SETSIZE, nullptr, 0) != 0) {
        log("NUMA policy unavailable: %s; CPU placement remains enabled", std::strerror(errno));
        return;
    }
    unsigned long mask[CPU_SETSIZE / (8 * sizeof(unsigned long))]{};
    constexpr auto word_bits = 8 * sizeof(unsigned long);
    mask[node / word_bits] |= 1UL << (node % word_bits);
    if (syscall(SYS_set_mempolicy, MPOL_PREFERRED, mask, CPU_SETSIZE) == 0) {
        if (save) runtime.memory_changed = true;
    } else if (save) log("cannot prefer NUMA node %d: %s; CPU placement remains enabled", node, std::strerror(errno));
}

void undo(Runtime& runtime)
{
    // Return to the original cgroup before restoring masks outside game_cpus.
    release_lease(runtime.lease);
    for (const auto& entry : runtime.entries) {
        Entry now;
        if (entry.original_known && inspect(entry.tid, now) && now.birth == entry.birth
            && sched_setaffinity(entry.tid, sizeof(entry.original.bits), &entry.original.bits) != 0
            && errno != ESRCH)
            log("cannot restore original CPUs for tid=%d: %s", entry.tid, std::strerror(errno));
    }
    if (runtime.memory_changed) {
        const bool defaults = runtime.old_memory_mode == MPOL_DEFAULT;
        if (syscall(SYS_set_mempolicy, runtime.old_memory_mode,
                    defaults ? nullptr : runtime.old_memory_mask, defaults ? 0 : CPU_SETSIZE) != 0)
            log("cannot restore original main-thread NUMA policy: %s", std::strerror(errno));
    }
}

void shutdown()
{
    auto* runtime = active.load(std::memory_order_acquire);
    if (!runtime || runtime->owner != getpid()) return; // fork children never release parent leases.
    active.store(nullptr, std::memory_order_release);
    undo(*runtime);
}

void* begin_start(void* argument)
{
    const Start start = *static_cast<Start*>(argument);
    std::free(argument);
    auto& runtime = *start.runtime;
    if (active.load(std::memory_order_acquire) == &runtime) {
        const auto tid = static_cast<pid_t>(syscall(SYS_gettid));
        (void)apply(runtime, tid, runtime.plan.worlds[runtime.selected].workers);
        prefer_memory(runtime, false);
    }
    return start.function(start.argument);
}

} // namespace

int create_thread(pthread_t* thread, const pthread_attr_t* attributes,
                  void* (*function)(void*), void* argument) noexcept
{
    const auto create = resolve_create();
    if (!create) return EAGAIN;
    auto* runtime = active.load(std::memory_order_acquire);
    if (!runtime || runtime->owner != getpid()) return create(thread, attributes, function, argument);
    auto* start = static_cast<Start*>(std::malloc(sizeof(Start)));
    if (!start) {
        log("thread metadata allocation failed; starting with native affinity");
        return create(thread, attributes, function, argument);
    }
    start->runtime = runtime;
    start->function = function;
    start->argument = argument;
    const int result = create(thread, attributes, begin_start, start);
    if (result) std::free(start);
    return result;
}

} // namespace fl_server_patch::cpu

// Explicitly exported despite hidden visibility on the other patch internals.
extern "C" __attribute__((visibility("default")))
int pthread_create(pthread_t* thread, const pthread_attr_t* attributes,
                   void* (*function)(void*), void* argument) noexcept
{
    return fl_server_patch::cpu::create_thread(thread, attributes, function, argument);
}

namespace fl_server_patch {

void initialize_cpu_affinity(const Config& config)
{
    using namespace cpu;
    if (!config.cpu_affinity) return;
    if (syscall(SYS_gettid) != getpid()) {
        log("skipped: CPU policy must be initialized on the startup main thread");
        return;
    }
    auto* runtime = new (std::nothrow) Runtime;
    if (!runtime) { log("skipped: cannot allocate CPU policy"); return; }
    runtime->owner = getpid();
    if (!load_plan(config.cpu_affinity_config, runtime->plan, runtime->identity, runtime->selected)) {
        delete runtime;
        return;
    }
    if (!resolve_create()
        || sched_getaffinity(0, sizeof(runtime->initial.bits), &runtime->initial.bits) != 0
        || !enumerate(*runtime)) {
        log("skipped: cannot resolve pthread_create or read initial thread placement");
        delete runtime;
        return;
    }
    // In affinity-only mode honor the launcher's CPU budget. Isolation mode
    // explicitly moves to a new top-level cgroup and validates the granted pool.
    Mask required = runtime->plan.worlds[runtime->selected].workers;
    required.add(runtime->plan.worlds[runtime->selected].main_cpu);
    if (!runtime->plan.isolation && !runtime->initial.contains(required)) {
        log("skipped: this world's required CPUs=%s exceed launcher's allowed mask=%s",
            required.text().c_str(), runtime->initial.text().c_str());
        delete runtime;
        return;
    }
    if (!acquire_lease(runtime->plan, runtime->selected, runtime->lease)) {
        release_lease(runtime->lease);
        delete runtime;
        return;
    }
    const auto& world = runtime->plan.worlds[runtime->selected];
    Mask main;
    main.add(world.main_cpu);
    for (const auto& entry : runtime->entries) {
        const bool is_main = entry.tid == runtime->owner;
        if (!apply(*runtime, entry.tid, is_main ? main : world.workers) && is_main) {
            undo(*runtime);
            delete runtime;
            return;
        }
    }
    // atexit is installed before publishing policy so late creators always see
    // storage that remains valid. No runtime object is freed after publication.
    if (std::atexit(shutdown) != 0) {
        undo(*runtime); delete runtime; return;
    }
    prefer_memory(*runtime, true);
    active.store(runtime, std::memory_order_release);
    report_threads(*runtime);
    fl_server_patch::log_install("[fl_server_patch] cpu: enabled world=%s shard=%s main_cpu=%d workers=%s NUMA_preferred=%d isolation=%s\n",
        runtime->identity.world_id.c_str(), runtime->identity.shard.c_str(), world.main_cpu,
        world.workers.text().c_str(), world.numa_node, runtime->plan.isolation ? "cpuset-root" : "off");
}

} // namespace fl_server_patch
