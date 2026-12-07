#include "patch_locator.hpp"
#include "diagnostics.hpp"
#include "animation_snapshot.hpp"
#include "animation_numa.hpp"

#include "animation_cache_detail.hpp"
#include "animation_snapshot_profile.hpp"
#include "animation_source_profile.hpp"
#include "cache_coordinator.hpp"
#include "shared_cache_storage.hpp"
#include "file_metadata_key.hpp"
#include "native_call_relay.hpp"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <elf.h>
#include <fcntl.h>
#include <limits>
#include <limits.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace fl_server_patch::animation_snapshot {
namespace {
using Address = std::uintptr_t;
using LoadFunction = std::uint64_t (*)(void*,void*,void*,const char*,unsigned char,unsigned char);
using AllocateArray = void* (*)(std::size_t);
using DeleteArray = void (*)(void*);
using HashName = Address (*)(void*,const char*);
using Extract = std::uint32_t (*)(void*,const char*,animation_cache::Buffer*);
using GrowBuffer = void (*)(animation_cache::Buffer*,std::size_t);
using ResourceStatus = std::uint32_t (*)(void*);
namespace snapshot_profile=animation_snapshot_profile;

constexpr std::uint32_t format_version=6;
constexpr std::uint32_t index_capacity=65536;
constexpr std::uint32_t max_segments=128;
constexpr std::uint64_t segment_size=64ULL*1024*1024;
constexpr std::uint32_t entry_magic=0x32415344; // DSA2
constexpr std::uint64_t null_index=std::numeric_limits<std::uint64_t>::max();
constexpr std::size_t animation_record_size=72, frame_record_size=40, element_record_size=48;

// No payload digest: identity is generation + resolved source metadata + flags.
// This session cache assumes files remain unchanged while they are loaded.
struct Source {
    std::uint64_t device{},inode{},size{};
    std::int64_t mtime_sec{},mtime_nsec{},ctime_sec{},ctime_nsec{};
};
struct Header {
    char magic[8];
    std::uint32_t version,capacity;
    std::uint64_t layout;
    unsigned char generation[16];
    std::uint32_t ready,source_node_plus_one; // 0: original allocation policy.
};
struct IndexEntry {
    std::uint64_t hash;
    std::uint64_t offset,length;
    std::uint32_t segment,state;
};
struct Entry {
    std::uint32_t magic,version,flags,path_length;
    Source source;
    std::uint32_t animation_count,frame_count,element_count,element_segment;
    std::uint64_t element_offset,element_bytes;
    std::uint64_t animation_offset,frame_offset,names_offset,total_size;
};
// Build entries use a separate bucket domain and magic in the same append-only
// index. Names are length-prefixed bytes; native pointers and handles are never
// serialized. Symbols refer to shared frames by index.
constexpr std::uint32_t build_magic=0x34425344; // DSB4 layout; v6 adds per-node payload replicas.
constexpr std::uint64_t build_domain=0x4255494c445f5634ULL;
constexpr std::size_t build_fields[]={0x60,0x70,0x78};
constexpr std::size_t build_counts[]={0x8c,0x80,0x84};
constexpr std::size_t build_strides[]={52,8,24};
struct BuildSection {
    std::uint32_t segment,count;
    std::uint64_t offset,length;
};
struct BuildEntry {
    std::uint32_t magic,version,flags,path_length;
    Source source;
    std::uint32_t symbol_count,stub_version;
    BuildSection sections[3];
    std::uint64_t symbols_offset,stub_offset,stub_size;
    std::uint64_t total_size;
};
struct BuildSymbol {
    std::uint32_t hash,count;
    std::uint64_t frame_index;
};
static_assert(sizeof(BuildSymbol)==16);
static_assert(__atomic_always_lock_free(sizeof(std::uint32_t),nullptr),
              "Shared publication requires lock-free aligned 32-bit atomics");
struct Segment {
    int fd=-1;
    Address writer=0,view=0;
    std::uint64_t used=0;
    std::uint16_t* view_pages=nullptr;
    bool mapping_failed=false;
};
struct Block {
    std::uint32_t segment=0;
    std::uint64_t offset=0,length=0;
    Address pointer=0;
};
struct Allocation { Address pointer; Allocation* next; };
struct Request {
    Request* previous{};
    Address object{};
    char source_path[PATH_MAX]{};
    Source source{};
    std::uint32_t flags{};
    animation_cache::SnapshotPublication publication{};
    bool candidate{},eligible{},capture_ok=true,restored{},build_adopted{};
    Block elements{};
    Block build_blocks[3]{};
    bool build_capture_ok=true;
    const BuildEntry* prepared_build{};
    Address prepared_symbols{},prepared_arrays[3]{};
    bool build_stub_used=false;
    char* names{};
    std::size_t names_size{},names_capacity{};
    std::uint32_t name_count{};
    ~Request() { std::free(names); }
};
thread_local Request* current_request=nullptr;
pthread_mutex_t storage_mutex=PTHREAD_MUTEX_INITIALIZER;
struct Lock {
    Lock() { pthread_mutex_lock(&storage_mutex); }
    ~Lock() { pthread_mutex_unlock(&storage_mutex); }
};
std::atomic<bool> enabled_state{false};
bool manager_role=false;
int source_node=-1;
dst::Image source_image{};
Address local_load_address=0,redirected_load_address=0;
std::atomic<bool> storage_ready{false};
bool manager_storage_attempted=false;
pid_t owner_pid=0;
int directory_fd=-1;
IndexEntry* index_entries=nullptr;
Segment segments[max_segments];
std::uint32_t writer_segment=0;
constexpr std::size_t allocation_buckets=4096;
Allocation* allocations[allocation_buckets]{};
Address loader_rva=0;
char storage_prefix[96]{};
LoadFunction original_load=nullptr;
AllocateArray original_new_array=nullptr;
DeleteArray original_delete_array=nullptr;
HashName original_hash_name=nullptr;
Extract previous_extract=nullptr;
GrowBuffer original_grow=nullptr;
ResourceStatus original_status=nullptr;
std::atomic<unsigned long long> exported_count{0},exported_bytes{0},hit_count{0},hit_bytes{0},
    miss_count{0},invalid_count{0},native_build_count{0},fallback_error_count{0};
std::atomic<unsigned long long> build_exported{0},build_export_bytes{0},build_hits{0},
    build_hit_bytes{0},build_misses{0},build_errors{0},build_parse_skips{0};

template<class T> T read_value(Address address) noexcept {
    T value{}; std::memcpy(&value,reinterpret_cast<const void*>(address),sizeof(value)); return value;
}
template<class T> void write_value(Address address,T value) noexcept {
    std::memcpy(reinterpret_cast<void*>(address),&value,sizeof(value));
}
std::size_t page_size() noexcept {
    static const long value=sysconf(_SC_PAGESIZE);
    return value>0 ? static_cast<std::size_t>(value) : 4096;
}
std::uint64_t align_up(std::uint64_t n,std::uint64_t alignment) noexcept {
    return (n+alignment-1)&~(alignment-1);
}
bool private_file(int fd) noexcept {
    struct stat st{};
    return fstat(fd,&st)==0 && S_ISREG(st.st_mode) && st.st_uid==geteuid() && (st.st_mode&0077)==0;
}
bool source_for(const char* path,Source& source,char* canonical) noexcept {
    if (!path || !realpath(path,canonical)) return false;
    struct stat st{};
    if (stat(canonical,&st)!=0 || !S_ISREG(st.st_mode) || st.st_size<0) return false;
    source={static_cast<std::uint64_t>(st.st_dev),static_cast<std::uint64_t>(st.st_ino),
            static_cast<std::uint64_t>(st.st_size),st.st_mtim.tv_sec,st.st_mtim.tv_nsec,
            st.st_ctim.tv_sec,st.st_ctim.tv_nsec};
    return true;
}
bool same_source(const Source& a,const Source& b) noexcept {
    return a.device==b.device && a.inode==b.inode && a.size==b.size
        && a.mtime_sec==b.mtime_sec && a.mtime_nsec==b.mtime_nsec
        && a.ctime_sec==b.ctime_sec && a.ctime_nsec==b.ctime_nsec;
}
std::uint64_t key_for(const Request& request) noexcept {
    // Bucket selection only. Lookup also compares the complete key.
    std::uint64_t hash=14695981039346656037ULL;
    for (const auto* p=request.source_path;*p;++p) {
        hash^=static_cast<unsigned char>(*p); hash*=1099511628211ULL;
    }
    hash^=request.flags; hash*=1099511628211ULL;
    return hash;
}
// Snapshot allocations start on page boundaries on Linux x86-64.
std::size_t allocation_bucket(Address pointer) noexcept {
    const auto page=pointer>>12;
    return (page^(page>>12)^(page>>24))%allocation_buckets;
}
bool registered(Address pointer) noexcept {
    for (auto* p=allocations[allocation_bucket(pointer)];p;p=p->next)
        if (p->pointer==pointer) return true;
    return false;
}
bool register_allocation(Address pointer) noexcept {
    if (!pointer || registered(pointer)) return true;
    auto* p=static_cast<Allocation*>(std::malloc(sizeof(Allocation)));
    if (!p) return false;
    const auto bucket=allocation_bucket(pointer);
    *p={pointer,allocations[bucket]}; allocations[bucket]=p;
    return true;
}
void delete_if_snapshot_mapped(void* pointer) noexcept {
    if (!pointer) return;
    { Lock lock; if (registered(reinterpret_cast<Address>(pointer))) return; }
    original_delete_array(pointer);
}

// Call only under storage_mutex. A missing owner/index is retried on later loads.
bool initialize_storage() noexcept {
    if (storage_ready.load(std::memory_order_relaxed)) return true;
    if (owner_pid!=getpid()) return false;
    unsigned char generation[16]{};
    if (!cache_coordinator::snapshot_generation(generation)) return false;
    const int directory=cache_coordinator::snapshot_directory();
    if (directory<0) return false;
    char hex[33]{};
    for (unsigned i=0;i<16;++i) std::snprintf(hex+2*i,3,"%02x",generation[i]);
    std::snprintf(storage_prefix,sizeof(storage_prefix),"animation-direct-v6-%s",hex);
    char name[128]; std::snprintf(name,sizeof(name),"%s.index",storage_prefix);
    if (manager_role && manager_storage_attempted) return false;
    if (manager_role) manager_storage_attempted=true;
    const int fd=openat(directory,name,(manager_role ? O_RDWR|O_CREAT|O_EXCL : O_RDONLY)
                        |O_CLOEXEC|O_NOFOLLOW,0600);
    if (fd<0) return false;
    const std::size_t length=static_cast<std::size_t>(align_up(sizeof(Header),64))
        +index_capacity*sizeof(IndexEntry);
    bool ok=private_file(fd);
    if (manager_role && ok) ok=shared_cache_storage::preallocate(fd,0,length);
    struct stat st{};
    ok=ok && fstat(fd,&st)==0 && st.st_size==static_cast<off_t>(length);
    void* memory=ok ? mmap(nullptr,length,PROT_READ|(manager_role ? PROT_WRITE:0),
                           MAP_SHARED,fd,0) : MAP_FAILED;
    if (memory==MAP_FAILED) {
        if (manager_role) (void)unlinkat(directory,name,0);
        close(fd); return false;
    }
    (void)munlock(memory,length);
    (void)madvise(memory,length,MADV_DONTDUMP);
    auto* h=static_cast<Header*>(memory);
    if (manager_role) {
        std::memset(memory,0,length);
        std::memcpy(h->magic,"FLDANIM6",8);
        h->version=format_version; h->capacity=index_capacity; h->layout=loader_rva;
        std::memcpy(h->generation,generation,16);
        h->source_node_plus_one=static_cast<std::uint32_t>(animation_numa::node()+1);
        __atomic_store_n(&h->ready,1,__ATOMIC_RELEASE);
    }
    if (__atomic_load_n(&h->ready,__ATOMIC_ACQUIRE)!=1
        || std::memcmp(h->magic,"FLDANIM6",8)!=0 || h->version!=format_version
        || h->capacity!=index_capacity || h->layout!=loader_rva
        || h->source_node_plus_one>1024
        || std::memcmp(h->generation,generation,16)!=0) {
        munmap(memory,length); close(fd); return false;
    }
    directory_fd=directory;
    source_node=static_cast<int>(h->source_node_plus_one)-1;
    if (!manager_role && animation_numa::node()>=0 && source_node<0)
        std::fprintf(stderr,"[fl_server_patch] animation-numa: manager did not enable node allocation; using source pages\n");
    close(fd); // The generation inode remains alive through this mapping.
    index_entries=reinterpret_cast<IndexEntry*>(reinterpret_cast<Address>(memory)+align_up(sizeof(Header),64));
    storage_ready.store(true,std::memory_order_release);
    return true;
}
bool open_segment(std::uint32_t id) noexcept {
    if (id>=max_segments) return false;
    auto& segment=segments[id];
    if (segment.mapping_failed) return false;
    if (segment.fd>=0) return true;
    char name[128]; std::snprintf(name,sizeof(name),"%s-%u.data",storage_prefix,id);
    int fd=openat(directory_fd,name,(manager_role ? O_RDWR|O_CREAT|O_EXCL:O_RDONLY)
                  |O_CLOEXEC|O_NOFOLLOW,0600);
    if (fd<0 || !private_file(fd)) { if (fd>=0) close(fd); return false; }
    if (manager_role && ftruncate(fd,static_cast<off_t>(segment_size))!=0) { close(fd); return false; }
    struct stat st{};
    if (fstat(fd,&st)!=0 || st.st_size!=static_cast<off_t>(segment_size)) { close(fd); return false; }
    // Reserve address space without touching sparse tmpfs pages. Individual
    // allocated blocks are mapped into this owned reservation before binding
    // and fallocate; they remain inaccessible until preallocation succeeds.
    void* memory=mmap(nullptr,segment_size,PROT_NONE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
    if (memory==MAP_FAILED) { close(fd); return false; }
    (void)munlock(memory,segment_size);
    segment.fd=fd;
    if (manager_role) segment.writer=reinterpret_cast<Address>(memory);
    else segment.view=reinterpret_cast<Address>(memory);
    return true;
}
bool allocate_block(std::uint64_t bytes,Block& result) noexcept {
    if (!bytes || bytes>segment_size) return false;
    const auto span=align_up(bytes,page_size());
    for (;writer_segment<max_segments;++writer_segment) {
        if (!open_segment(writer_segment)) return false;
        auto& segment=segments[writer_segment];
        if (span>segment_size-segment.used) continue;
        const auto offset=segment.used;
        const Address target=segment.writer+offset;
        void* p=mmap(reinterpret_cast<void*>(target),span,PROT_NONE,
                     MAP_SHARED|MAP_FIXED,segment.fd,static_cast<off_t>(offset));
        // A failed MAP_FIXED may have removed the old reservation. Never
        // retry into that address: another thread could subsequently own it.
        if (p==MAP_FAILED) { segment.mapping_failed=true; return false; }
        // Remove inherited MCL_FUTURE before access, then install the tmpfs
        // shared node policy BEFORE preallocation can create backing pages.
        // Exhaustion must fail before returning any pointer to native code.
        if (munlock(p,span)!=0 || !animation_numa::preallocate(segment.fd,p,span,offset,source_node)
            || mprotect(p,span,PROT_READ|PROT_WRITE)!=0) {
            segment.mapping_failed=true;
            if (source_node>=0)
                std::fprintf(stderr,"[fl_server_patch] animation-numa: source allocation failed on node=%d; native array fallback\n",source_node);
            return false;
        }
        (void)madvise(p,span,MADV_DONTDUMP);
        // An untouched range of the exclusively created, append-only file already reads as zero.
        segment.used+=span;
        result={writer_segment,offset,bytes,target};
        return true;
    }
    return false;
}
// Private view per segment, with only requested immutable pages activated.
// Never remap a previously activated range (it may already contain COW writes).
// The first page stores the range length; continuation pages cannot start a mapping.
constexpr auto continuation_page=std::numeric_limits<std::uint16_t>::max();
static_assert(segment_size/4096 < continuation_page);
enum class ViewUse { restore_metadata, runtime_array };
Address map_view(std::uint32_t id,std::uint64_t offset,std::uint64_t bytes,ViewUse use) noexcept {
    const auto page_bytes=page_size();
    if (!bytes || id>=max_segments || offset%page_bytes!=0 || offset>=segment_size
        || bytes>segment_size-offset || !open_segment(id)) return 0;
    auto& segment=segments[id];
    const auto span=align_up(bytes,page_bytes);
    if (!segment.view_pages) {
        segment.view_pages=static_cast<std::uint16_t*>(std::calloc(segment_size/page_bytes,sizeof(std::uint16_t)));
        if (!segment.view_pages) return 0;
    }
    auto* pages=segment.view_pages+offset/page_bytes;
    const auto page_count=span/page_bytes;
    if (pages[0]==page_count) return segment.view+offset;
    for (std::size_t i=0;i<page_count;++i) {
        if (pages[i]) return 0;
    }
    if (!segment.view) {
        void* p=mmap(nullptr,segment_size,PROT_NONE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
        if (p==MAP_FAILED) return 0;
        (void)munlock(p,segment_size);
        segment.view=reinterpret_cast<Address>(p);
    }
    // MCL_FUTURE eagerly faults writable private mappings, creating COW copies
    // before a later munlock can help. Keep this new view inaccessible until
    // its inherited lock is removed, then permit normal demand-faulted COW.
    // A local immutable replica is shared by all readers on that node. The
    // private view still preserves per-process COW for native mutable fields.
    const int local=use==ViewUse::runtime_array
        ? animation_numa::replica(directory_fd,storage_prefix,id,segment.fd,offset,span,source_node) : -1;
    void* p=mmap(reinterpret_cast<void*>(segment.view+offset),span,PROT_NONE,
                  MAP_PRIVATE|MAP_FIXED,local>=0 ? local : segment.fd,
                  local>=0 ? 0 : static_cast<off_t>(offset));
    if (local>=0) close(local);
    if (p==MAP_FAILED) { segment.mapping_failed=true; return 0; }
    if (munlock(p,span)!=0 || mprotect(p,span,PROT_READ|PROT_WRITE)!=0) {
        // No caller has received this range. Retain ownership of its address
        // and stop further mappings in this segment, as for MAP_FIXED failure.
        segment.mapping_failed=true; return 0;
    }
    (void)madvise(p,span,MADV_DONTDUMP);
    pages[0]=static_cast<std::uint16_t>(page_count);
    for (std::size_t i=1;i<page_count;++i) pages[i]=continuation_page;
    return reinterpret_cast<Address>(p);
}
void* allocate_elements(std::size_t bytes) noexcept {
    auto* request=current_request;
    if (enabled_state.load(std::memory_order_acquire) && request && request->eligible
        && manager_role && request->capture_ok && !request->elements.pointer && bytes) {
        Lock lock;
        Block block{};
        if (initialize_storage() && allocate_block(bytes,block) && register_allocation(block.pointer)) {
            request->elements=block;
            return reinterpret_cast<void*>(block.pointer);
        }
        request->capture_ok=false;
    }
    return original_new_array(bytes);
}
void* allocate_build_block(std::size_t kind,std::size_t bytes) noexcept {
    auto* request=current_request;
    if (enabled_state.load(std::memory_order_acquire) && request && request->eligible
        && manager_role && request->build_capture_ok && bytes) {
        // These callbacks are installed at three distinct parser call sites,
        // never inferred from allocation size or a global new[] interception.
        if (request->build_blocks[kind].pointer) request->build_capture_ok=false;
        else {
            Lock lock;
            Block block{};
            if (initialize_storage() && allocate_block(bytes,block) && register_allocation(block.pointer)) {
                request->build_blocks[kind]=block;
                return reinterpret_cast<void*>(block.pointer);
            }
            request->build_capture_ok=false;
        }
    }
    return original_new_array(bytes);
}
void* allocate_build_frames(std::size_t bytes) noexcept { return allocate_build_block(0,bytes); }
void* allocate_build_derived(std::size_t bytes) noexcept { return allocate_build_block(1,bytes); }
void* allocate_build_opaque(std::size_t bytes) noexcept { return allocate_build_block(2,bytes); }

Address capture_name(void* hash,const char* name) noexcept {
    const Address result=original_hash_name(hash,name);
    auto* request=current_request;
    if (!request || !request->eligible || !manager_role || !request->capture_ok) return result;
    const auto length=name ? strnlen(name,65536):65536;
    if (length==65536 || request->names_size>segment_size-length-1) {
        request->capture_ok=false; return result;
    }
    const auto need=request->names_size+length+1;
    if (need>request->names_capacity) {
        const auto capacity=static_cast<std::size_t>(align_up(need,4096));
        auto* p=static_cast<char*>(std::realloc(request->names,capacity));
        if (!p) { request->capture_ok=false; return result; }
        request->names=p; request->names_capacity=capacity;
    }
    std::memcpy(request->names+request->names_size,name,length+1);
    request->names_size=need; ++request->name_count;
    return result;
}
bool empty_arrays(Address object) noexcept {
    return read_value<Address>(object+0x20)==0 && read_value<Address>(object+0x28)==0
        && read_value<Address>(object+0x30)==0 && read_value<Address>(object+0x48)==0;
}
bool pointer_index(Address pointer,Address base,std::uint64_t count,std::size_t stride,
                   std::uint64_t& index) noexcept {
    if (!pointer) { index=null_index; return true; }
    if (!base || pointer<base || pointer-base>count*stride || (pointer-base)%stride) return false;
    index=(pointer-base)/stride; return true;
}
bool valid_slice(std::uint64_t index,std::uint64_t count,std::uint64_t total) noexcept {
    return index==null_index ? count==0 : index<=total && count<=total-index;
}

struct Cached { const Entry* entry=nullptr; Address elements=0; };
bool entry_shape(const Entry& entry,std::uint64_t length) noexcept {
    if (entry.magic!=entry_magic || entry.version!=format_version || entry.total_size!=length
        || length>segment_size || entry.path_length==0 || entry.path_length>=PATH_MAX
        || entry.animation_count>segment_size/animation_record_size
        || entry.frame_count>segment_size/frame_record_size
        || entry.element_count>segment_size/element_record_size) return false;
    const auto animations=align_up(sizeof(Entry)+entry.path_length+1,8);
    const auto frames=animations+static_cast<std::uint64_t>(entry.animation_count)*animation_record_size;
    const auto names=frames+static_cast<std::uint64_t>(entry.frame_count)*frame_record_size;
    return entry.animation_offset==animations && entry.frame_offset==frames
        && entry.names_offset==names && names<=length
        && entry.element_bytes==static_cast<std::uint64_t>(entry.element_count)*element_record_size
        && entry.element_segment<max_segments && entry.element_offset%page_size()==0
        && entry.element_offset<=segment_size && entry.element_bytes<=segment_size-entry.element_offset;
}
bool same_key(const Entry& entry,const Request& request) noexcept {
    return entry.flags==request.flags && same_source(entry.source,request.source)
        && entry.path_length==std::strlen(request.source_path)
        && std::memcmp(reinterpret_cast<const char*>(&entry)+sizeof(Entry),
                       request.source_path,entry.path_length+1)==0;
}
IndexEntry* lookup_slot(const Request& request,Cached& cached) noexcept {
    const auto hash=key_for(request);
    for (std::uint32_t i=0;i<index_capacity;++i) {
        auto* slot=&index_entries[(hash+i)%index_capacity];
        const auto state=__atomic_load_n(&slot->state,__ATOMIC_ACQUIRE);
        if (state==0) return slot;
        if (state!=2 || slot->hash!=hash || slot->length<sizeof(Entry)) continue;
        const auto address=map_view(slot->segment,slot->offset,slot->length,ViewUse::restore_metadata);
        if (!address) continue;
        const auto& entry=*reinterpret_cast<const Entry*>(address);
        if (!entry_shape(entry,slot->length)) { ++invalid_count; continue; }
        if (!same_key(entry,request)) continue;
        // Metadata and element pages must be disjoint, including page padding.
        if (entry.element_bytes && slot->segment==entry.element_segment
            && slot->offset<entry.element_offset+align_up(entry.element_bytes,page_size())
            && entry.element_offset<slot->offset+align_up(slot->length,page_size())) {
            ++invalid_count; continue;
        }
        const Address elements=entry.element_bytes
            ? map_view(entry.element_segment,entry.element_offset,entry.element_bytes,ViewUse::runtime_array):0;
        if (entry.element_bytes && !elements) return nullptr;
        if (!register_allocation(elements)) return nullptr;
        cached={&entry,elements}; return slot;
    }
    return nullptr;
}
bool restore_anim(Request& request) noexcept {
    if (!empty_arrays(request.object)) return false;
    Cached cached{};
    { Lock lock; if (!initialize_storage()) return false; (void)lookup_slot(request,cached); }
    if (!cached.entry) return false;
    const Entry& entry=*cached.entry;
    const Address data=reinterpret_cast<Address>(&entry);
    // Validate every reference before allocating or changing the native object.
    std::uint64_t consumed_elements=0,consumed_frames=0;
    for (std::uint32_t i=0;i<entry.frame_count;++i) {
        const Address record=data+entry.frame_offset+static_cast<Address>(i)*frame_record_size;
        const auto index=read_value<std::uint64_t>(record+24);
        const auto count=read_value<std::uint32_t>(record+32);
        if (!valid_slice(index,count,entry.element_count)
            || (index!=null_index && index!=consumed_elements)) {
            ++invalid_count; return false;
        }
        consumed_elements+=count;
    }
    if (consumed_elements!=entry.element_count) { ++invalid_count; return false; }
    std::uint64_t name_cursor=entry.names_offset;
    for (std::uint32_t i=0;i<entry.animation_count;++i) {
        const Address record=data+entry.animation_offset+static_cast<Address>(i)*animation_record_size;
        const auto name=read_value<std::uint64_t>(record+48);
        const auto index=read_value<std::uint64_t>(record+8);
        const auto count=read_value<std::uint32_t>(record+56);
        if (!valid_slice(index,count,entry.frame_count)
            || (index!=null_index && index!=consumed_frames)
            || read_value<Address>(record)!=0 || read_value<Address>(record+32)!=0
            || name!=name_cursor || name>=entry.total_size) { ++invalid_count; return false; }
        const auto remaining=entry.total_size-name;
        const auto n=strnlen(reinterpret_cast<const char*>(data+name),remaining);
        if (n==remaining || n>=65536) { ++invalid_count; return false; }
        name_cursor+=n+1;
        consumed_frames+=count;
    }
    if (name_cursor!=entry.total_size || consumed_frames!=entry.frame_count) { ++invalid_count; return false; }
    auto* frame_block=entry.frame_count ? static_cast<unsigned char*>(
        original_new_array(8+static_cast<std::size_t>(entry.frame_count)*frame_record_size)):nullptr;
    auto* animations=entry.animation_count ? static_cast<unsigned char*>(
        original_new_array(static_cast<std::size_t>(entry.animation_count)*animation_record_size)):nullptr;
    if ((entry.frame_count && !frame_block) || (entry.animation_count && !animations)) {
        original_delete_array(frame_block); original_delete_array(animations);
        ++fallback_error_count; return false;
    }
    const Address frames=frame_block ? reinterpret_cast<Address>(frame_block+8):0;
    if (frame_block) {
        write_value<std::uint64_t>(reinterpret_cast<Address>(frame_block),entry.frame_count);
        std::memcpy(frame_block+8,reinterpret_cast<const void*>(data+entry.frame_offset),
                    static_cast<std::size_t>(entry.frame_count)*frame_record_size);
    }
    if (animations) std::memcpy(animations,reinterpret_cast<const void*>(data+entry.animation_offset),
                                static_cast<std::size_t>(entry.animation_count)*animation_record_size);
    for (std::uint32_t i=0;i<entry.frame_count;++i) {
        const Address record=frames+static_cast<Address>(i)*frame_record_size;
        const auto index=read_value<std::uint64_t>(record+24);
        write_value<Address>(record+24,index==null_index ? 0:cached.elements+index*element_record_size);
    }
    for (std::uint32_t i=0;i<entry.animation_count;++i) {
        const Address record=reinterpret_cast<Address>(animations)+static_cast<Address>(i)*animation_record_size;
        const auto index=read_value<std::uint64_t>(record+8),name=read_value<std::uint64_t>(record+48);
        const auto expected_hash=read_value<std::uint32_t>(record+40);
        original_hash_name(reinterpret_cast<void*>(record+40),reinterpret_cast<const char*>(data+name));
        if (read_value<std::uint32_t>(record+40)!=expected_hash) {
            original_delete_array(frame_block); original_delete_array(animations);
            ++invalid_count; return false;
        }
        write_value<Address>(record,request.object);
        write_value<Address>(record+8,index==null_index ? 0:frames+index*frame_record_size);
    }
    write_value<Address>(request.object+0x20,reinterpret_cast<Address>(animations));
    write_value<Address>(request.object+0x28,cached.elements);
    write_value<Address>(request.object+0x30,frames);
    write_value<std::uint32_t>(request.object+0x38,entry.animation_count);
    write_value<std::uint32_t>(request.object+0x3c,entry.frame_count);
    write_value<std::uint32_t>(request.object+0x40,entry.element_count);
    request.restored=true;
    ++hit_count; hit_bytes+=entry.element_bytes;
    return true;
}

bool publish_anim(Request& request) noexcept {
    if (!request.capture_ok || !request.elements.pointer) return false;
    const Address object=request.object;
    const auto ac=read_value<std::uint32_t>(object+0x38);
    const auto fc=read_value<std::uint32_t>(object+0x3c);
    const auto ec=read_value<std::uint32_t>(object+0x40);
    const Address animations=read_value<Address>(object+0x20);
    const Address frames=read_value<Address>(object+0x30);
    const Address elements=read_value<Address>(object+0x28);
    const auto eb=static_cast<std::uint64_t>(ec)*element_record_size;
    if (elements!=request.elements.pointer || eb!=request.elements.length
        || request.name_count!=ac || !ec
        || (ac && !animations) || (fc && (!frames || read_value<std::uint64_t>(frames-8)!=fc))) return false;
    // Native initializers contain process-local default hash-name pointers.
    // Successfully consumed elements overwrite both with zero. Reject tails
    // rather than publishing unconsumed defaults into another address space.
    for (std::uint32_t i=0;i<ec;++i) {
        const Address record=elements+static_cast<Address>(i)*element_record_size;
        if (read_value<Address>(record+8)!=0 || read_value<Address>(record+24)!=0) return false;
    }
    const std::size_t path_length=std::strlen(request.source_path);
    const auto ao=align_up(sizeof(Entry)+path_length+1,8);
    const auto fo=ao+static_cast<std::uint64_t>(ac)*animation_record_size;
    const auto no=fo+static_cast<std::uint64_t>(fc)*frame_record_size;
    const auto total=no+request.names_size;
    if (total>segment_size) return false;
    // Temporary metadata only; the large element array is never copied.
    auto* temporary=static_cast<unsigned char*>(std::calloc(1,static_cast<std::size_t>(total)));
    if (!temporary) return false;
    struct Free { void* pointer; ~Free() { std::free(pointer); } } cleanup{temporary};
    auto* entry=reinterpret_cast<Entry*>(temporary);
    entry->magic=entry_magic; entry->version=format_version; entry->flags=request.flags;
    entry->path_length=static_cast<std::uint32_t>(path_length); entry->source=request.source;
    entry->animation_count=ac; entry->frame_count=fc; entry->element_count=ec;
    entry->element_segment=request.elements.segment; entry->element_offset=request.elements.offset;
    entry->element_bytes=eb; entry->animation_offset=ao; entry->frame_offset=fo;
    entry->names_offset=no; entry->total_size=total;
    std::memcpy(temporary+sizeof(Entry),request.source_path,path_length+1);
    if (request.names_size) std::memcpy(temporary+no,request.names,request.names_size);
    std::uint64_t consumed_elements=0,consumed_frames=0;
    for (std::uint32_t i=0;i<fc;++i) {
        const Address source=frames+static_cast<Address>(i)*frame_record_size;
        const Address target=reinterpret_cast<Address>(temporary)+fo+static_cast<Address>(i)*frame_record_size;
        std::uint64_t index=0;
        const auto count=read_value<std::uint32_t>(source+32);
        if (!pointer_index(read_value<Address>(source+24),elements,ec,element_record_size,index)
            || !valid_slice(index,count,ec)
            || (index!=null_index && index!=consumed_elements)) return false;
        consumed_elements+=count;
        // Six bounds floats, a pointer slot and count; final 4 bytes are padding.
        std::memcpy(reinterpret_cast<void*>(target),reinterpret_cast<const void*>(source),36);
        write_value<std::uint64_t>(target+24,index);
    }
    if (consumed_elements!=ec) return false;
    std::uint64_t name_cursor=no;
    for (std::uint32_t i=0;i<ac;++i) {
        const Address source=animations+static_cast<Address>(i)*animation_record_size;
        const Address target=reinterpret_cast<Address>(temporary)+ao+static_cast<Address>(i)*animation_record_size;
        std::uint64_t index=0;
        if (read_value<Address>(source)!=object || read_value<Address>(source+32)!=0
            || !pointer_index(read_value<Address>(source+8),frames,fc,frame_record_size,index)
            || !valid_slice(index,read_value<std::uint32_t>(source+56),fc)
            || (index!=null_index && index!=consumed_frames)
            || name_cursor>=total) return false;
        consumed_frames+=read_value<std::uint32_t>(source+56);
        // Copy only fields written by the matched parser, not padding or
        // process-local name/owner/frame addresses.
        write_value<std::uint64_t>(target+8,index);
        write_value<std::uint32_t>(target+16,read_value<std::uint32_t>(source+16));
        write_value<std::uint32_t>(target+24,read_value<std::uint32_t>(source+24));
        write_value<std::uint32_t>(target+40,read_value<std::uint32_t>(source+40));
        write_value<std::uint64_t>(target+48,name_cursor);
        write_value<std::uint32_t>(target+56,read_value<std::uint32_t>(source+56));
        write_value<unsigned char>(target+60,read_value<unsigned char>(source+60));
        write_value<std::uint32_t>(target+64,read_value<std::uint32_t>(source+64));
        const auto n=strnlen(reinterpret_cast<const char*>(temporary+name_cursor),total-name_cursor);
        if (n==total-name_cursor) return false;
        name_cursor+=n+1;
    }
    if (name_cursor!=total || consumed_frames!=fc) return false;
    Lock lock;
    Cached existing{};
    auto* slot=lookup_slot(request,existing);
    if (!slot || existing.entry) return false;
    Block metadata{};
    if (!allocate_block(total,metadata)) return false;
    const Address local_elements=map_view(request.elements.segment,request.elements.offset,eb,ViewUse::runtime_array);
    if (!local_elements || !register_allocation(local_elements)) return false;
    std::memcpy(reinterpret_cast<void*>(metadata.pointer),temporary,static_cast<std::size_t>(total));
    // Only local owner/frame references move. Both aliases refer to the same
    // tmpfs pages; future game writes use COW, leaving published data unchanged.
    for (std::uint32_t i=0;i<fc;++i) {
        const Address target=frames+static_cast<Address>(i)*frame_record_size;
        const Address old=read_value<Address>(target+24);
        if (old) write_value<Address>(target+24,local_elements+(old-elements));
    }
    write_value<Address>(object+0x28,local_elements);
    slot->hash=key_for(request); slot->segment=metadata.segment;
    slot->offset=metadata.offset; slot->length=metadata.length;
    __atomic_store_n(&slot->state,2,__ATOMIC_RELEASE);
    ++exported_count; exported_bytes+=eb;
    return true;
}

struct BuildLive {
    Address object{},symbols{};
    std::uint32_t symbol_count{},counts[3]{};
    Address bases[3]{},data[3]{};
    std::uint64_t bytes[3]{};
};
bool collect_build(Address owner,BuildLive& live) noexcept {
    live.object=read_value<Address>(owner+0x48);
    if (!live.object || read_value<Address>(live.object)!=owner) return false;
    live.symbol_count=read_value<std::uint32_t>(live.object+0x88);
    live.symbols=read_value<Address>(live.object+0x58);
    if (live.symbol_count>segment_size/32 || (live.symbol_count && !live.symbols)) return false;
    for (std::size_t i=0;i<3;++i) {
        live.counts[i]=read_value<std::uint32_t>(live.object+build_counts[i]);
        live.data[i]=read_value<Address>(live.object+build_fields[i]);
        if (live.counts[i] && !live.data[i]) return false;
        live.bytes[i]=static_cast<std::uint64_t>(live.counts[i])*build_strides[i];
        live.bases[i]=live.data[i];
        if (i==0 && live.data[i]) {
            if (live.data[i]<8 || read_value<std::uint64_t>(live.data[i]-8)!=live.counts[i]) return false;
            live.bases[i]-=8; live.bytes[i]+=8;
        }
        if (live.bytes[i]>segment_size) return false;
    }
    std::uint64_t consumed=0;
    for (std::uint32_t i=0;i<live.symbol_count;++i) {
        const Address symbol=live.symbols+static_cast<Address>(i)*32;
        std::uint64_t index=0;
        const auto count=read_value<std::uint32_t>(symbol+24);
        if (!pointer_index(read_value<Address>(symbol+16),live.data[0],live.counts[0],52,index)
            || !valid_slice(index,count,live.counts[0])
            || (index!=null_index && index!=consumed)) return false;
        consumed+=count;
    }
    return consumed==live.counts[0];
}
bool source_unchanged(const Request& request) noexcept {
    Source after{}; char canonical[PATH_MAX]{};
    return source_for(request.source_path,after,canonical) && same_source(request.source,after)
        && std::strcmp(canonical,request.source_path)==0;
}
bool overlap(std::uint32_t a_segment,std::uint64_t a_offset,std::uint64_t a_size,
             std::uint32_t b_segment,std::uint64_t b_offset,std::uint64_t b_size) noexcept {
    return a_size && b_size && a_segment==b_segment
        && a_offset<b_offset+align_up(b_size,page_size())
        && b_offset<a_offset+align_up(a_size,page_size());
}
bool valid_build_entry(const IndexEntry& slot,const BuildEntry& entry) noexcept {
    if (entry.magic!=build_magic || entry.version!=format_version
        || (entry.stub_version!=4 && entry.stub_version!=6)
        || (entry.sections[2].length && entry.stub_version!=4)
        || entry.path_length==0 || entry.path_length>=PATH_MAX
        || entry.symbol_count>segment_size/32
        || entry.symbols_offset!=align_up(sizeof(BuildEntry)+entry.path_length+1,8)
        || entry.stub_offset!=entry.symbols_offset+sizeof(BuildSymbol)*entry.symbol_count
        || entry.stub_size<28 || entry.stub_size>segment_size
        || entry.total_size!=entry.stub_offset+entry.stub_size || entry.total_size>segment_size
        || entry.total_size!=slot.length) return false;
    for (std::size_t i=0;i<3;++i) {
        const auto& s=entry.sections[i];
        const auto body=static_cast<std::uint64_t>(s.count)*build_strides[i];
        if (!s.length) {
            if (s.count || s.segment || s.offset) return false;
            continue;
        }
        if (s.length!=body+(i==0 ? 8:0) || s.segment>=max_segments
            || s.offset%page_size()!=0 || s.offset>=segment_size || s.length>segment_size-s.offset
            || overlap(slot.segment,slot.offset,slot.length,s.segment,s.offset,s.length)) return false;
        for (std::size_t j=0;j<i;++j) {
            const auto& other=entry.sections[j];
            if (overlap(s.segment,s.offset,s.length,other.segment,other.offset,other.length)) return false;
        }
    }
    return true;
}
// Caller holds storage_mutex; returns either a free slot or the exact entry.
IndexEntry* lookup_build_slot(const Request& request,const BuildEntry*& found) noexcept {
    const auto hash=key_for(request)^build_domain;
    for (std::uint32_t i=0;i<index_capacity;++i) {
        auto* slot=&index_entries[(hash+i)%index_capacity];
        const auto state=__atomic_load_n(&slot->state,__ATOMIC_ACQUIRE);
        if (state==0) return slot;
        if (state!=2 || slot->hash!=hash || slot->length<sizeof(BuildEntry)
            || slot->length>segment_size) continue;
        const Address data=map_view(slot->segment,slot->offset,slot->length,ViewUse::restore_metadata);
        if (!data) continue;
        const auto& entry=*reinterpret_cast<const BuildEntry*>(data);
        if (!valid_build_entry(*slot,entry)) { ++invalid_count; continue; }
        if (entry.flags!=request.flags || !same_source(entry.source,request.source)
            || entry.path_length!=std::strlen(request.source_path)
            || std::memcmp(reinterpret_cast<const char*>(data+sizeof(BuildEntry)),
                           request.source_path,entry.path_length+1)!=0) continue;
        found=&entry; return slot;
    }
    return nullptr;
}
// The stub preserves native string/vector construction and all material/handle
// work, but carries zero geometry. The actual geometry comes from the snapshot.
// This is valid only for the checked nullrenderer submit function (returns -1
// without reading its inputs). Never use it with a real renderer's submission.
unsigned char* build_metadata(const Request& request,const BuildLive& live,BuildEntry& entry) noexcept {
    const Address first=read_value<Address>(live.object+0x28);
    const Address last=read_value<Address>(live.object+0x30);
    if (last<first || (last-first)%32 || last-first>segment_size || (!first && last)) return nullptr;
    const auto textures=(last-first)/32;
    std::uint64_t stub_size=28+(live.data[2] ? 4:0);
    for (std::uint64_t i=0;i<=textures;++i) {
        const Address string=i ? first+(i-1)*32:live.object+8;
        const auto length=read_value<std::uint64_t>(string+8);
        if (length>segment_size || (length && !read_value<Address>(string))) return nullptr;
        stub_size+=length+(i ? 4:0);
        if (stub_size>segment_size) return nullptr;
    }
    entry.symbols_offset=align_up(sizeof(BuildEntry)+entry.path_length+1,8);
    entry.stub_version=live.data[2] ? 4:6;
    entry.stub_offset=entry.symbols_offset+sizeof(BuildSymbol)*live.symbol_count;
    entry.stub_size=stub_size;
    entry.total_size=entry.stub_offset+stub_size;
    if (entry.total_size>segment_size) return nullptr;
    auto* memory=static_cast<unsigned char*>(std::calloc(1,static_cast<std::size_t>(entry.total_size)));
    if (!memory) return nullptr;
    std::memcpy(memory,&entry,sizeof(entry));
    std::memcpy(memory+sizeof(entry),request.source_path,entry.path_length+1);
    for (std::uint32_t i=0;i<live.symbol_count;++i) {
        const Address symbol=live.symbols+static_cast<Address>(i)*32;
        std::uint64_t index=0;
        // The matched parser sets the name reference to null. A later-resolved
        // name pointer cannot be serialized as a process-independent hash.
        if (read_value<Address>(symbol+8)!=0
            || !pointer_index(read_value<Address>(symbol+16),live.data[0],live.counts[0],52,index)) {
            std::free(memory); return nullptr;
        }
        const BuildSymbol record{read_value<std::uint32_t>(symbol),
                                 read_value<std::uint32_t>(symbol+24),index};
        std::memcpy(memory+entry.symbols_offset+i*sizeof(record),&record,sizeof(record));
    }
    auto* cursor=memory+entry.stub_offset;
    auto word=[&](std::uint32_t value) { std::memcpy(cursor,&value,4); cursor+=4; };
    std::memcpy(cursor,"BILD",4); cursor+=4;
    word(entry.stub_version); word(0); word(0); // version, symbols, frames
    for (std::uint64_t i=0;i<=textures;++i) {
        const Address string=i ? first+(i-1)*32:live.object+8;
        const auto length=read_value<std::uint64_t>(string+8);
        word(static_cast<std::uint32_t>(length));
        if (length) std::memcpy(cursor,reinterpret_cast<const void*>(read_value<Address>(string)),length);
        cursor+=length;
        if (i==0) word(static_cast<std::uint32_t>(textures));
    }
    word(0); // derived vertices
    if (live.data[2]) word(0); // old-format opaque vertices
    return memory;
}
bool valid_build_stub(const BuildEntry& entry) noexcept {
    const Address stub=reinterpret_cast<Address>(&entry)+entry.stub_offset;
    std::uint64_t cursor=16;
    if (std::memcmp(reinterpret_cast<const void*>(stub),"BILD",4)!=0
        || read_value<std::uint32_t>(stub+4)!=entry.stub_version
        || read_value<std::uint64_t>(stub+8)!=0) return false;
    auto string=[&]() {
        if (cursor+4>entry.stub_size) return false;
        const auto size=read_value<std::uint32_t>(stub+cursor); cursor+=4;
        if (size>entry.stub_size-cursor) return false;
        cursor+=size; return true;
    };
    if (!string() || cursor+4>entry.stub_size) return false;
    const auto textures=read_value<std::uint32_t>(stub+cursor); cursor+=4;
    if (textures>(entry.stub_size-cursor)/4) return false;
    for (std::uint32_t i=0;i<textures;++i) if (!string()) return false;
    const auto tail=entry.stub_version==4 ? 8U:4U;
    if (cursor+tail!=entry.stub_size || read_value<std::uint32_t>(stub+cursor)!=0) return false;
    return tail==4 || read_value<std::uint32_t>(stub+cursor+4)==0;
}
bool matches_build(const BuildEntry& entry,const BuildLive& live) noexcept {
    if (entry.symbol_count!=live.symbol_count) return false;
    for (std::size_t i=0;i<3;++i) {
        const auto& section=entry.sections[i];
        if (section.count!=live.counts[i] || section.length!=live.bytes[i]) return false;
    }
    return true;
}
bool map_build(const BuildEntry& entry,Address (&mapped)[3]) noexcept {
    for (std::size_t i=0;i<3;++i) {
        const auto& section=entry.sections[i];
        if (!section.length) continue;
        mapped[i]=map_view(section.segment,section.offset,section.length,ViewUse::runtime_array);
        if (!mapped[i] || !register_allocation(mapped[i])) return false;
        if (i==0 && read_value<std::uint64_t>(mapped[i])!=section.count) return false;
    }
    return true;
}
void commit_build(const BuildLive& live,const Address (&mapped)[3]) noexcept {
    if (mapped[0]) {
        for (std::uint32_t i=0;i<live.symbol_count;++i) {
            const Address field=live.symbols+static_cast<Address>(i)*32+16;
            const Address pointer=read_value<Address>(field);
            if (pointer) write_value<Address>(field,mapped[0]+8+(pointer-live.data[0]));
        }
    }
    for (std::size_t i=0;i<3;++i)
        if (mapped[i]) write_value<Address>(live.object+build_fields[i],mapped[i]+(i==0 ? 8:0));
    // No native pointers change before every mapping and symbol slice validates.
    // Frame delete[] takes the allocation header, not the data pointer.
    for (std::size_t i=0;i<3;++i)
        if (mapped[i] && mapped[i]!=live.bases[i])
            delete_if_snapshot_mapped(reinterpret_cast<void*>(live.bases[i]));
}
bool prepare_build_restore(Request& request) noexcept {
    if (request.build_stub_used || read_value<Address>(request.object+0x48)!=0) return false;
    const BuildEntry* entry=nullptr;
    {
        Lock lock;
        if (!initialize_storage()) return false;
        (void)lookup_build_slot(request,entry);
        if (!entry) return false;
        if (!valid_build_stub(*entry)) { ++invalid_count; return false; }
        if (!map_build(*entry,request.prepared_arrays)) { ++build_errors; return false; }
    }
    const Address records=reinterpret_cast<Address>(entry)+entry->symbols_offset;
    std::uint64_t consumed=0;
    for (std::uint32_t i=0;i<entry->symbol_count;++i) {
        const auto symbol=read_value<BuildSymbol>(records+i*sizeof(BuildSymbol));
        if (!valid_slice(symbol.frame_index,symbol.count,entry->sections[0].count)
            || (symbol.frame_index!=null_index && (symbol.frame_index!=consumed
                                                   || !request.prepared_arrays[0]))) {
            ++invalid_count; return false;
        }
        consumed+=symbol.count;
    }
    if (consumed!=entry->sections[0].count) { ++invalid_count; return false; }
    const auto size=static_cast<std::size_t>(entry->symbol_count)*32;
    const Address symbols=size ? reinterpret_cast<Address>(original_new_array(size)):0;
    if (size && !symbols) { ++build_errors; return false; }
    if (size) std::memset(reinterpret_cast<void*>(symbols),0,size);
    for (std::uint32_t i=0;i<entry->symbol_count;++i) {
        const auto symbol=read_value<BuildSymbol>(records+i*sizeof(BuildSymbol));
        const Address target=symbols+static_cast<Address>(i)*32;
        write_value<std::uint32_t>(target,symbol.hash);
        write_value<Address>(target+16,symbol.frame_index==null_index ? 0
            : request.prepared_arrays[0]+8+symbol.frame_index*52);
        write_value<std::uint32_t>(target+24,symbol.count);
    }
    request.prepared_build=entry;
    request.prepared_symbols=symbols;
    return true;
}
bool finish_build_restore(Request& request) noexcept {
    BuildLive live{};
    // Nothing is externally registered yet. An unexpected native result fails
    // this load; never publish an empty placeholder or repeat material effects.
    if (!collect_build(request.object,live) || live.symbol_count
        || live.counts[0] || live.counts[1] || live.counts[2]
        || read_value<std::uint64_t>(live.object+0x68)!=null_index) return false;
    const auto& entry=*request.prepared_build;
    commit_build(live,request.prepared_arrays);
    write_value<Address>(live.object+0x58,request.prepared_symbols);
    write_value<std::uint32_t>(live.object+0x88,entry.symbol_count);
    for (std::size_t i=0;i<3;++i)
        write_value<std::uint32_t>(live.object+build_counts[i],entry.sections[i].count);
    request.prepared_symbols=0; // Native build destructor now owns this array.
    original_delete_array(reinterpret_cast<void*>(live.symbols));
    ++build_hits; ++build_parse_skips;
    request.build_adopted=true;
    build_hit_bytes+=entry.sections[0].length+entry.sections[1].length+entry.sections[2].length;
    return true;
}
void share_build(Request& request) noexcept {
    BuildLive live{};
    if (!collect_build(request.object,live)) { ++build_errors; return; }
    if (!live.bytes[0] && !live.bytes[1] && !live.bytes[2]) return;
    Address mapped[3]{};
    bool published=false,hit=false;
    {
        Lock lock;
        if (!initialize_storage()) { ++build_misses; return; }
        const BuildEntry* cached=nullptr;
        auto* slot=lookup_build_slot(request,cached);
        if (cached) {
            if (!matches_build(*cached,live) || !map_build(*cached,mapped)) { ++build_errors; return; }
            hit=true;
        } else {
            ++build_misses;
            if (!manager_role) return;
            if (!slot || !request.build_capture_ok) { ++build_errors; return; }
            BuildEntry entry{};
            entry.magic=build_magic; entry.version=format_version; entry.flags=request.flags;
            entry.path_length=static_cast<std::uint32_t>(std::strlen(request.source_path));
            entry.source=request.source; entry.symbol_count=live.symbol_count;
            for (std::size_t i=0;i<3;++i) {
                if (!live.bytes[i]) continue; // Optional or zero-size native arrays remain local.
                const auto& block=request.build_blocks[i];
                if (!block.pointer || block.pointer!=live.bases[i] || block.length!=live.bytes[i]) {
                    ++build_errors; return;
                }
                entry.sections[i]={block.segment,live.counts[i],block.offset,block.length};
            }
            auto* temporary=build_metadata(request,live,entry);
            if (!temporary) { ++build_errors; return; }
            struct Free { void* pointer; ~Free() { std::free(pointer); } } cleanup{temporary};
            Block metadata{};
            if (!allocate_block(entry.total_size,metadata) || !map_build(entry,mapped)) {
                ++build_errors; return;
            }
            std::memcpy(reinterpret_cast<void*>(metadata.pointer),temporary,entry.total_size);
            slot->hash=key_for(request)^build_domain; slot->segment=metadata.segment;
            slot->offset=metadata.offset; slot->length=metadata.length;
            // Native LoadFile has returned; all construction writes are complete.
            // commit_build below only changes local symbols/pointers, never payload.
            __atomic_store_n(&slot->state,2,__ATOMIC_RELEASE);
            published=true;
        }
    }
    commit_build(live,mapped);
    request.build_adopted=true;
    const auto bytes=live.bytes[0]+live.bytes[1]+live.bytes[2];
    if (published) { ++build_exported; build_export_bytes+=bytes; }
    if (hit) { ++build_hits; build_hit_bytes+=bytes; }
}

std::uint32_t bind_loaded_source(void* resource) noexcept {
    const auto status=original_status(resource);
    auto* request=current_request;
    if (status!=3 || !request || !request->candidate || request->eligible) return status;
    const Address handle=reinterpret_cast<Address>(resource);
    // These fields are guarded by complete resource selector/initializer and
    // LocalFileSystem::Load shapes. Use the selected backend, never reconstruct
    // a workshop root or infer the source from the logical request's spelling.
    const Address backend=read_value<Address>(handle+0x160);
    if (!backend) return status;
    const Address table=read_value<Address>(backend);
    const bool readable_table=table>=source_image.base
        && dst::mapped(source_image,table-source_image.base,0x30,PF_R);
    if (!readable_table) return status;
    const Address load=read_value<Address>(table+0x28);
    // The mod-aware subclass tries LocalFileSystem::Load, then renames the
    // resource and retries it with the same backend. Its final name is retained.
    if (load!=local_load_address && load!=redirected_load_address) return status;
    const Address prefix=read_value<Address>(backend+0x120);
    const auto prefix_length=read_value<std::uint64_t>(backend+0x128);
    const auto* name=reinterpret_cast<const char*>(handle+0x0c);
    const auto name_length=strnlen(name,256);
    if (prefix_length>=PATH_MAX || name_length==256 || !name_length
        || prefix_length+name_length>=PATH_MAX || (prefix_length && !prefix)) return status;
    char path[PATH_MAX]{};
    if (prefix_length) {
        if (std::memchr(reinterpret_cast<const void*>(prefix),0,prefix_length)) return status;
        std::memcpy(path,reinterpret_cast<const void*>(prefix),prefix_length);
    }
    std::memcpy(path+prefix_length,name,name_length+1);
    if (!source_for(path,request->source,request->source_path)) return status;
    // The animation loader requests binary mode. Bind only a complete disk
    // resource, not text preprocessing, a partial read or a packed member.
    if (read_value<std::uint32_t>(handle+0x120)!=0
        || request->source.size!=read_value<std::uint32_t>(handle+0x128)
        || request->source.size!=read_value<std::uint32_t>(handle+0x12c)
        || (request->source.size && !read_value<Address>(handle+0x130))) return status;
    request->eligible=true;
    if (manager_role) {
        Lock lock;
        const BuildEntry* cached=nullptr;
        if (initialize_storage()) {
            auto* slot=lookup_build_slot(*request,cached);
            if (cached || !slot) request->build_capture_ok=false;
        }
    }
    return status;
}

std::uint32_t extract_anim(void* archive,const char* member,animation_cache::Buffer* output) noexcept {
    auto* request=current_request;
    if (enabled_state.load(std::memory_order_acquire) && request && request->eligible
        && member && std::strcmp(member,"anim.bin")==0) {
        if (restore_anim(*request)) {
            // The matched loader treats "member absent" as skip-anim, then
            // continues into the build extraction hook and resource cleanup.
            output->end=output->begin;
            return 0;
        }
        ++miss_count;
    }
    if (enabled_state.load(std::memory_order_acquire) && request && request->eligible
        && member && std::strcmp(member,"build.bin")==0 && prepare_build_restore(*request)) {
        const auto& entry=*request->prepared_build;
        // Use the game's buffer allocator. The normal loader/extractor owns and
        // may reuse this buffer for materials; it must never point into a map.
        output->end=output->begin;
        original_grow(output,static_cast<std::size_t>(entry.stub_size));
        std::memcpy(output->begin,reinterpret_cast<const unsigned char*>(&entry)+entry.stub_offset,
                    static_cast<std::size_t>(entry.stub_size));
        request->build_stub_used=true;
        request->build_capture_ok=false; // Zero-size placeholder arrays stay local.
        return 1;
    }
    return previous_extract(archive,member,output);
}
std::uint64_t load_with_snapshot(void* object,void* first,void* second,const char* path,
                                 unsigned char flag_a,unsigned char flag_b) noexcept {
    Request request{};
    request.previous=current_request; request.object=reinterpret_cast<Address>(object);
    request.flags=static_cast<std::uint32_t>(flag_a)|(static_cast<std::uint32_t>(flag_b)<<8);
    request.candidate=enabled_state.load(std::memory_order_acquire) && owner_pid==getpid()
        && empty_arrays(request.object);
    animation_cache::begin_snapshot_publication(request.publication,request.candidate);
    // Bind after native resource resolution/readiness and before either parser
    // allocates. Merely stat'ing the logical path misses UGC redirects and can
    // identify the wrong file when another backend actually supplied the bytes.
    current_request=&request;
    auto result=original_load(object,first,second,path,flag_a,flag_b);
    if (result && request.build_stub_used) {
        if (!finish_build_restore(request)) { ++build_errors; result=0; }
    }
    const bool native_build=result && request.eligible && !request.build_stub_used
        && read_value<Address>(request.object+0x48)!=0;
    const bool export_anim=result && request.eligible && manager_role && !request.restored && request.elements.pointer;
    // Both members came from the same bound resource. Recheck its identity once
    // after native parsing, before sharing a native build or publishing an animation.
    const bool source_valid=(native_build || export_anim) && source_unchanged(request);
    if (native_build) {
        ++native_build_count;
        if (source_valid) share_build(request);
        else ++build_errors;
    }
    if (request.prepared_symbols) original_delete_array(reinterpret_cast<void*>(request.prepared_symbols));
    bool anim_adopted=request.restored;
    if (export_anim) {
        anim_adopted=source_valid && publish_anim(request);
        if (!anim_adopted) ++fallback_error_count;
    }
    // Keep raw decompression for failed loads regardless of any inner state,
    // otherwise only retain members whose snapshot path did not take over.
    animation_cache::finish_snapshot_publication(request.publication,
        result==0 || !anim_adopted,result==0 || !request.build_adopted);
    current_request=request.previous;
    return result;
}
unsigned char* relay_page(Address site,std::size_t page) noexcept
{
    constexpr Address step=16*1024*1024;
    const Address aligned=site-site%page;
    for (Address i=1;i<=64;++i) {
        for (unsigned int direction=0;direction<2;++direction) {
            const Address distance=i*step;
            if ((!direction && aligned>std::numeric_limits<Address>::max()-distance)
                || (direction && aligned<distance+page)) continue;
            Address hint=direction ? aligned-distance : aligned+distance;
            hint-=hint%page;
            auto* memory=static_cast<unsigned char*>(
                mmap(reinterpret_cast<void*>(hint),page,PROT_READ|PROT_WRITE,
                     MAP_PRIVATE|MAP_ANONYMOUS,-1,0));
            if (memory==MAP_FAILED) continue;
            const auto target=reinterpret_cast<Address>(memory);
            const auto delta=static_cast<std::int64_t>(target)-
                static_cast<std::int64_t>(site+5);
            if (delta>=std::numeric_limits<std::int32_t>::min()
                && delta<=std::numeric_limits<std::int32_t>::max()) return memory;
            munmap(memory,page);
        }
    }
    return nullptr;
}

bool call_target(Address site,Address& target) noexcept
{
    if (read_value<unsigned char>(site)!=0xe8) return false;
    const auto delta=read_value<std::int32_t>(site+1);
    target=static_cast<Address>(static_cast<std::intmax_t>(site+5)+delta);
    return true;
}

bool locate_destructor(const dst::Image& image,Address& result) noexcept
{
    const auto found=dst::locator::unique(
        image,dst::locator::prepare(snapshot_profile::destructor_bytes));
    if (!found) return false;
    Address target=0;
    if (!call_target(found+0x54,target) || target<image.base
        || !dst::mapped(image,target-image.base,4,PF_R|PF_X,PF_W)
        || read_value<std::uint32_t>(target)!=0xfa1e0ff3U) return false;
    original_delete_array=reinterpret_cast<DeleteArray>(target);
    result=found;
    return true;
}

bool locate_factory_call(const dst::Image& image,Address load_file,Address& result) noexcept
{
    const auto found=dst::locator::unique(
        image,dst::locator::prepare(snapshot_profile::factory_call),
        [load_file](Address site) {
            Address target=0;
            return call_target(site,target) && target==load_file;
        });
    if (!found) return false;
    result=found;
    return true;
}


bool locate_build_destructor(const dst::Image& image,Address destructor,Address load_file,
                             Address& build) noexcept {
    Address linked=0;
    if (!call_target(destructor+0x65,build) || !call_target(load_file+0x19a,linked)
        || linked!=build || build<image.base || !dst::mapped(image,build-image.base,0x6f,PF_R|PF_X,PF_W))
        return false;
    // Complete field-selection/array-cookie traversal through the three target
    // releases. Only the four delete[] rel32 displacements are wildcarded.
    constexpr unsigned char shape[]={
        0xf3,0x0f,0x1e,0xfa,0x41,0x54,0x55,0x53,0x48,0x89,0xfb,0x48,0x8b,0x7f,0x58,0x48,
        0x85,0xff,0x74,0x05,0xe8,0,0,0,0,0x48,0x8b,0x43,0x60,0x48,0x85,0xc0,
        0x74,0x31,0x48,0x8b,0x50,0xf8,0x48,0x8d,0x0c,0x52,0x48,0x8d,0x14,0x8a,0x48,0x8d,
        0x3c,0x90,0x48,0x39,0xf8,0x74,0x13,0x66,0x0f,0x1f,0x84,0x00,0x00,0x00,0x00,0x00,
        0x48,0x83,0xef,0x34,0x48,0x39,0x7b,0x60,0x75,0xf6,0x48,0x83,0xef,0x08,0xe8,0,
        0,0,0,0x48,0x8b,0x7b,0x70,0x48,0x85,0xff,0x74,0x05,0xe8,0,0,0,
        0,0x48,0x8b,0x7b,0x78,0x48,0x85,0xff,0x74,0x05,0xe8,0,0,0,0
    };
    constexpr std::size_t calls[]={0x14,0x4e,0x5c,0x6a};
    static_assert(sizeof(shape)==0x6f);
    for (std::size_t i=0;i<sizeof(shape);++i) {
        bool displacement=false;
        for (auto call:calls) if (i>call && i<call+5) displacement=true;
        if (!displacement && read_value<unsigned char>(build+i)!=shape[i]) return false;
    }
    for (auto offset:calls)
        if (!call_target(build+offset,linked) || linked!=reinterpret_cast<Address>(original_delete_array))
            return false;
    return true;
}

bool match_source_profile(const dst::Image& image,Address address,
                          const animation_source_profile::Pattern& pattern) noexcept {
    const auto& shape=dst::locator::prepare(pattern.bytes,pattern.size);
    if (!dst::locator::matches(image,address,shape)) return false;
    for (std::size_t i=0;i<pattern.ref_count;++i) {
        const auto& ref=pattern.refs[i];
        Address target=0;
        if (!dst::locator::reference(image,address,shape,{ref.displacement,ref.next,4,-1,
            static_cast<ElfW(Word)>(ref.executable ? PF_R|PF_X:PF_R),
            static_cast<ElfW(Word)>(ref.executable ? PF_W:0),1},target)) return false;
    }
    return true;
}
bool locate_source_layout(const dst::Image& image,Address load_file) noexcept {
    namespace profile=animation_source_profile;
    Address open=0,select=0,initialize=0;
    if (!call_target(load_file+0x84,open) || !match_source_profile(image,open,profile::resource_open)
        || !call_target(open+0x40,select) || !match_source_profile(image,select,profile::resource_select)
        || !call_target(select+0x10c,initialize)
        || !match_source_profile(image,initialize,profile::resource_init)) return false;
    auto find_unique=[&](const profile::Pattern& pattern,Address required_load) -> Address {
        return dst::locator::unique(image,dst::locator::prepare(pattern.bytes,pattern.size),[&](Address candidate) {
            Address first=0,retry=0;
            return match_source_profile(image,candidate,pattern)
                && (!required_load || (call_target(candidate+0x2e,first) && first==required_load
                    && call_target(candidate+0x151,retry) && retry==required_load));
        });
    };
    local_load_address=find_unique(profile::local_load,0);
    if (!local_load_address) return false;
    redirected_load_address=find_unique(profile::redirected_load,local_load_address);
    Address first_load=0,retry_load=0,rename=0;
    return local_load_address && redirected_load_address
        && call_target(redirected_load_address+0x2e,first_load) && first_load==local_load_address
        && call_target(redirected_load_address+0x151,retry_load) && retry_load==local_load_address
        && call_target(redirected_load_address+0x146,rename)
        && match_source_profile(image,rename,profile::resource_rename);
}

bool install_hooks(const dst::Image& image,Address load_file) noexcept {
    Address destructor=0,factory=0,allocate=0,hash_name=0,extract=0,build_extract=0;
    Address submit=0,convert=0,converted_submit=0,status=0;
    constexpr unsigned char null_submit[]={0xf3,0x0f,0x1e,0xfa,0xb8,0xff,0xff,0xff,0xff,0xc3};
    if (!locate_destructor(image,destructor) || !locate_factory_call(image,load_file,factory)
        || !locate_source_layout(image,load_file) || !call_target(load_file+0x8f,status)
        || !call_target(load_file+0x57d,allocate) || !call_target(load_file+0x728,hash_name)
        || !call_target(load_file+0x15f,extract)
        || !call_target(load_file+0x17f,build_extract) || build_extract!=extract
        || !call_target(load_file+0x277c,submit) || submit<image.base
        || !dst::mapped(image,submit-image.base,sizeof(null_submit),PF_R|PF_X,PF_W)
        || std::memcmp(reinterpret_cast<const void*>(submit),null_submit,sizeof(null_submit))!=0
        || !call_target(load_file+0x18f6,convert) || convert<image.base
        || !dst::mapped(image,convert-image.base,0xc4,PF_R|PF_X,PF_W)
        || !call_target(convert+0xbf,converted_submit) || converted_submit!=submit
        || read_value<std::uint32_t>(allocate)!=0xfa1e0ff3U
        || read_value<std::uint32_t>(hash_name)!=0xfa1e0ff3U
        || read_value<std::uint32_t>(extract)!=0xfa1e0ff3U) return false;
    original_load=reinterpret_cast<LoadFunction>(load_file);
    original_new_array=reinterpret_cast<AllocateArray>(allocate);
    original_hash_name=reinterpret_cast<HashName>(hash_name);
    previous_extract=reinterpret_cast<Extract>(extract);
    original_status=reinterpret_cast<ResourceStatus>(status);
    Address build_destructor=0;
    if (!locate_build_destructor(image,destructor,load_file,build_destructor)) return false;
    // load_file was checked against the complete profile by our caller before
    // installing the decompression hooks. Chain its current extract relay.
    const Address sites[]={destructor+0x54,load_file+0x534,load_file+0x1bdf,
                           load_file+0x57d,load_file+0x728,load_file+0x15f,factory,
                           load_file+0xbd1,load_file+0x193d,load_file+0x2792,
                           build_destructor+0x4e,build_destructor+0x5c,build_destructor+0x6a,
                           load_file+0x17f,load_file+0x8f};
    const Address expected[]={reinterpret_cast<Address>(original_delete_array),
        reinterpret_cast<Address>(original_delete_array),reinterpret_cast<Address>(original_delete_array),
        allocate,hash_name,extract,load_file,allocate,allocate,allocate,
        reinterpret_cast<Address>(original_delete_array),reinterpret_cast<Address>(original_delete_array),
        reinterpret_cast<Address>(original_delete_array),extract,status};
    const Address callbacks[]={reinterpret_cast<Address>(&delete_if_snapshot_mapped),
        reinterpret_cast<Address>(&delete_if_snapshot_mapped),reinterpret_cast<Address>(&delete_if_snapshot_mapped),
        reinterpret_cast<Address>(&allocate_elements),reinterpret_cast<Address>(&capture_name),
        reinterpret_cast<Address>(&extract_anim),reinterpret_cast<Address>(&load_with_snapshot),
        reinterpret_cast<Address>(&allocate_build_frames),reinterpret_cast<Address>(&allocate_build_derived),
        reinterpret_cast<Address>(&allocate_build_opaque),reinterpret_cast<Address>(&delete_if_snapshot_mapped),
        reinterpret_cast<Address>(&delete_if_snapshot_mapped),reinterpret_cast<Address>(&delete_if_snapshot_mapped),
        reinterpret_cast<Address>(&extract_anim),reinterpret_cast<Address>(&bind_loaded_source)};
    constexpr std::size_t count=sizeof(sites)/sizeof(sites[0]),stride=448;
    static_assert(sizeof(sites)==sizeof(expected) && sizeof(sites)==sizeof(callbacks));
    const auto page=page_size();
    const auto relay_bytes=static_cast<std::size_t>(align_up(count*stride,page));
    auto* relays=relay_page(load_file,relay_bytes);
    if (!relays) return false;
    unsigned char patches[count][5]{},original[count][5]{};
    Address pages[count*2]{}; std::size_t page_count=0;
    for (std::size_t i=0;i<count;++i) {
        Address target=0;
        const Address relay=reinterpret_cast<Address>(relays)+i*stride;
        const auto delta=static_cast<std::int64_t>(relay)-static_cast<std::int64_t>(sites[i]+5);
        if (sites[i]<image.base || !dst::mapped(image,sites[i]-image.base,5,PF_R|PF_X,PF_W)
            || !call_target(sites[i],target) || target!=expected[i]
            || delta<std::numeric_limits<std::int32_t>::min() || delta>std::numeric_limits<std::int32_t>::max()
            || native_patch::preserving_relay(relays+i*stride,callbacks[i])>stride) {
            munmap(relays,relay_bytes); return false;
        }
        std::memcpy(original[i],reinterpret_cast<const void*>(sites[i]),5);
        patches[i][0]=0xe8;
        const auto relative=static_cast<std::int32_t>(delta);
        std::memcpy(patches[i]+1,&relative,4);
        const Address candidates[]={sites[i]-sites[i]%page,(sites[i]+4)-(sites[i]+4)%page};
        for (Address candidate:candidates) {
            bool seen=false;
            for (std::size_t j=0;j<page_count;++j) if (pages[j]==candidate) seen=true;
            if (!seen) pages[page_count++]=candidate;
        }
    }
    __builtin___clear_cache(reinterpret_cast<char*>(relays),reinterpret_cast<char*>(relays+count*stride));
    if (mprotect(relays,relay_bytes,PROT_READ|PROT_EXEC)!=0) { munmap(relays,relay_bytes); return false; }
    auto restore_pages=[&](std::size_t n) {
        for (std::size_t i=0;i<n;++i)
            if (mprotect(reinterpret_cast<void*>(pages[i]),page,PROT_READ|PROT_EXEC)!=0)
                _exit(EXIT_FAILURE);
    };
    for (std::size_t i=0;i<page_count;++i) {
        if (mprotect(reinterpret_cast<void*>(pages[i]),page,PROT_READ|PROT_WRITE|PROT_EXEC)!=0) {
            restore_pages(i); munmap(relays,relay_bytes); return false;
        }
    }
    for (std::size_t i=0;i<count;++i) {
        if (std::memcmp(original[i],reinterpret_cast<const void*>(sites[i]),5)!=0) {
            restore_pages(page_count); munmap(relays,relay_bytes); return false;
        }
    }
    // No failure points remain between the first and last call-site update.
    for (std::size_t i=0;i<count;++i) {
        std::memcpy(reinterpret_cast<void*>(sites[i]),patches[i],5);
        __builtin___clear_cache(reinterpret_cast<char*>(sites[i]),reinterpret_cast<char*>(sites[i]+5));
    }
    restore_pages(page_count);
    return true;
}
} // namespace

bool active_load() noexcept {
    return current_request && current_request->eligible && owner_pid==getpid();
}
bool decompression_key(unsigned char (&key)[32]) noexcept {
    if (!active_load()) return false;
    unsigned char generation[16]{};
    if (!cache_coordinator::snapshot_generation(generation)) return false;
    const auto& request=*current_request;
    const auto& source=request.source;
    file_metadata_key::Key identity;
    constexpr char domain[]="animation-direct-decompression-v1";
    identity.field(domain,sizeof(domain)-1);
    identity.field(generation,sizeof(generation));
    identity.number(loader_rva);
    identity.field(request.source_path,std::strlen(request.source_path));
    identity.number(request.flags);
    identity.number(source.device); identity.number(source.inode); identity.number(source.size);
    identity.number(static_cast<std::uint64_t>(source.mtime_sec));
    identity.number(static_cast<std::uint64_t>(source.mtime_nsec));
    identity.number(static_cast<std::uint64_t>(source.ctime_sec));
    identity.number(static_cast<std::uint64_t>(source.ctime_nsec));
    identity.finish(key);
    return true;
}
bool install(const dst::Image& image,const Config& config,std::uintptr_t load_file,
             std::uintptr_t grow_buffer) noexcept {
    if (!config.animation_parsed_snapshot) return false;
    if (!cache_coordinator::enabled() || load_file<image.base) return false;
    owner_pid=getpid(); manager_role=cache_coordinator::is_manager(); loader_rva=load_file-image.base;
    source_image=image;
    if (grow_buffer<image.base || !dst::mapped(image,grow_buffer-image.base,4,PF_R|PF_X,PF_W)) return false;
    original_grow=reinterpret_cast<GrowBuffer>(grow_buffer);
    if (!install_hooks(image,load_file)) {
        std::fprintf(stderr,"[fl_server_patch] animation-direct-v6 skipped: complete hook transaction unavailable\n");
        return false;
    }
    animation_numa::configure(config.animation_numa_replicas);
    enabled_state.store(true,std::memory_order_release);
    fl_server_patch::log_install("[fl_server_patch] installed animation-direct-v6: role=%s "
        "resolved-local-source, direct-element/build-allocation, no-content-digest, "
        "build-snapshot-restore/native-materials\n",manager_role ? "manager":"reader");
    return true;
}
__attribute__((destructor)) static void report_totals() {
    if (!enabled_state.load(std::memory_order_acquire)) return;
    animation_numa::report();
    FL_PATCH_DEBUG_LOG(stderr,"[fl_server_patch] animation-direct-v6 totals: role=%s hits=%llu "
        "hit_bytes=%llu misses=%llu exported=%llu export_bytes=%llu invalid=%llu errors=%llu "
        "native_builds=%llu\n",manager_role ? "manager":"reader",hit_count.load(),hit_bytes.load(),
        miss_count.load(),exported_count.load(),exported_bytes.load(),invalid_count.load(),fallback_error_count.load(),
        native_build_count.load());
    FL_PATCH_DEBUG_LOG(stderr,"[fl_server_patch] animation-direct-v6 build totals: hits=%llu "
        "hit_bytes=%llu exported=%llu export_bytes=%llu misses=%llu errors=%llu parse_skips=%llu parser=snapshot-or-native\n",
        build_hits.load(),build_hit_bytes.load(),build_exported.load(),build_export_bytes.load(),
        build_misses.load(),build_errors.load(),build_parse_skips.load());
}
} // namespace fl_server_patch::animation_snapshot
