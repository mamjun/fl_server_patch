#include "sync_search.hpp"
#include "cache_coordinator.hpp"
#include "shared_cache_storage.hpp"
#include "sleepers.hpp"
#include "patch_locator.hpp"

#include <cstdio>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace fl_server_patch::sync_detail {
namespace {
namespace loc = dst::locator;
constexpr std::int16_t thunk_shape[] = {0xf3,0x0f,0x1e,0xfa,0x48,0x83,0xef,0x20,0xe9,-1,-1,-1,-1};
constexpr char result_file[] = "sync-sleep-roots-v1";
SearchRoots shared_roots{};
bool have_shared_roots = false;
struct Snapshot {
    std::uint64_t device, inode, size;
    std::int64_t seconds, nanoseconds;
    SearchRoots rvas;
};

void search(const dst::Image& image, bool sync, bool awake, bool batch, SearchRoots& roots)
{
    if (awake || batch) roots.sleep_root = loc::unique(image, sleepers::root_shape(false));
    if (batch) roots.sleep_check = loc::unique(image, sleepers::root_shape(true));
    if (!sync) return;
    for (std::size_t i = 0; i < roots.sync.size(); ++i) {
        for (const auto& p : sync_profile::patterns) {
            if (p.symbol != root_symbols[i]) continue;
            roots.sync[i] = loc::unique(image, loc::prepare(p.bytes, p.size));
            break;
        }
    }
    std::array<unsigned, 3> counts{};
    for (auto hit : loc::prepare(thunk_shape).scan(image)) {
        const Address target = hit + 13 + read<std::int32_t>(hit, 9);
        for (std::size_t j = 0; j < counts.size(); ++j) {
            if (target == roots.sync[j+1]) {
                ++counts[j];
                roots.thunks[j] = hit;
            }
        }
    }
    for (std::size_t j = 0; j < counts.size(); ++j)
        if (counts[j] != 1) roots.thunks[j] = 0;
}

template<class Transform> void transform(SearchRoots& roots, Transform convert)
{
    for (auto& address : roots.sync) address = convert(address);
    for (auto& address : roots.thunks) address = convert(address);
    roots.sleep_root = convert(roots.sleep_root);
    roots.sleep_check = convert(roots.sleep_check);
}
} // namespace

bool matches_thunk(const dst::Image& image, Address thunk, Address function)
{
    return thunk && loc::matches(image, thunk, loc::prepare(thunk_shape))
        && thunk + 13 + read<std::int32_t>(thunk, 9) == function;
}

void prescan_sync_roots(const dst::Image& image)
{
    namespace coord = cache_coordinator;
    search(image, true, true, true, shared_roots);
    have_shared_roots = true;
    const int dir = coord::snapshot_directory();
    struct stat st{};
    if (dir < 0 || stat("/proc/self/exe", &st) != 0) {
        coord::skip_stage(coord::Stage::sync_roots, "sync/sleep snapshot unavailable");
        return;
    }
    Snapshot data{};
    data = {st.st_dev, st.st_ino, static_cast<std::uint64_t>(st.st_size), st.st_mtim.tv_sec,
                st.st_mtim.tv_nsec, shared_roots};
    transform(data.rvas, [&](Address a) { return a ? a - image.base : 0; });
    constexpr char pending[] = "sync-sleep-roots-v1.pending";
    const int fd = openat(dir, pending, O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW, 0600);
    bool ok = false;
    if (fd >= 0) {
        const bool written = shared_cache_storage::preallocate(fd, 0, sizeof(data))
            && ::write(fd, &data, sizeof(data)) == sizeof(data);
        ok = close(fd) == 0 && written && renameat(dir, pending, dir, result_file) == 0;
        if (!ok) unlinkat(dir, pending, 0);
    }
    if (ok) coord::complete(coord::Stage::sync_roots);
    else coord::skip_stage(coord::Stage::sync_roots, "cannot publish sync/sleep snapshot");
}

bool load_sync_roots(const dst::Image& image)
{
    namespace coord = cache_coordinator;
    const int dir = coord::snapshot_directory();
    struct stat st{};
    if (dir < 0 || stat("/proc/self/exe", &st) != 0) return false;
    Snapshot data{};
    const int fd = openat(dir, result_file, O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);
    if (fd < 0) return false;
    struct stat file{};
    const bool ok = fstat(fd, &file) == 0 && S_ISREG(file.st_mode) && file.st_size == sizeof(data)
        && file.st_uid == geteuid() && !(file.st_mode & 0077) && ::read(fd, &data, sizeof(data)) == sizeof(data);
    close(fd);
    if (!ok || data.device != st.st_dev || data.inode != st.st_ino || data.size != static_cast<std::uint64_t>(st.st_size)
        || data.seconds != st.st_mtim.tv_sec || data.nanoseconds != st.st_mtim.tv_nsec) return false;
    shared_roots = data.rvas;
    transform(shared_roots, [&](Address rva) { return rva && dst::mapped(image, rva, 1, PF_R|PF_X, PF_W) ? image.base+rva : 0; });
    have_shared_roots = true;
    return true;
}

bool startup_roots(const dst::Image& image, bool sync, bool awake, bool batch, SearchRoots& roots)
{
    if (!sync && !awake && !batch) return true;
    if (!cache_coordinator::enabled()) {
        search(image, sync, awake, batch, roots);
        return true;
    }
    roots = shared_roots;
    return have_shared_roots;
}
} // namespace fl_server_patch::sync_detail
