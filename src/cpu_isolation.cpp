#include "cpu_affinity_detail.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <linux/magic.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <time.h>
#include <unistd.h>

namespace fl_server_patch::cpu {
namespace {

constexpr const char* group_path = "/sys/fs/cgroup/fl_server_patch";

struct ManagerLock {
    int fd = -1;
    explicit ManagerLock(int directory)
    {
        fd = openat(directory, "manager.lock", O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (fd < 0) return;
        // Do not stall game startup indefinitely behind a live coordinator.
        for (unsigned int i = 0; i < 100; ++i) {
            if (flock(fd, LOCK_EX | LOCK_NB) == 0) return;
            if (errno != EWOULDBLOCK && errno != EINTR) break;
            const timespec pause{0, 10000000};
            nanosleep(&pause, nullptr);
        }
        close(fd);
        fd = -1;
    }
    ~ManagerLock() { if (fd >= 0) close(fd); }
};

bool read_at(int directory, const char* name, std::string& value)
{
    char path[PATH_MAX];
    std::snprintf(path, sizeof(path), "/proc/self/fd/%d/%s", directory, name);
    return read_text(path, value);
}

bool write_at(int directory, const char* name, const std::string& value)
{
    const int fd = openat(directory, name, O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return false;
    ssize_t size;
    do { size = write(fd, value.data(), value.size()); } while (size < 0 && errno == EINTR);
    const int error = errno;
    const bool result = size >= 0 && static_cast<std::size_t>(size) == value.size();
    close(fd);
    errno = error;
    return result;
}

bool any_lease(int directory)
{
    for (unsigned int i = 0; i < 256; ++i) {
        char name[32];
        std::snprintf(name, sizeof(name), "world-%u.lock", i);
        const int fd = openat(directory, name, O_RDWR | O_CLOEXEC | O_NOFOLLOW);
        if (fd < 0) {
            if (errno != ENOENT) return true;
            continue;
        }
        const bool busy = flock(fd, LOCK_EX | LOCK_NB) != 0;
        close(fd);
        if (busy) return true;
    }
    return false;
}

bool remove_empty_group()
{
    // The kernel checks both live processes and child cgroups during rmdir.
    return rmdir(group_path) == 0 || errno == ENOENT;
}

bool save_plan(int directory, const std::string& source)
{
    const int fd = openat(directory, "plan.tmp", O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return false;
    std::size_t offset = 0;
    while (offset < source.size()) {
        const auto size = write(fd, source.data() + offset, source.size() - offset);
        if (size < 0 && errno == EINTR) continue;
        if (size <= 0) break;
        offset += static_cast<std::size_t>(size);
    }
    const bool complete = offset == source.size();
    const bool closed = close(fd) == 0;
    if (!complete || !closed || renameat(directory, "plan.tmp", directory, "plan.conf") != 0) {
        unlinkat(directory, "plan.tmp", 0);
        return false;
    }
    return true;
}

bool open_namespace(Lease& lease)
{
    char path[128];
    std::snprintf(path, sizeof(path), "/tmp/fl_server_patch-cpu-%lu", static_cast<unsigned long>(geteuid()));
    if (mkdir(path, 0700) != 0 && errno != EEXIST) return false;
    lease.directory = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    struct stat status{};
    if (lease.directory < 0 || fstat(lease.directory, &status) != 0
        || status.st_uid != geteuid() || (status.st_mode & 0777) != 0700) {
        if (lease.directory >= 0) close(lease.directory);
        lease.directory = -1;
        return false;
    }
    return true;
}

bool enter_partition(const Plan& plan, Lease& lease)
{
    if (geteuid() != 0) { log("isolation requires root and writable cgroup v2"); return false; }
    struct statfs fs{};
    if (statfs("/sys/fs/cgroup", &fs) != 0 || fs.f_type != CGROUP2_SUPER_MAGIC) {
        log("isolation requires cgroup v2 at /sys/fs/cgroup");
        return false;
    }
    std::string current;
    if (!read_text("/proc/self/cgroup", current) || current.compare(0, 3, "0::") != 0) return false;
    const auto end = current.find('\n');
    const auto origin_path = std::string("/sys/fs/cgroup") + current.substr(3, end == std::string::npos ? end : end - 3);
    lease.origin = open(origin_path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (lease.origin < 0) return false;
    // Enabling the root controller makes cpuset available to the new partition.
    // Existing controller state is never disabled on shutdown.
    if (!write_text("/sys/fs/cgroup/cgroup.subtree_control", "+cpuset")) return false;
    const bool created = mkdir(group_path, 0755) == 0;
    if (!created && errno != EEXIST) return false;
    lease.group = open(group_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (lease.group < 0) return false;
    if (created) {
        std::string nodes;
        if (!read_text("/sys/fs/cgroup/cpuset.mems.effective", nodes)
            || !write_at(lease.group, "cpuset.mems", nodes)
            || !write_at(lease.group, "cpuset.cpus", plan.game.text())
            || !write_at(lease.group, "cpuset.cpus.partition", "root")) return false;
    }
    if (!isolation_valid(plan, lease)) {
        log("partition configuration/effective CPUs differ; refusing live repartition");
        return false;
    }
    if (!write_at(lease.group, "cgroup.procs", std::to_string(getpid()))) return false;
    lease.isolated = true;
    return true;
}

} // namespace

bool isolation_valid(const Plan& plan, const Lease& lease)
{
    if (lease.group < 0) return !plan.isolation;
    std::string state, text;
    Mask effective;
    const bool valid = read_at(lease.group, "cpuset.cpus.partition", state) && state == "root\n"
        && read_at(lease.group, "cpuset.cpus.effective", text)
        && parse_mask(text.c_str(), effective) && effective == plan.game
        && read_at(lease.group, "cpuset.cpus.exclusive.effective", text)
        && parse_mask(text.c_str(), effective) && effective == plan.game;
    if (!valid || !lease.isolated) return valid;
    return read_text("/proc/self/cgroup", text) && text == "0::/fl_server_patch\n";
}

bool acquire_lease(const Plan& plan, std::size_t selected, Lease& lease)
{
    lease.owner = getpid();
    lease.selected = selected;
    if (!open_namespace(lease)) { log("cannot open private CPU coordinator directory: %s", std::strerror(errno)); return false; }
    bool ok = false;
    {
        ManagerLock lock(lease.directory);
        if (lock.fd < 0) { log("CPU coordinator busy/unavailable"); return false; }
        std::string previous;
        const bool have_plan = read_at(lease.directory, "plan.conf", previous);
        if (!have_plan || previous != plan.source) {
            if (any_lease(lease.directory)) {
                log("different CPU plan is active; stop its worlds before changing the shared plan");
                return false;
            }
            // A root-owned stale partition may outlive a crash. Never alter a
            // populated group, or adopt a pre-existing group with no owner plan.
            if (access(group_path, F_OK) == 0) {
                if (!have_plan || geteuid() != 0 || !remove_empty_group()) {
                    log("existing CPU partition has no matching owner plan or is populated");
                    return false;
                }
            }
            if (!save_plan(lease.directory, plan.source)) return false;
        }
        char name[32];
        std::snprintf(name, sizeof(name), "world-%zu.lock", selected);
        lease.world_lock = openat(lease.directory, name, O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (lease.world_lock < 0 || flock(lease.world_lock, LOCK_EX | LOCK_NB) != 0) {
            // An unsuccessful flock does not own the other process's lease.
            if (lease.world_lock >= 0) close(lease.world_lock);
            lease.world_lock = -1;
            log("world=%s already owns its CPU lease", plan.worlds[selected].id.c_str());
            return false;
        }
        lease.owns_plan = true;
        ok = !plan.isolation || enter_partition(plan, lease);
        if (!ok) log("cannot establish CPU partition: %s", std::strerror(errno));
    }
    return ok;
}

void release_lease(Lease& lease)
{
    if (lease.owner != getpid() || lease.directory < 0) return;
    // Our world lock still pins this plan while we move our own process.
    // Migration does not need the manager lock used for shared cleanup.
    if (lease.isolated && !write_at(lease.origin, "cgroup.procs", std::to_string(lease.owner))) {
        log("pid=%d could not leave %s: %s", lease.owner, group_path, std::strerror(errno));
    }
    {
        ManagerLock lock(lease.directory);
        if (lock.fd >= 0) {
            if (lease.world_lock >= 0) {
                close(lease.world_lock);
                lease.world_lock = -1;
                char report[64];
                std::snprintf(report, sizeof(report), "world-%zu.threads", lease.selected);
                unlinkat(lease.directory, report, 0);
            }
            if (lease.owns_plan && !any_lease(lease.directory)) {
                const bool removed = geteuid() == 0 ? remove_empty_group()
                    : (access(group_path, F_OK) != 0 && errno == ENOENT);
                if (removed) unlinkat(lease.directory, "plan.conf", 0);
                else log("CPU partition cleanup deferred; keeping plan.conf");
            }
        } else log("coordinator busy at release; retaining partition for explicit cleanup");
    }
    if (lease.world_lock >= 0) close(lease.world_lock);
    if (lease.origin >= 0) close(lease.origin);
    if (lease.group >= 0) close(lease.group);
    close(lease.directory);
    lease.directory = lease.world_lock = lease.origin = lease.group = -1;
    lease.isolated = false;
}

} // namespace fl_server_patch::cpu
