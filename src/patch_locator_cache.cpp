#include "patch_locator_cache.hpp"
#include "shared_cache_storage.hpp"
#include "diagnostics.hpp"

#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <map>
#include <string>
#include <sys/stat.h>
#include <sys/mman.h>
#include <unistd.h>

namespace dst::locator {
namespace {
constexpr char magic[8] = {'F','L','L','O','C',0,0,1};
constexpr std::size_t max_file_size = 16 * 1024 * 1024;
constexpr std::size_t max_entries = 1024, max_pattern = 65536, max_hits = 16384;
struct Stamp {
    std::uint64_t size;
    std::int64_t seconds, nanoseconds;
};
struct Header {
    char magic[8];
    Stamp executable;
    std::uint32_t path_size, count;
};
struct Record {
    std::uint32_t pattern_size, trailing, hit_count, reserved;
};
using Key = std::pair<std::vector<std::int16_t>, std::size_t>;
using Entries = std::map<Key, std::vector<Address>>;
thread_local DiskCache* active = nullptr;

bool stamp(Stamp& value)
{
    struct stat st{};
    // Follow the running ELF, even if Steam has replaced its pathname.
    if (stat("/proc/self/exe", &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) return false;
    value = {static_cast<std::uint64_t>(st.st_size), st.st_mtim.tv_sec, st.st_mtim.tv_nsec};
    return true;
}
bool same(const Stamp& a, const Stamp& b)
{ return a.size == b.size && a.seconds == b.seconds && a.nanoseconds == b.nanoseconds; }

bool transfer(int fd, unsigned char* data, std::size_t size, bool writing)
{
    while (size) {
        const auto n = writing ? write(fd, data, size) : read(fd, data, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        data += n; size -= static_cast<std::size_t>(n);
    }
    return true;
}
struct Reader {
    const unsigned char* data;
    std::size_t left;
    bool take(void* output, std::size_t size) {
        if (size > left) return false;
        if (size) std::memcpy(output, data, size);
        data += size; left -= size;
        return true;
    }
};
void append(std::vector<unsigned char>& data, const void* input, std::size_t size)
{
    if (!size) return;
    const auto* bytes = static_cast<const unsigned char*>(input);
    data.insert(data.end(), bytes, bytes + size);
}
} // namespace

class DiskCache {
public:
    DiskCache(const Image& input, ScanMode mode) : sealed(mode == ScanMode::reader), image(input), pid(getpid()), mode(mode) {}
    ~DiskCache() { if (file_data != MAP_FAILED) munmap(file_data, executable.size); }
    bool initialize();
    bool load(int fd, Address* slot = nullptr);
    bool flush(int directory = -1, Address slot = 0);
    bool sealed;
    bool ready = false;
    bool accepts(const Image& other) const {
        return pid == getpid() && image.base == other.base && image.headers == other.headers && image.count == other.count;
    }
    bool restore(const PreparedPattern& pattern, const Key& key, std::vector<Address>& hits);
    void collect(const PreparedPattern& pattern, const Key& key, std::vector<Address>& hits);
    void populate(const PreparedPattern& pattern, const Key& key);

private:
    Image image;
    pid_t pid;
    ScanMode mode;
    Stamp executable{};
    std::string executable_path, filename;
    Entries entries;
    void* file_data = MAP_FAILED;
    std::vector<ElfW(Phdr)> file_headers;
    bool dirty = false;
    bool shared_snapshot_loaded = false;
};

bool DiskCache::initialize()
{
    const auto main = main_image();
    if (!image.headers || main.base != image.base || main.headers != image.headers || main.count != image.count
        || !stamp(executable)) return false;
    char path[PATH_MAX];
    const auto length = readlink("/proc/self/exe", path, sizeof(path) - 1);
    if (length <= 0 || length >= static_cast<ssize_t>(sizeof(path) - 1)) return false;
    executable_path.assign(path, static_cast<std::size_t>(length));
    const auto slash = executable_path.rfind('/');
    if (slash == std::string::npos) return false;
    if (mode == ScanMode::reader) return true;
    filename = executable_path.substr(0, slash) + "/fl_server_patch_locator_cache";
    if (mode == ScanMode::manager) {
        load(open(filename.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
        return true;
    }
    const int fd = open("/proc/self/exe", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    file_data = mmap(nullptr, executable.size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (file_data == MAP_FAILED) return false;
    file_headers.assign(image.headers, image.headers + image.count);
    for (auto& segment : file_headers) {
        if (segment.p_type == PT_LOAD && (segment.p_offset > executable.size
            || segment.p_filesz > executable.size - segment.p_offset)) return false;
        // Adapt file offsets to the existing segment scanner. Its returned
        // addresses belong to this read-only file mapping, never to game code.
        segment.p_vaddr = segment.p_offset;
    }
    load(open(filename.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
    FL_PATCH_DEBUG_LOG(stderr, "[fl_server_patch] locator cache: %s (%zu entries)\n", filename.c_str(), entries.size());
    return true;
}

bool DiskCache::load(int fd, Address* slot)
{
    if (fd < 0) return false;
    struct stat st{};
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 0077)
        || st.st_size < static_cast<off_t>(sizeof(Header)) || st.st_size > static_cast<off_t>(max_file_size)) {
        close(fd); return false;
    }
    std::vector<unsigned char> data(static_cast<std::size_t>(st.st_size));
    const bool read_ok = transfer(fd, data.data(), data.size(), false);
    close(fd);
    if (!read_ok) return false;
    Reader reader{data.data(), data.size()};
    Header header{};
    if (!reader.take(&header, sizeof(header)) || std::memcmp(header.magic, magic, sizeof(magic))
        || !same(header.executable, executable) || header.path_size != executable_path.size()
        || header.count > max_entries || header.path_size > reader.left) return false;
    if (std::memcmp(reader.data, executable_path.data(), header.path_size)) return false;
    reader.data += header.path_size; reader.left -= header.path_size;
    Address shared_slot = 0;
    if (slot && !reader.take(&shared_slot, sizeof(shared_slot))) return false;
    Entries loaded;
    for (std::uint32_t i = 0; i < header.count; ++i) {
        Record record{};
        if (!reader.take(&record, sizeof(record)) || record.reserved || !record.pattern_size
            || record.pattern_size > max_pattern || (!record.hit_count && !slot) || record.hit_count > max_hits) return false;
        Key key{std::vector<std::int16_t>(record.pattern_size), record.trailing};
        std::vector<Address> rvas(record.hit_count);
        if (!reader.take(key.first.data(), key.first.size() * sizeof(std::int16_t))
            || !reader.take(rvas.data(), rvas.size() * sizeof(Address))) return false;
        bool fixed = false;
        for (const auto value : key.first) {
            if (value < -1 || value > 255) return false;
            fixed |= value >= 0;
        }
        if (!fixed) return false;
        // Loaded headers are trusted ELF metadata; cached RVAs are not.
        for (std::size_t j = 1; j < rvas.size(); ++j) if (rvas[j] <= rvas[j-1]) return false;
        if (!loaded.emplace(std::move(key), std::move(rvas)).second) return false;
    }
    if (reader.left) return false;
    entries = std::move(loaded);
    if (slot) {
        *slot = shared_slot;
        shared_snapshot_loaded = true;
    }
    return true;
}

bool DiskCache::restore(const PreparedPattern& pattern, const Key& key, std::vector<Address>& hits)
{
    auto entry = entries.find(key);
    if (entry == entries.end() && !sealed && mode == ScanMode::manager) {
        collect(pattern, key, hits);
        return true;
    }
    if (entry == entries.end() && !sealed && ready) {
        populate(pattern, key);
        entry = entries.find(key);
    }
    if (entry == entries.end()) {
        if (shared_snapshot_loaded) {
            std::fprintf(stderr, "[fl_server_patch] native scan catalog mismatch: manager snapshot lacks requested pattern (%zu bytes, %zu trailing); skipping dependent lookup\n",
                         pattern.size(), key.second);
        }
        return sealed || mode == ScanMode::manager;
    }
    for (const auto rva : entry->second) {
        bool inside = false;
        for (ElfW(Half) i = 0; i < image.count; ++i) {
            const auto& segment = image.headers[i];
            if (segment.p_type != PT_LOAD || (segment.p_flags & (PF_R | PF_W | PF_X)) != (PF_R | PF_X)
                || rva < segment.p_vaddr) continue;
            const auto offset = rva - segment.p_vaddr;
            if (offset <= segment.p_filesz && pattern.size() <= segment.p_filesz - offset
                && key.second <= segment.p_filesz - offset - pattern.size()) { inside = true; break; }
        }
        if (!inside || rva > std::numeric_limits<Address>::max() - image.base
            || !pattern.matches(reinterpret_cast<const unsigned char*>(image.base + rva))) {
            if (sealed) continue; // Another local hook may already have changed this candidate.
            hits.clear();
            if (mode == ScanMode::manager) {
                collect(pattern, key, hits);
                return true;
            }
            return false; // Independent installation may already have changed live bytes.
        }
        hits.push_back(image.base + rva);
    }
    return true;
}

// All manager collection precedes the first patch write. Record missing and
// ambiguous keys too so multiple modules can request the same scan only once.
void DiskCache::collect(const PreparedPattern& pattern, const Key& key, std::vector<Address>& hits)
{
    hits = pattern.scan_segments(image, key.second);
    if (hits.size() > max_hits) {
        std::fprintf(stderr, "[fl_server_patch] native scan skipped: %zu candidates exceed the per-pattern limit %zu\n",
                     hits.size(), max_hits);
        hits.clear();
    }
    auto& rvas = entries[key];
    rvas.clear();
    rvas.reserve(hits.size());
    for (const auto hit : hits) rvas.push_back(hit - image.base);
    dirty = true;
}

void DiskCache::populate(const PreparedPattern& pattern, const Key& key)
{
    if (key.first.size() > max_pattern || key.second > UINT32_MAX || entries.size() >= max_entries) return;
    const Image file_image{reinterpret_cast<Address>(file_data), file_headers.data(), image.count};
    // This is a different Image, so cache_detail does not recurse into us.
    const auto hits = pattern.scan(file_image, key.second);
    if (hits.empty() || hits.size() > max_hits) return;
    std::vector<Address> rvas;
    rvas.reserve(hits.size());
    for (const auto hit : hits) {
        const auto offset = hit - file_image.base;
        Address rva = 0;
        bool found = false;
        for (ElfW(Half) i = 0; i < image.count; ++i) {
            const auto& segment = image.headers[i];
            if (segment.p_type != PT_LOAD || (segment.p_flags & (PF_R | PF_W | PF_X)) != (PF_R | PF_X)
                || offset < segment.p_offset || offset - segment.p_offset >= segment.p_filesz) continue;
            rva = segment.p_vaddr + offset - segment.p_offset;
            found = true;
            break;
        }
        if (!found) return;
        if (!rvas.empty() && rva <= rvas.back()) return;
        rvas.push_back(rva);
    }
    // Store all original file candidates, never a post-install subset. No
    // negative cache: absent shapes retain the live scanner's missing result.
    entries.emplace(key, std::move(rvas));
    dirty = true;
}

bool DiskCache::flush(int directory, Address slot)
{
    Stamp current{};
    const bool shared = directory >= 0;
    if (!ready || (!shared && !dirty) || pid != getpid() || !stamp(current) || !same(current, executable)) return false;
    Header header{};
    std::memcpy(header.magic, magic, sizeof(magic));
    header.executable = executable;
    header.path_size = static_cast<std::uint32_t>(executable_path.size());
    for (const auto& entry : entries) if (shared || !entry.second.empty()) ++header.count;
    if (header.count > max_entries) return false;
    std::vector<unsigned char> data;
    append(data, &header, sizeof(header));
    append(data, executable_path.data(), executable_path.size());
    if (shared) append(data, &slot, sizeof(slot));
    for (const auto& entry : entries) {
        if (!shared && entry.second.empty()) continue; // Keep the on-disk v1 format.
        if (entry.first.first.size() > max_pattern || entry.second.size() > max_hits) return false;
        Record record{static_cast<std::uint32_t>(entry.first.first.size()),
                      static_cast<std::uint32_t>(entry.first.second),
                      static_cast<std::uint32_t>(entry.second.size()), 0};
        const auto bytes = sizeof(record) + entry.first.first.size() * sizeof(std::int16_t)
            + entry.second.size() * sizeof(Address);
        if (bytes > max_file_size - data.size()) return false;
        append(data, &record, sizeof(record));
        append(data, entry.first.first.data(), entry.first.first.size() * sizeof(std::int16_t));
        append(data, entry.second.data(), entry.second.size() * sizeof(Address));
    }
    std::string pending = filename + ".tmp-XXXXXX";
    constexpr char temporary[] = "native-scans-v1.pending";
    const int fd = shared ? openat(directory, temporary, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600)
                          : mkostemp(pending.data(), O_CLOEXEC);
    if (fd < 0) return false;
    const bool written = (!shared || fl_server_patch::shared_cache_storage::preallocate(fd, 0, data.size()))
        && transfer(fd, data.data(), data.size(), true);
    const bool closed = close(fd) == 0;
    // The generation file and the reusable disk cache are published atomically.
    if (shared) {
        if (written && closed && renameat(directory, temporary, directory, scan_snapshot_name) == 0) return true;
        unlinkat(directory, temporary, 0);
    } else {
        if (written && closed && rename(pending.c_str(), filename.c_str()) == 0) { dirty = false; return true; }
        unlink(pending.c_str());
    }
    return false;
}

CacheSession::CacheSession(const Image& image, ScanMode mode)
{
    if (active) return;
    auto* candidate = new DiskCache(image, mode);
    candidate->ready = candidate->initialize();
    if (!candidate->ready && mode == ScanMode::independent) { delete candidate; return; }
    cache_ = candidate;
    active = cache_;
}
bool CacheSession::publish(int directory, Address slot)
{
    if (!cache_) return false;
    cache_->sealed = true;
    cache_->flush(); // Complete the persistent cache before releasing other shards.
    return directory >= 0 && cache_->flush(directory, slot);
}

bool CacheSession::consume(int directory, Address& slot)
{
    return cache_ && cache_->ready && directory >= 0 && cache_->load(openat(directory, scan_snapshot_name,
        O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK), &slot);
}

CacheSession::~CacheSession()
{
    if (!cache_) return;
    active = nullptr;
    cache_->flush();
    delete cache_;
}

namespace cache_detail {
bool restore(const Image& image, const PreparedPattern& pattern,
             const std::vector<std::int16_t>& values, std::size_t trailing, std::vector<Address>& hits)
{
    return active && active->accepts(image) && active->restore(pattern, {values, trailing}, hits);
}
} // namespace cache_detail
} // namespace dst::locator
