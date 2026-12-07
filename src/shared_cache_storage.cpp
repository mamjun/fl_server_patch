#include "shared_cache_storage.hpp"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <limits>
#include <linux/magic.h>
#include <new>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <time.h>
#include <unistd.h>

namespace fl_server_patch::shared_cache_storage {
namespace {
constexpr char generation_prefix[]="session-v1-";
std::atomic<bool> warned{false};
struct Descriptor {
    int fd;
    ~Descriptor() { if (fd>=0) close(fd); }
};
bool owned(const struct stat& st, bool directory) noexcept {
    return st.st_uid==geteuid() && (st.st_mode&0077)==0
        && (directory ? S_ISDIR(st.st_mode) : S_ISREG(st.st_mode) && st.st_nlink==1);
}
bool owned(int fd, bool directory) noexcept {
    struct stat st{};
    return fstat(fd,&st)==0 && owned(st,directory);
}
bool on_device(int fd, dev_t device) noexcept {
    struct stat st{};
    return fstat(fd,&st)==0 && st.st_dev==device;
}
int open_directory(int parent, const char* name, ino_t* inode=nullptr) noexcept {
    const int fd=openat(parent,name,O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
    struct stat st{};
    if (fd>=0 && (fstat(fd,&st)!=0 || !owned(st,true) || !on_device(parent,st.st_dev))) {
        close(fd); return -1;
    }
    if (fd>=0 && inode) *inode=st.st_ino;
    return fd;
}
bool lock_storage(int fd) noexcept {
    if (flock(fd,LOCK_EX|LOCK_NB)==0) return true;
    timespec start{},now{};
    if (errno!=EAGAIN && errno!=EWOULDBLOCK && errno!=EINTR) return false;
    if (clock_gettime(CLOCK_MONOTONIC,&start)!=0) return false;
    for (;;) {
        timespec delay{0,1000000}; nanosleep(&delay,nullptr);
        if (clock_gettime(CLOCK_MONOTONIC,&now)!=0
            || (now.tv_sec-start.tv_sec)*1000000000LL+now.tv_nsec-start.tv_nsec>=2000000000LL) return false;
        if (flock(fd,LOCK_EX|LOCK_NB)==0) return true;
        if (errno!=EAGAIN && errno!=EWOULDBLOCK && errno!=EINTR) return false;
    }
}
// Each transaction has its own flock description. Read the target's tmpfs
// metadata while holding the lock so preallocation can use the same snapshot.
int transaction(int target, struct statfs& fs) noexcept {
    char path[128];
    std::snprintf(path,sizeof(path),"/dev/shm/fl_server_patch-%lu-storage-v1.lock",
                  static_cast<unsigned long>(geteuid()));
    const int fd=open(path,O_RDONLY|O_CREAT|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK,0600);
    if (fd<0) return -1;
    struct stat st{};
    if (fstat(fd,&st)!=0 || !owned(st,false) || !on_device(target,st.st_dev)) {
        close(fd); errno=EACCES; return -1;
    }
    if (!lock_storage(fd)) { close(fd); errno=EBUSY; return -1; }
    if (fstatfs(target,&fs)!=0 || fs.f_type!=TMPFS_MAGIC) { close(fd); errno=EACCES; return -1; }
    return fd;
}
bool hex_name(const char* name, std::size_t size) noexcept {
    if (std::strlen(name)!=size) return false;
    for (std::size_t i=0;i<size;++i)
        if (!(name[i]>='0' && name[i]<='9') && !(name[i]>='a' && name[i]<='f')) return false;
    return true;
}
DIR* list(int fd) noexcept {
    // dup() would share the directory offset with the long-lived descriptor.
    const int copy=openat(fd,".",O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
    if (copy<0) return nullptr;
    DIR* stream=fdopendir(copy);
    if (!stream) close(copy);
    return stream;
}
bool dot(const char* name) noexcept { return !std::strcmp(name,".") || !std::strcmp(name,".."); }
bool generation_name(const char* name) noexcept {
    return std::strncmp(name,generation_prefix,sizeof(generation_prefix)-1)==0
        && hex_name(name+sizeof(generation_prefix)-1,32);
}
bool hex_prefix(const char* name, std::size_t length) noexcept {
    if (std::strlen(name)<length) return false;
    for (std::size_t i=0;i<length;++i)
        if (!(name[i]>='0' && name[i]<='9') && !(name[i]>='a' && name[i]<='f')) return false;
    return true;
}
bool coordination_history(const char* name) noexcept {
    constexpr char pending[]=".stage-pending-";
    if (std::strncmp(name,pending,sizeof(pending)-1)==0) {
        const char* pid=name+sizeof(pending)-1;
        const char* dash=pid+std::strspn(pid,"0123456789");
        if (dash==pid || *dash!='-') return false;
        const char* serial=dash+1;
        return *serial && serial[std::strspn(serial,"0123456789")]=='\0';
    }
    if (!hex_prefix(name,32) || name[32]!='.') return false;
    constexpr const char* suffixes[]={"present","unavailable","scan-capable","scan-skipped","scan",
        "cache-hooks","sync-roots","frontend-scripts","world-scripts","backend-assets","world-ready","hooks"};
    for (const char* suffix:suffixes) if (!std::strcmp(name+33,suffix)) return true;
    return false;
}

bool legacy_snapshot(const char* name) noexcept {
    // Accept only known generation-bearing names. Reusable content entries,
    // manager/current markers and every stable rendezvous lock stay in place.
    const char* generation=nullptr;
    if (!std::strncmp(name,"animation-direct-v5-",20) || !std::strncmp(name,"animation-direct-v6-",20))
        generation=name+20;
    if (generation) {
        if (!hex_prefix(generation,32)) return false;
        const char* suffix=generation+32;
        const auto length=std::strlen(suffix);
        return !std::strcmp(suffix,".index")
            || (*suffix=='-' && length>5 && !std::strcmp(suffix+length-5,".data"))
            || (!std::strncmp(suffix,"-node",5) && length>5
                && (!std::strcmp(suffix+length-5,".lock")
                    || (length>8 && !std::strcmp(suffix+length-8,".pending"))));
    }
    constexpr char paths[]="paths-v2-";
    const auto prefix=sizeof(paths)-1;
    return !std::strncmp(name,paths,prefix) && std::strlen(name)==prefix+32+1+64+4
        && hex_prefix(name+prefix,32) && name[prefix+32]=='-'
        && hex_prefix(name+prefix+33,64) && !std::strcmp(name+prefix+33+64,".idx");
}

struct OldGeneration {
    Descriptor directory{-1},lease{-1};
    char name[sizeof(generation_prefix)+32]{};
    OldGeneration* next=nullptr;
};
// All callers hold the storage transaction. Without a lease, only rmdir of
// an empty generation left between mkdir and lease creation is permitted.
bool pin_old_generation(int entries, const char* name, OldGeneration& old) noexcept {
    std::memcpy(old.name,name,sizeof(old.name)); // caller matched generation_name
    old.directory.fd=open_directory(entries,name);
    if (old.directory.fd<0) return false;
    old.lease.fd=openat(old.directory.fd,".lease",O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);
    if (old.lease.fd<0) return errno==ENOENT;
    return owned(old.lease.fd,false) && flock(old.lease.fd,LOCK_EX|LOCK_NB)==0;
}
bool collect_pinned(int entries, const OldGeneration& old) noexcept {
    if (old.lease.fd<0) return unlinkat(entries,old.name,AT_REMOVEDIR)==0;
    DIR* files=list(old.directory.fd);
    if (!files) return false;
    bool complete=true;
    for (;;) {
        errno=0;
        auto* item=readdir(files);
        if (!item) { if (errno) complete=false; break; }
        if (dot(item->d_name) || !std::strcmp(item->d_name,".lease")) continue;
        struct stat st{};
        // No recursive removal or symlink following. Keep the lease on any
        // partial failure so a later startup can safely finish reclamation.
        if (fstatat(old.directory.fd,item->d_name,&st,AT_SYMLINK_NOFOLLOW)!=0
            || !S_ISREG(st.st_mode) || st.st_uid!=geteuid() || (st.st_mode&0077)
            || st.st_nlink!=1 || unlinkat(old.directory.fd,item->d_name,0)!=0) complete=false;
    }
    closedir(files);
    return complete && unlinkat(old.directory.fd,".lease",0)==0 && unlinkat(entries,old.name,AT_REMOVEDIR)==0;
}
// Keep every pin until preflight succeeds. A busy sibling aborts cleanup
// before any file in this namespace is removed.
bool collect_local_generations(int entries) noexcept {
    DIR* stream=list(entries);
    if (!stream) return false;
    OldGeneration* pending=nullptr;
    bool ready=true;
    for (;;) {
        errno=0;
        auto* item=readdir(stream);
        if (!item) { ready=errno==0; break; }
        if (!generation_name(item->d_name)) continue;
        auto* old=new (std::nothrow) OldGeneration;
        if (!old) { ready=false; break; }
        old->next=pending;
        pending=old;
        if (!pin_old_generation(entries,item->d_name,*old)) { ready=false; break; }
    }
    closedir(stream);
    bool complete=ready;
    while (pending) {
        auto* old=pending;
        pending=old->next;
        if (ready && !collect_pinned(entries,*old)) complete=false;
        delete old;
    }
    return complete;
}
// Caller holds the namespace election lock and has checked participant leases.
// current records the designated owner for future elections, even after exit.
bool collect_history(int directory, bool (*matches)(const char*) noexcept) noexcept {
    DIR* files=list(directory);
    if (!files) return false;
    bool complete=true;
    for (;;) {
        errno=0;
        auto* item=readdir(files);
        if (!item) { if (errno) complete=false; break; }
        if (!matches(item->d_name)) continue;
        struct stat st{};
        if (fstatat(directory,item->d_name,&st,AT_SYMLINK_NOFOLLOW)!=0 || !owned(st,false)
            || unlinkat(directory,item->d_name,0)!=0) complete=false;
    }
    closedir(files);
    return complete;
}

} // namespace

bool preallocate(int fd, std::uint64_t offset, std::size_t bytes) noexcept {
    constexpr auto limit=static_cast<std::uint64_t>(std::numeric_limits<off_t>::max());
    if (!bytes || offset>limit || bytes>limit-offset) { errno=EOVERFLOW; return false; }
    struct statfs fs{};
    Descriptor guard{transaction(fd,fs)};
    if (guard.fd<0 || fs.f_bsize<=0) return false;
    const auto block=static_cast<std::uint64_t>(fs.f_bsize);
    // Charge a full rounded range, even if it overlaps allocated pages. This
    // conservative check needs no crash-prone userspace accounting ledger.
    const auto charge=((offset%block+bytes+block-1)/block)*block;
    const auto total=static_cast<std::uint64_t>(fs.f_blocks)*block;
    const auto available=static_cast<std::uint64_t>(fs.f_bavail)*block;
    const auto reserve=total/4>1024ULL*1024*1024 ? total/4 : 1024ULL*1024*1024;
    if (available<reserve || charge>available-reserve) {
        if (!warned.exchange(true))
            std::fprintf(stderr,"[fl_server_patch] shared-cache: tmpfs reserve reached; "
                         "available=%llu reserve=%llu request=%llu; native fallback\n",
                         static_cast<unsigned long long>(available),
                         static_cast<unsigned long long>(reserve),
                         static_cast<unsigned long long>(charge));
        errno=ENOSPC; return false;
    }
    const int error=posix_fallocate(fd,static_cast<off_t>(offset),static_cast<off_t>(bytes));
    if (error) { errno=error; return false; }
    return true;
}

int open_generation(int entries, const unsigned char (&generation)[16],
                    bool create, int& lifetime_lease) noexcept {
    struct statfs fs{};
    Descriptor guard{transaction(entries,fs)};
    if (guard.fd<0) return -1;
    char name[sizeof(generation_prefix)+32]{};
    std::memcpy(name,generation_prefix,sizeof(generation_prefix)-1);
    for (unsigned i=0;i<16;++i)
        std::snprintf(name+sizeof(generation_prefix)-1+2*i,3,"%02x",generation[i]);
    if (create && mkdirat(entries,name,0700)!=0 && errno!=EEXIST) return -1;
    const int directory=open_directory(entries,name);
    if (directory<0) return -1;
    const int lease=openat(directory,".lease",O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK
                           |(create ? O_CREAT : 0),0600);
    if (lease<0 || !owned(lease,false) || flock(lease,LOCK_SH|LOCK_NB)!=0) {
        if (lease>=0) close(lease);
        close(directory); return -1;
    }
    lifetime_lease=lease;
    return directory;
}

bool prepare_manager(int coordinator_root, int directory, int entries) noexcept {
    struct statfs fs{};
    Descriptor guard{transaction(coordinator_root,fs)};
    struct stat local{};
    if (guard.fd<0 || fstat(entries,&local)!=0 || !on_device(coordinator_root,local.st_dev)
        || !collect_local_generations(entries) || !collect_history(entries,legacy_snapshot)
        || !collect_history(directory,coordination_history)) return false;
    DIR* namespaces=list(coordinator_root);
    if (!namespaces) return false;
    while (auto* item=readdir(namespaces)) {
        if (!hex_name(item->d_name,64)) continue;
        Descriptor space{open_directory(coordinator_root,item->d_name)};
        if (space.fd<0) continue;
        ino_t inode{};
        Descriptor other{open_directory(space.fd,"entries",&inode)};
        if (other.fd<0 || inode==local.st_ino) continue; // Same device, local entries already collected.
        DIR* generations=list(other.fd);
        if (!generations) continue;
        bool idle=true;
        for (;;) {
            errno=0;
            auto* entry=readdir(generations);
            if (!entry) { if (errno) idle=false; break; }
            if (!generation_name(entry->d_name)) continue;
            OldGeneration old;
            if (!pin_old_generation(other.fd,entry->d_name,old) || !collect_pinned(other.fd,old)) idle=false;
        }
        closedir(generations);
        if (!idle) continue;
        // A historical build/cluster can still be starting or serving a legacy
        // manager. Never wait on its election while holding the storage lock.
        Descriptor election{openat(space.fd,"election.lock",O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK)};
        if (election.fd<0 || !owned(election.fd,false) || flock(election.fd,LOCK_EX|LOCK_NB)!=0) continue;
        Descriptor manager{openat(space.fd,"manager.lock",O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK)};
        if (manager.fd<0 && errno!=ENOENT) continue;
        if (manager.fd>=0 && (!owned(manager.fd,false) || flock(manager.fd,LOCK_SH|LOCK_NB)!=0)) continue;
        if (!collect_history(space.fd,coordination_history))
            std::fprintf(stderr,"[fl_server_patch] shared-cache: incomplete historical namespace cleanup: %s\n",item->d_name);
    }
    closedir(namespaces);
    return true;
}
} // namespace fl_server_patch::shared_cache_storage
