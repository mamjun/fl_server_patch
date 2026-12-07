#include "po_cache_storage.hpp"
#include "file_metadata_key.hpp"
#include "cache_coordinator.hpp"
#include "shared_cache_storage.hpp"

#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <linux/magic.h>
#include <mutex>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <unistd.h>

namespace fl_server_patch::po_cache::storage {
namespace {
constexpr char magic[8]={'F','L','P','O','M','A','P',1};
struct Header {
    char magic[8];
    Stamp stamp;
    std::uint64_t size;
    std::uint32_t count, reserved;
};
struct Snapshot { void* address; std::size_t size, references; };
struct Slot { unsigned char key[32]; Snapshot* snapshot; Slot* next; };
std::mutex mutex;
int directory=-1;
pid_t owner_pid=0;
char archive[PATH_MAX]{};
Slot* slots=nullptr;

struct Descriptor {
    int fd;
    ~Descriptor() { if (fd>=0) close(fd); }
};
bool same(const Stamp& a, const Stamp& b) noexcept {
    return a.size==b.size && a.seconds==b.seconds && a.nanoseconds==b.nanoseconds;
}
bool stamp(Stamp& result) noexcept {
    struct stat st{};
    if (stat(archive,&st)!=0 || !S_ISREG(st.st_mode) || st.st_size<0) return false;
    result={static_cast<std::uint64_t>(st.st_size),st.st_mtim.tv_sec,st.st_mtim.tv_nsec};
    return true;
}
void hex(const unsigned char* key, char* name) noexcept {
    constexpr char digits[]="0123456789abcdef";
    for (std::size_t i=0;i<32;++i) {
        name[2*i]=digits[key[i]>>4]; name[2*i+1]=digits[key[i]&15];
    }
    name[64]=0;
}
void filename(const unsigned char* key, char (&name)[80]) noexcept {
    hex(key,name); std::strcat(name,".po-native");
}
bool private_file(int fd, bool is_directory, struct stat& st) noexcept {
    return fstat(fd,&st)==0 && st.st_uid==geteuid() && (st.st_mode&0077)==0
        && (is_directory ? S_ISDIR(st.st_mode) : S_ISREG(st.st_mode));
}
bool initialize() noexcept {
    if (directory>=0) return owner_pid==getpid();
    // The normal game cwd is data. The executable-relative fallback also
    // supports launchers that retain bin64 as cwd.
    if (!realpath("databundles/scripts.zip",archive)) {
        char executable[PATH_MAX];
        const auto size=readlink("/proc/self/exe",executable,sizeof(executable)-1);
        if (size<=0 || size>=static_cast<ssize_t>(sizeof(executable)-1)) return false;
        executable[size]=0;
        char* slash=std::strrchr(executable,'/');
        if (!slash) return false;
        *slash=0;
        char candidate[PATH_MAX];
        const auto n=std::snprintf(candidate,sizeof(candidate),"%s/../data/databundles/scripts.zip",executable);
        if (n<0 || static_cast<std::size_t>(n)>=sizeof(candidate) || !realpath(candidate,archive)) return false;
    }
    file_metadata_key::Key key;
    key.field(archive,std::strlen(archive));
    unsigned char bytes[32]; key.finish(bytes);
    char identity[65]; hex(bytes,identity);
    char path[160];
    std::snprintf(path,sizeof(path),"/dev/shm/fl_server_patch-%lu-po-native-v1-%s",
                  static_cast<unsigned long>(geteuid()),identity);
    if (cache_coordinator::is_manager() && mkdir(path,0700)!=0 && errno!=EEXIST) return false;
    Descriptor dir{open(path,O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW)};
    struct statfs fs{};
    struct stat st{};
    if (dir.fd<0 || !private_file(dir.fd,true,st) || fstatfs(dir.fd,&fs)!=0 || fs.f_type!=TMPFS_MAGIC) return false;
    // tmpfs survives game-process restarts, but not a host reboot. Never join
    // the animation coordinator's disposable per-launch generation here.
    directory=dir.fd; dir.fd=-1;
    owner_pid=getpid();
    return true;
}
void drop(Snapshot* snapshot) noexcept {
    if (snapshot && --snapshot->references==0) {
        munmap(snapshot->address,snapshot->size); std::free(snapshot);
    }
}
Snapshot* map_current(const Ticket& ticket) noexcept {
    char name[80]; filename(ticket.key,name);
    Descriptor file{openat(directory,name,O_RDONLY|O_CLOEXEC|O_NOFOLLOW)};
    struct stat st{};
    if (file.fd<0 || !private_file(file.fd,false,st)
        || st.st_size<static_cast<off_t>(sizeof(Header)) || st.st_size>PTRDIFF_MAX) return nullptr;
    const auto size=static_cast<std::size_t>(st.st_size);
    void* address=mmap(nullptr,size,PROT_READ,MAP_SHARED,file.fd,0);
    if (address==MAP_FAILED) return nullptr;
    const auto* header=static_cast<const Header*>(address);
    // Trust entry lengths and count established by serialization and complete publication.
    if (std::memcmp(header->magic,magic,8) || !same(header->stamp,ticket.stamp)
        || header->size!=size-sizeof(Header) || header->reserved!=0) {
        munmap(address,size); return nullptr;
    }
    auto* snapshot=static_cast<Snapshot*>(std::malloc(sizeof(Snapshot)));
    if (!snapshot) { munmap(address,size); return nullptr; }
    *snapshot={address,size,1};
    return snapshot;
}
Slot* slot_for(const unsigned char* key) noexcept {
    for (auto* slot=slots;slot;slot=slot->next)
        if (!std::memcmp(slot->key,key,32)) return slot;
    auto* slot=static_cast<Slot*>(std::calloc(1,sizeof(Slot)));
    if (!slot) return nullptr;
    std::memcpy(slot->key,key,32); slot->next=slots; slots=slot;
    return slot;
}
bool write_all(int fd, const void* data, std::size_t size, off_t offset) noexcept {
    const auto* bytes=static_cast<const unsigned char*>(data);
    while (size) {
        const auto written=pwrite(fd,bytes,size,offset);
        if (written<0 && errno==EINTR) continue;
        if (written<=0) return false;
        bytes+=written; size-=written; offset+=written;
    }
    return true;
}
}

bool lookup(const char* path, Ticket& ticket, View& view) noexcept {
    std::lock_guard<std::mutex> lock(mutex);
    if (!initialize() || !stamp(ticket.stamp)) return false;
    char resolved[PATH_MAX];
    if (!realpath(path,resolved)) return false;
    file_metadata_key::Key key; key.field(resolved,std::strlen(resolved)); key.finish(ticket.key);
    auto* slot=slot_for(ticket.key);
    if (!slot) return false;
    if (slot->snapshot && !same(static_cast<const Header*>(slot->snapshot->address)->stamp,ticket.stamp)) {
        drop(slot->snapshot); slot->snapshot=nullptr;
    }
    if (!slot->snapshot) slot->snapshot=map_current(ticket);
    if (slot->snapshot) {
        ++slot->snapshot->references;
        const auto* header=static_cast<const Header*>(slot->snapshot->address);
        view={reinterpret_cast<const unsigned char*>(header+1),static_cast<std::size_t>(header->size),
              header->count,slot->snapshot};
    }
    return true;
}
void release(View& view) noexcept {
    std::lock_guard<std::mutex> lock(mutex);
    drop(static_cast<Snapshot*>(view.owner)); view={};
}
bool publish(const Ticket& ticket, const void* data, std::size_t size, std::uint32_t count) noexcept {
    std::lock_guard<std::mutex> lock(mutex);
    Stamp current{};
    if (!initialize() || !stamp(current) || !same(current,ticket.stamp)
        || size>static_cast<std::size_t>(PTRDIFF_MAX)-sizeof(Header)) return false;
    // Independent clusters can share the same installation and staging name.
    Descriptor guard{openat(directory,".guard",O_RDONLY|O_CREAT|O_CLOEXEC|O_NOFOLLOW,0600)};
    struct stat st{};
    if (guard.fd<0 || !private_file(guard.fd,false,st) || flock(guard.fd,LOCK_EX|LOCK_NB)!=0) return false;
    auto* slot=slot_for(ticket.key);
    if (!slot) return false;
    if (slot->snapshot && same(static_cast<const Header*>(slot->snapshot->address)->stamp,current)) return true;
    if (auto* existing=map_current(ticket)) {
        drop(slot->snapshot); slot->snapshot=existing; return true;
    }
    // The guard protects a single staging name; never truncate an inode a
    // reader might already have mapped. Publication replaces the stable name.
    (void)unlinkat(directory,".pending",0);
    Descriptor file{openat(directory,".pending",O_RDWR|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW,0600)};
    if (file.fd<0) return false;
    Header header{}; std::memcpy(header.magic,magic,8);
    header.stamp=current; header.size=size; header.count=count;
    char name[80]; filename(ticket.key,name);
    bool ok=shared_cache_storage::preallocate(file.fd,0,sizeof(Header)+size)
        && write_all(file.fd,&header,sizeof(header),0)
        && write_all(file.fd,data,size,sizeof(header)) && fchmod(file.fd,0400)==0;
    const int closed=close(file.fd); file.fd=-1;
    ok=ok && closed==0
        && stamp(current) && same(current,ticket.stamp)
        && renameat(directory,".pending",directory,name)==0;
    if (!ok) { (void)unlinkat(directory,".pending",0); return false; }
    drop(slot->snapshot); slot->snapshot=map_current(ticket);
    return true;
}
}
