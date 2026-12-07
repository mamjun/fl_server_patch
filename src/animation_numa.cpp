#include "animation_numa.hpp"
#include "shared_cache_storage.hpp"
#include "diagnostics.hpp"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <linux/mempolicy.h>
#include <sched.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

namespace fl_server_patch::animation_numa {
namespace {
constexpr unsigned max_nodes=1024;
constexpr unsigned word_bits=8*sizeof(unsigned long);
int local_node=-1;
pid_t owner=0;
#if FL_SERVER_PATCH_DIAGNOSTICS
std::atomic<unsigned long long> copies{0},copy_bytes{0},reuses{0},fallbacks{0};
#endif
std::atomic<bool> warned{false};

struct Descriptor {
    int fd;
    ~Descriptor() { if (fd>=0) close(fd); }
};
struct Mapping {
    void* pointer;
    std::size_t bytes;
    ~Mapping() { if (pointer!=MAP_FAILED) munmap(pointer,bytes); }
};
bool owned_file(int fd, off_t length=-1) noexcept {
    struct stat st{};
    return fstat(fd,&st)==0 && S_ISREG(st.st_mode) && st.st_uid==geteuid()
        && (st.st_mode&0077)==0 && (length<0 || st.st_size==length);
}
void failed(const char* reason) noexcept {
    FL_PATCH_DEBUG_ONLY(++fallbacks);
    if (!warned.exchange(true))
        std::fprintf(stderr,"[fl_server_patch] animation-numa: node=%d %s; using source pages\n",
                     local_node,reason);
}
int cpu_node(int cpu) noexcept {
    char path[128];
    std::snprintf(path,sizeof(path),"/sys/devices/system/cpu/cpu%d",cpu);
    DIR* directory=opendir(path);
    if (!directory) return -1;
    int result=-1;
    while (auto* entry=readdir(directory)) {
        unsigned id=0; char extra=0;
        if (std::sscanf(entry->d_name,"node%u%c",&id,&extra)==1 && id<max_nodes) {
            result=static_cast<int>(id); break;
        }
    }
    closedir(directory);
    return result;
}
bool lock_bounded(int fd) noexcept {
    // Serialize a node's builders, including across processes. A crashed
    // builder releases flock automatically; readers never map its temp file.
    struct timespec start{},now{};
    if (flock(fd,LOCK_EX|LOCK_NB)==0) return true;
    if (errno!=EWOULDBLOCK && errno!=EAGAIN && errno!=EINTR) return false;
    if (clock_gettime(CLOCK_MONOTONIC,&start)!=0) return false;
    for (;;) {
        struct timespec pause{0,10000000};
        nanosleep(&pause,nullptr);
        if (flock(fd,LOCK_EX|LOCK_NB)==0) return true;
        if (errno!=EWOULDBLOCK && errno!=EAGAIN && errno!=EINTR) return false;
        if (clock_gettime(CLOCK_MONOTONIC,&now)!=0) return false;
        const auto elapsed=(now.tv_sec-start.tv_sec)*1000000000LL+now.tv_nsec-start.tv_nsec;
        if (elapsed>=2000000000LL) return false;
    }
}
int open_ready(int directory, const char* name, std::size_t bytes) noexcept {
    const int fd=openat(directory,name,O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);
    if (fd<0) return -1;
    if (owned_file(fd,static_cast<off_t>(bytes))) return fd;
    close(fd); errno=EINVAL; return -1;
}
} // namespace

void configure(bool requested) noexcept {
    owner=getpid();
    local_node=-1;
    if (!requested) return;
    cpu_set_t cpus;
    if (sched_getaffinity(0,sizeof(cpus),&cpus)!=0) {
        failed("cannot read startup CPU affinity"); return;
    }
    int selected=-1;
    for (int cpu=0;cpu<CPU_SETSIZE;++cpu) {
        if (!CPU_ISSET(cpu,&cpus)) continue;
        const int candidate=cpu_node(cpu);
        if (candidate<0 || (selected>=0 && candidate!=selected)) {
            failed("startup CPUs are not confined to one NUMA node"); return;
        }
        selected=candidate;
    }
    if (selected<0) { failed("startup CPU mask is empty"); return; }
    // Probe allowed memory nodes as well as CPU topology. No policy is changed.
    unsigned long allowed[max_nodes/word_bits]{};
    if (syscall(SYS_get_mempolicy,nullptr,allowed,max_nodes,nullptr,MPOL_F_MEMS_ALLOWED)!=0
        || !(allowed[selected/word_bits] & (1UL<<(selected%word_bits)))) {
        failed("target memory node is unavailable or mempolicy is denied"); return;
    }
    local_node=selected;
    fl_server_patch::log_install("[fl_server_patch] animation-numa: node=%d enabled; immutable ranges replicated on demand\n",
                 local_node);
}

int node() noexcept { return owner==getpid() ? local_node : -1; }

bool preallocate(int fd, void* mapping, std::size_t bytes,
                 std::uint64_t offset, int target_node) noexcept {
    if (target_node>=0) {
        if (target_node>=static_cast<int>(max_nodes)) return false;
        unsigned long mask[max_nodes/word_bits]{};
        mask[target_node/word_bits]|=1UL<<(target_node%word_bits);
        // For MAP_SHARED tmpfs, mbind installs the file's shared range policy.
        // Unlike a temporary thread policy, this survives later refaults.
        if (syscall(SYS_mbind,mapping,bytes,MPOL_BIND|MPOL_F_STATIC_NODES,
                    mask,max_nodes,0)!=0) return false;
    }
    return shared_cache_storage::preallocate(fd,offset,bytes);
}

int replica(int directory, const char* prefix, std::uint32_t segment,
            int source_fd, std::uint64_t offset, std::size_t bytes,
            int source_node) noexcept {
    const int target=node();
    if (target<0 || source_node<0 || target==source_node) return -1;
    char name[192];
    const int length=std::snprintf(name,sizeof(name),"%s-node%d-%u-%llu-%zu.data",prefix,target,segment,
                                  static_cast<unsigned long long>(offset),bytes);
    if (length<0 || length>=static_cast<int>(sizeof(name))) { failed("replica name too long"); return -1; }
    int ready=open_ready(directory,name,bytes);
    if (ready>=0) { FL_PATCH_DEBUG_ONLY(++reuses); return ready; }
    if (errno!=ENOENT) { failed("replica is unreadable or invalid"); return -1; }
    char lock_name[128];
    std::snprintf(lock_name,sizeof(lock_name),"%s-node%d.lock",prefix,target);
    Descriptor lock{openat(directory,lock_name,O_RDWR|O_CREAT|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK,0600)};
    if (lock.fd<0 || !owned_file(lock.fd) || !lock_bounded(lock.fd)) {
        failed("replica builder lock unavailable or timed out"); return -1;
    }
    // A peer may have published this exact range while we acquired the lock.
    ready=open_ready(directory,name,bytes);
    if (ready>=0) { FL_PATCH_DEBUG_ONLY(++reuses); return ready; }
    if (errno!=ENOENT) { failed("replica is unreadable or invalid"); return -1; }
    // Exactly one staging name per node, protected by its generation lock.
    // Reclaim an interrupted builder's unpublished inode before allocating.
    char temporary[128];
    std::snprintf(temporary,sizeof(temporary),"%s-node%d.pending",prefix,target);
    {
        Descriptor stale{openat(directory,temporary,O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK)};
        if (stale.fd>=0) {
            if (!owned_file(stale.fd) || unlinkat(directory,temporary,0)!=0) {
                failed("cannot reclaim interrupted replica"); return -1;
            }
        } else if (errno!=ENOENT) {
            failed("cannot inspect interrupted replica"); return -1;
        }
    }
    Descriptor output{openat(directory,temporary,O_RDWR|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW,0600)};
    if (output.fd<0) { failed("cannot create replica staging file"); return -1; }
    struct Pending {
        int directory; const char* name;
        ~Pending() { if (name) unlinkat(directory,name,0); }
    } pending{directory,temporary};
    if (ftruncate(output.fd,static_cast<off_t>(bytes))!=0) {
        failed("cannot size replica staging file"); return -1;
    }
    Mapping mapping{mmap(nullptr,bytes,PROT_NONE,MAP_SHARED,output.fd,0),bytes};
    if (mapping.pointer==MAP_FAILED || munlock(mapping.pointer,bytes)!=0
        || !preallocate(output.fd,mapping.pointer,bytes,0,target)
        || mprotect(mapping.pointer,bytes,PROT_READ|PROT_WRITE)!=0) {
        failed("cannot allocate replica on target node"); return -1;
    }
    (void)madvise(mapping.pointer,bytes,MADV_DONTDUMP);
    std::size_t copied=0;
    while (copied<bytes) {
        const auto count=pread(source_fd,static_cast<unsigned char*>(mapping.pointer)+copied,
                               bytes-copied,static_cast<off_t>(offset+copied));
        if (count<0 && errno==EINTR) continue;
        if (count<=0) { failed("cannot copy immutable source range"); return -1; }
        copied+=static_cast<std::size_t>(count);
    }
    // Shared bytes are complete before the immutable inode becomes visible.
    // No marker can outlive a partially copied file. We trust generation data,
    // matching the existing snapshot policy; no content hash is introduced.
    if (mprotect(mapping.pointer,bytes,PROT_READ)!=0 || fchmod(output.fd,0400)!=0
        || renameat(directory,temporary,directory,name)!=0) {
        failed("cannot publish replica"); return -1;
    }
    pending.name=nullptr;
    ready=open_ready(directory,name,bytes);
    if (ready<0) { failed("cannot reopen published replica"); return -1; }
    FL_PATCH_DEBUG_ONLY(++copies; copy_bytes+=bytes);
    return ready;
}

void report() noexcept {
    if (node()<0) return;
    FL_PATCH_DEBUG_LOG(stderr,"[fl_server_patch] animation-numa totals: node=%d copies=%llu bytes=%llu reuses=%llu fallbacks=%llu\n",
                 local_node,copies.load(),copy_bytes.load(),reuses.load(),fallbacks.load());
}
} // namespace fl_server_patch::animation_numa
