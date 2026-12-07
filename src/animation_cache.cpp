#include "diagnostics.hpp"
#include "animation_cache_detail.hpp"
#include "animation_snapshot.hpp"
#include "startup_resources.hpp"
#include "animation_cache_sha256.hpp"
#include "resource_buffer.hpp"
#include "cache_coordinator.hpp"
#include "shared_cache_storage.hpp"
#include "file_digest_memo.hpp"

#include <atomic>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <linux/magic.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <unistd.h>

namespace fl_server_patch::animation_cache {
struct StagedMember {
    int directory{};
    unsigned int member{};
    std::size_t bytes{};
    char pending[80]{};
    char final_name[80]{};
    StagedMember* next{};
};

namespace {
Native native{};
int directory = -1;
bool coordinated_storage = false;
int manager_lock = -1;
pid_t manager_pid = 0;
std::atomic<unsigned long long> hits{0}, misses{0}, bypasses{0}, hit_bytes{0};
#if FL_SERVER_PATCH_DIAGNOSTICS
std::atomic<unsigned long long> stores{0}, blob_hits{0}, blob_misses{0};
#endif
std::atomic<bool> reported_error{false};
std::atomic<unsigned long long> pending_serial{0};
std::atomic<unsigned long long> snapshot_staged{0},snapshot_staged_bytes{0},
    snapshot_unpublished{0},snapshot_unpublished_bytes{0};
bool animation_cache_enabled=false;
bool buffer_fill_enabled=false;

struct Archive {
    void* handle;
    int directory;
    const void* raw;
    std::uint32_t raw_size;
    bool source_valid;
    unsigned char source[32];
    Archive* next;
};
thread_local Archive* archives = nullptr;

// Private tmpfs directory, same effective UID and mount => shared cache.
// Reusable entries have no TTL/eviction; all new bytes obey the tmpfs reserve.
constexpr unsigned char magic[8] = {'F','L','A','N','I','M',1,0};
struct Header {
    unsigned char magic[8];
    unsigned char source[32];
    unsigned char payload[32];
    std::uint64_t size;
    std::uint32_t member;
    std::uint32_t reserved;
};
static_assert(sizeof(Header) == 88);

thread_local SnapshotPublication* active_snapshot_publication=nullptr;

void report_error(const char* operation, int error)
{
    if (!reported_error.exchange(true, std::memory_order_relaxed))
        std::fprintf(stderr, "[fl_server_patch] animation-cache-v1 cache unavailable (%s: %s); "
                     "using native decompression; further cache I/O errors suppressed\n", operation, std::strerror(error));
}

bool private_status(const struct stat& st, bool is_directory)
{
    return st.st_uid==geteuid() && (st.st_mode&0077)==0
        && (is_directory ? S_ISDIR(st.st_mode) : (S_ISREG(st.st_mode) && st.st_nlink==1));
}

bool private_file(int fd, bool is_directory)
{
    struct stat st{};
    return fstat(fd,&st)==0 && private_status(st,is_directory);
}

bool is_manager()
{
    if (cache_coordinator::enabled()) return cache_coordinator::is_manager();
    // A fork child must not inherit the parent's write authority. Independently
    // started shards elect once in configure(); readers never promote themselves.
    return manager_lock>=0 && manager_pid==getpid();
}

bool elect_role()
{
    // The election file has no payload. Even candidates open it read-only;
    // Linux tmpfs permits flock(LOCK_EX) on an O_RDONLY descriptor.
    const int fd=openat(directory,".manager.lock",O_RDONLY|O_CREAT|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK,0600);
    if (fd<0) { report_error("open manager lock",errno); return false; }
    if (!private_file(fd,false)) {
        report_error("manager lock ownership/type",EACCES); close(fd); return false;
    }
    int rc;
    do { rc=flock(fd,LOCK_EX|LOCK_NB); } while (rc<0 && errno==EINTR);
    if (rc==0) {
        manager_lock=fd;
        manager_pid=getpid();
        return true; // Keep this description open for the manager's lifetime.
    }
    const int error=errno;
    close(fd);
    if (error==EWOULDBLOCK || error==EAGAIN) return true; // Fixed reader role.
    report_error("elect manager",error);
    return false;
}

bool transfer(int fd, void* data, std::size_t size, off_t offset, bool write)
{
    auto* bytes=static_cast<unsigned char*>(data);
    while (size != 0) {
        // Chunking is an I/O request bound, not a cache capacity limit.
        const auto count = size > 1024*1024 ? 1024*1024 : size;
        const auto n = write ? pwrite(fd,bytes,count,offset) : pread(fd,bytes,count,offset);
        if (n<0 && errno==EINTR) continue;
        if (n<=0) { if (n==0) errno=EIO; return false; }
        bytes+=n; size-=static_cast<std::size_t>(n); offset+=n;
    }
    return true;
}

void entry_name(const unsigned char (&source)[32],unsigned int member,char (&name)[80]) noexcept
{
    constexpr char hex[]="0123456789abcdef";
    for (unsigned int i=0;i<32;++i) {
        name[2*i]=hex[source[i]>>4];
        name[2*i+1]=hex[source[i]&15];
    }
    std::snprintf(name+64,sizeof(name)-64,member>=2 ? ".trusted-v2.%u" : ".%u",member);
}

bool write_pending_entry(int directory,const unsigned char (&source)[32],unsigned int member,
                         const void* input,std::size_t size,char (&pending)[80]) noexcept
{
    if (directory<0 || (size!=0 && input==nullptr)) {
        report_error("stage input",EINVAL);
        return false;
    }
    if (size>static_cast<std::uint64_t>(std::numeric_limits<off_t>::max())-sizeof(Header)) {
        report_error("stage size",EOVERFLOW);
        return false;
    }
    Header header{};
    std::memcpy(header.magic,magic,sizeof(magic));
    std::memcpy(header.source,source,sizeof(header.source));
    // Reserved payload digest remains zero; readers trust published bytes.
    header.size=size; header.member=member;
    int output=-1;
    // O_EXCL prevents reusing a pending file left by an interrupted writer
    // or a recycled PID. The retry bound is not a cache capacity limit.
    for (unsigned int attempt=0; attempt<64; ++attempt) {
        const auto serial=pending_serial.fetch_add(1,std::memory_order_relaxed);
        std::snprintf(pending,sizeof(pending),".pending-%ld-%llu",static_cast<long>(getpid()),serial);
        do {
            output=openat(directory,pending,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW,0600);
        } while (output<0 && errno==EINTR);
        if (output>=0 || errno!=EEXIST) break;
    }
    if (output<0) { report_error("create pending entry",errno); return false; }

    // All writes target this unpublished inode. tmpfs ENOSPC is handled
    // before publication; an existing final entry remains untouched.
    int error=0;
    if (!shared_cache_storage::preallocate(output,0,sizeof(Header)+size)
        || !transfer(output,const_cast<void*>(input),size,sizeof(Header),true)
        || !transfer(output,&header,sizeof(header),0,true)
        || fchmod(output,0400)!=0) error=errno;
    // No writable descriptor survives publication. On Linux do not retry
    // close after EINTR; the descriptor may already have been released.
    if (close(output)!=0 && error==0) error=errno;
    if (error==0) return true;
    (void)unlinkat(directory,pending,0);
    report_error("write pending entry",error);
    return false;
}

class Entry {
    int directory_=-1;
    int fd_=-1;
    bool writable_=false;
    bool readable_=false;
    Header header_{};
    char name_[80]{};

    // The constructor validated the header against the key, member and open inode.
    bool read_payload(void* output, std::size_t size)
    {
        if (transfer(fd_,output,size,sizeof(Header),false)) return true;
        report_error("read entry",errno);
        return false;
    }
public:
    Entry(const unsigned char (&source)[32], unsigned int member, int directory)
    {
        directory_=directory;
        writable_=is_manager();
        entry_name(source,member,name_);
        // Published inodes are read-only even for the manager. Do not expose
        // an empty final-name file while a new entry is being prepared.
        fd_=openat(directory,name_,O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);
        if (fd_<0) {
            // A missing entry is normal for both roles; only the manager may
            // later publish a separately written inode under this name.
            if (errno!=ENOENT) {
                writable_=false;
                report_error("open entry",errno);
            }
            return;
        }
        struct stat st{};
        if (fstat(fd_,&st)!=0 || !private_status(st,false)) {
            writable_=false;
            report_error("entry ownership/type",EACCES); close(fd_); fd_=-1; return;
        }
        // coord-v2 publishes complete read-only inodes by rename. Keep legacy
        // locks outside that namespace and for entries with writable modes.
        if (!coordinated_storage || (st.st_mode&0222)!=0) {
            int rc;
            do { rc=flock(fd_,LOCK_SH|LOCK_NB); } while (rc<0 && errno==EINTR);
            if (rc<0) {
                const int error=errno;
                writable_=false;
                if (error!=EWOULDBLOCK && error!=EAGAIN) report_error("lock entry",error);
                close(fd_); fd_=-1; return;
            }
            // A legacy writer may have finished between open/stat and flock.
            // Refresh once under the lock, then keep it through the payload read.
            if (fstat(fd_,&st)!=0 || !private_status(st,false)) {
                writable_=false;
                report_error("locked entry ownership/type",EACCES);
                close(fd_); fd_=-1; return;
            }
        }
        if (st.st_size==0) return; // legacy interrupted writer
        if (st.st_size<static_cast<off_t>(sizeof(Header))
            || !transfer(fd_,&header_,sizeof(header_),0,false)
            || std::memcmp(header_.magic,magic,sizeof(magic))!=0
            || std::memcmp(header_.source,source,sizeof(header_.source))!=0
            || header_.size>static_cast<std::uint64_t>(PTRDIFF_MAX)
            || header_.size!=static_cast<std::uint64_t>(st.st_size)-sizeof(Header)
            || header_.member!=member || header_.reserved!=0) {
            report_error("incomplete entry",EIO); return;
        }
        // Metadata belongs only to this open inode, never to a future open of
        // the same pathname. Atomic replacement leaves this snapshot readable.
        readable_=true;
    }
    Entry(const Entry&)=delete;
    Entry& operator=(const Entry&)=delete;
    ~Entry() { if (fd_>=0) close(fd_); } // closes this open description and releases flock

    void release_reader()
    {
        // Reader misses decode privately and never write back. Release any
        // compatibility lock on an old v1 entry before native decompression.
        if (!writable_ && fd_>=0) { close(fd_); fd_=-1; }
    }

    void* read_blob(std::size_t& length)
    {
        if (fd_<0 || !readable_) return nullptr;
        const auto size=static_cast<std::size_t>(header_.size);
        void* payload=std::malloc(size ? size : 1);
        if (!payload) return nullptr;
        if (!read_payload(payload,size)) {
            std::free(payload);
            return nullptr;
        }
        length=size;
        return payload;
    }

    LoadResult load(void* output, std::size_t size)
    {
        if (fd_<0 || !readable_) return LoadResult::clean_miss;
        if (header_.size!=size) {
            report_error("incomplete entry",EIO);
            return LoadResult::clean_miss;
        }
        // A failed pread may have modified a prefix of the caller's buffer.
        return read_payload(output,size) ? LoadResult::hit : LoadResult::dirty_miss;
    }

    bool publish(const unsigned char (&source)[32], unsigned int member, const void* input, std::size_t size)
    {
        if (!writable_ || !is_manager() || directory_<0) return false;
        char pending[80]{};
        if (!write_pending_entry(directory_,source,member,input,size,pending)) return false;
        int error=0;
        if (!is_manager()) error=EACCES;
        else if (renameat(directory_,pending,directory_,name_)!=0) error=errno;
        if (error!=0) {
            // Only this attempt's private temporary file is removed. Never
            // truncate/unlink the previous published entry on failure.
            (void)unlinkat(directory_,pending,0);
            report_error("publish immutable entry",error);
            return false;
        }
        // A replacement changes the directory entry, not the old inode: readers
        // that already opened it retain their complete snapshot until close.
        FL_PATCH_DEBUG_ONLY(stores.fetch_add(1,std::memory_order_relaxed));
        return true;
    }
};

Archive* context(void* handle)
{
    for (auto* item=archives;item;item=item->next) if (item->handle==handle) return item;
    return nullptr;
}

void forget(void* handle)
{
    for (auto** link=&archives;*link;link=&(*link)->next) {
        if ((*link)->handle==handle) {
            auto* item=*link; *link=item->next; std::free(item); return;
        }
    }
}

bool stage_snapshot_member(int directory,const unsigned char (&source)[32],unsigned int member,
                           const void* input,std::size_t size) noexcept
{
    auto* publication=active_snapshot_publication;
    if (!publication || !publication->staging || !is_manager()) return false;
    auto* item=static_cast<StagedMember*>(std::malloc(sizeof(StagedMember)));
    if (!item) { report_error("stage context",ENOMEM); return false; }
    item->directory=directory;
    item->member=member;
    item->bytes=size;
    entry_name(source,member,item->final_name);
    if (!write_pending_entry(directory,source,member,input,size,item->pending)) {
        std::free(item);
        return false;
    }
    item->next=static_cast<StagedMember*>(publication->pending);
    publication->pending=item;
    snapshot_staged.fetch_add(1,std::memory_order_relaxed);
    snapshot_staged_bytes.fetch_add(size,std::memory_order_relaxed);
    return true;
}

} // namespace

void begin_snapshot_publication(SnapshotPublication& publication,bool snapshot_candidate) noexcept
{
    publication={nullptr,active_snapshot_publication,false};
    active_snapshot_publication=&publication;
    publication.staging=snapshot_candidate && animation_cache_enabled && directory>=0
        && is_manager();
}

void finish_snapshot_publication(SnapshotPublication& publication,
                                 bool publish_anim,bool publish_build) noexcept
{
    if (active_snapshot_publication==&publication)
        active_snapshot_publication=publication.previous;
    auto* item=static_cast<StagedMember*>(publication.pending);
    while (item) {
        auto* next=item->next;
        const int directory=item->directory;
        const bool publish=item->member==0 ? publish_anim : publish_build;
        if (publish) {
            int error=is_manager() ? 0:EACCES;
            if (!error && renameat(directory,item->pending,directory,item->final_name)!=0)
                error=errno;
            if (!error) FL_PATCH_DEBUG_ONLY(stores.fetch_add(1,std::memory_order_relaxed));
            else {
                (void)unlinkat(directory,item->pending,0);
                report_error("publish staged entry",error);
            }
        } else {
            if (unlinkat(directory,item->pending,0)!=0)
                report_error("discard staged entry",errno);
            else {
                snapshot_unpublished.fetch_add(1,std::memory_order_relaxed);
                snapshot_unpublished_bytes.fetch_add(item->bytes,std::memory_order_relaxed);
            }
        }
        std::free(item);
        item=next;
    }
    publication.pending=nullptr;
}

bool configure(const Native& functions,bool cache_enabled,bool fill_enabled)
{
    if (!cache_enabled && !fill_enabled && !startup_resources::fast_enabled()) return false;
    native=functions;
    animation_cache_enabled=cache_enabled;
    buffer_fill_enabled=fill_enabled;
    if (animation_cache_enabled && !initialize_storage())
        std::fprintf(stderr,"[fl_server_patch] animation-cache-v1 storage unavailable; "
                     "continuing with resource-buffer fallback\n");
    return true;
}

void close_storage()
{
    // Close, never LOCK_UN: inherited descriptors refer to the same flock.
    if (manager_lock>=0) close(manager_lock);
    manager_lock=-1;
    manager_pid=0;
    if (directory>=0) close(directory);
    directory=-1;
    coordinated_storage=false;
}

bool initialize_storage()
{
    if (directory>=0) return true;
    if (cache_coordinator::enabled()) {
        const int shared=cache_coordinator::entries_directory();
        if (shared<0) { report_error("coordinated storage unavailable",ENOENT); return false; }
        directory=fcntl(shared,F_DUPFD_CLOEXEC,0);
        if (directory<0) { report_error("duplicate coordinated storage",errno); return false; }
        coordinated_storage=true;
        FL_PATCH_DEBUG_LOG(stderr,"[fl_server_patch] animation-cache-v1 coordinated tmpfs; role=%s pid=%ld; "
                     "publication=immutable-rename; tmpfs reserve enforced; no expiry/eviction\n",
                     is_manager() ? "manager":"reader",static_cast<long>(getpid()));
        return true;
    }
    char path[128];
    std::snprintf(path,sizeof(path),"/dev/shm/fl_server_patch-%lu-anim-v1",static_cast<unsigned long>(geteuid()));
    if (mkdir(path,0700)!=0 && errno!=EEXIST) { report_error("create directory",errno); return false; }
    directory=open(path,O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
    if (directory<0) { report_error("open directory",errno); return false; }
    struct statfs fs{};
    if (!private_file(directory,true) || fstatfs(directory,&fs)!=0 || fs.f_type!=TMPFS_MAGIC) {
        report_error("private tmpfs directory required",EACCES);
        close_storage(); return false;
    }
    if (!elect_role()) { close_storage(); return false; }
    FL_PATCH_DEBUG_LOG(stderr,"[fl_server_patch] animation-cache-v1 shared tmpfs: %s; role=%s pid=%ld; "
                 "publication=immutable-rename; tmpfs reserve enforced; no expiry/eviction\n",
                 path,is_manager() ? "manager" : "reader",static_cast<long>(getpid()));
    return true;
}

bool manager_role() { return is_manager(); }

bool read_blob(const void* source, std::size_t size, std::uint32_t kind,
               void*& payload, std::size_t& length)
{
    payload=nullptr; length=0;
    if (directory<0 || kind<3 || size!=32 || !source) return false;
    unsigned char key[32]; std::memcpy(key,source,sizeof(key));
    Entry entry(key,kind,directory);
    payload=entry.read_blob(length);
    FL_PATCH_DEBUG_ONLY((payload ? blob_hits : blob_misses).fetch_add(1,std::memory_order_relaxed));
    return payload!=nullptr;
}

bool write_blob(const void* source, std::size_t size, std::uint32_t kind,
                const void* payload, std::size_t length)
{
    if (directory<0 || !is_manager() || kind<3 || (size!=0 && !source)
        || (length!=0 && !payload)) return false;
    if (size!=32 || !source) return false;
    unsigned char key[32]; std::memcpy(key,source,sizeof(key));
    Entry entry(key,kind,directory);
    return entry.publish(key,kind,payload,length);
}

void cancel_configuration()
{
    close_storage();
    animation_cache_enabled=false;
    buffer_fill_enabled=false;
}

void* open_archive(const void* data, std::uint32_t size, const char* path)
{
    void* handle=native.open_archive(data,size);
    if (!handle) return handle;
    forget(handle);
    if ((!animation_cache_enabled && !startup_resources::fast_enabled()) || (!data && size!=0)) return handle;
    auto* item=static_cast<Archive*>(std::malloc(sizeof(Archive)));
    if (!item) { report_error("archive context",ENOMEM); return handle; }
    item->handle=handle;
    item->directory=directory;
    item->raw=data;
    item->raw_size=size;
    item->source_valid=false;
    if (animation_cache_enabled) {
        if (animation_snapshot::active_load()) {
            // Preserve direct snapshot's no-content-digest policy while keeping
            // build and anim-miss decompression caching available.
            // This key includes the startup generation. Reclaim its fallback
            // bytes and interrupted staging files with that generation too.
            item->directory=cache_coordinator::snapshot_directory();
            item->source_valid=item->directory>=0 && animation_snapshot::decompression_key(item->source);
        } else {
            constexpr unsigned char context[32]{};
            file_digest_memo::source_key(path,data,size,0x10000,context,item->source,
                [&](unsigned char* out) { unsigned char value[32]; digest(data,size,value); std::memcpy(out,value,32); });
            item->source_valid=true;
        }
    }
    item->next=archives; archives=item;
    return handle;
}

int close_archive(void* archive)
{
    forget(archive);
    return native.close_archive(archive);
}

std::uint32_t extract(void* archive, const char* member, Buffer* output)
{
    auto* item=context(archive);
    const unsigned int kind = member && std::strcmp(member,"anim.bin")==0 ? 0
        : member && std::strcmp(member,"build.bin")==0 ? 1 : 2;
    const bool cache=animation_cache_enabled && item && item->directory>=0 && item->source_valid && kind!=2;
    const bool fast=item && startup_resources::fast_enabled();
    if (kind==2 || (!cache && !buffer_fill_enabled && !fast)) {
        bypasses.fetch_add(1,std::memory_order_relaxed);
        return native.extract(archive,member,output);
    }

    // Mirror the matched 0x348890 helper. Keep archive selection/open/close,
    // native vector allocation, zero fill, return values and later parser checks.
    output->end=output->begin;
    if (native.locate(archive,member,1)!=0) return 0;
    alignas(8) unsigned char info[136]{};
    if (native.info(archive,info,nullptr,0,nullptr,0,nullptr,0)!=0) return 0;
    std::uint64_t size;
    std::memcpy(&size,info+56,sizeof(size));
    // The original read API has unsigned-int input and signed-int output.
    // Leave unrepresentable cases to the untouched original helper, rather
    // than narrowing or imposing a cache quota on otherwise supported assets.
    if (size>INT_MAX) {
        bypasses.fetch_add(1,std::memory_order_relaxed);
        return native.extract(archive,member,output);
    }
    if (native.open_member(archive)!=0) return 0;
    const bool reused=size!=0 && buffer_fill_enabled
        && resource_buffer::reuse_capacity(output,static_cast<std::size_t>(size));
    if (size!=0 && !reused) native.grow(output,static_cast<std::size_t>(size));

    LoadResult cached=LoadResult::clean_miss;
    if (cache) {
        Entry entry(item->source,kind,item->directory); // no native allocation/throw while holding flock
        cached=entry.load(output->begin,static_cast<std::size_t>(size));
        if (cached==LoadResult::hit) {
            native.close_member(archive);
            hits.fetch_add(1,std::memory_order_relaxed);
            hit_bytes.fetch_add(size,std::memory_order_relaxed);
            return 1;
        }
        misses.fetch_add(1,std::memory_order_relaxed);
        entry.release_reader();
    }
    int read=0;
    const auto decoded=fast ? startup_resources::decode(item->raw,item->raw_size,archive,info,
                                                       output->begin,static_cast<std::size_t>(size))
                            : startup_resources::Decode::unavailable;
    if (decoded==startup_resources::Decode::complete) read=static_cast<int>(size);
    else {
        // A short read leaves its tail untouched. Native grow already zeroed fresh output.
        if (size!=0 && (reused || cached==LoadResult::dirty_miss || decoded==startup_resources::Decode::failed))
            std::memset(output->begin,0,static_cast<std::size_t>(size));
        if (!buffer_fill_enabled
            || !resource_buffer::read_stored_member(archive,output->begin,
                                                    static_cast<unsigned int>(size),read))
            read=native.read_member(archive,output->begin,static_cast<unsigned int>(size));
    }
    const int closed=native.close_member(archive);
    if (cache && read>=0 && static_cast<std::uint64_t>(read)==size && closed==0) {
        const bool stage=animation_snapshot::active_load() && active_snapshot_publication
            && active_snapshot_publication->staging;
        if (!stage || !stage_snapshot_member(item->directory,item->source,kind,output->begin,
                                             static_cast<std::size_t>(size))) {
            // If transaction bookkeeping cannot be allocated, preserve the
            // ordinary cache publication path instead of losing fallback data.
            Entry entry(item->source,kind,item->directory);
            entry.publish(item->source,kind,output->begin,static_cast<std::size_t>(size));
        }
    }
    // Original helper returns success after open even on short read; preserve
    // that behavior and let AnimationFile's existing parser reject bad input.
    return 1;
}

__attribute__((destructor)) static void report_totals()
{
    if (directory<0) return;
    FL_PATCH_DEBUG_LOG(stderr,"[fl_server_patch] animation-cache-v1 totals: role=%s hits=%llu misses=%llu stores=%llu "
                 "bypasses=%llu copied_bytes=%llu snapshot_staged=%llu staged_bytes=%llu "
                 "snapshot_unpublished=%llu unpublished_bytes=%llu\n",
                 is_manager() ? "manager" : "reader",hits.load(),misses.load(),stores.load(),
                 bypasses.load(),hit_bytes.load(),snapshot_staged.load(),snapshot_staged_bytes.load(),
                 snapshot_unpublished.load(),snapshot_unpublished_bytes.load());
    FL_PATCH_DEBUG_LOG(stderr,"[fl_server_patch] blob-cache-v1 totals: hits=%llu misses=%llu\n",
                 blob_hits.load(),blob_misses.load());
    // Reusable entries survive exit. Generation entries are collected by a
    // later startup after all users exit; reporting must not release their pins.
    // Keep the election lock until OS exit, including any later destructors.
}

} // namespace fl_server_patch::animation_cache
