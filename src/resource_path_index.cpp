#include "diagnostics.hpp"
#include "resource_path_index.hpp"
#include "cache_coordinator.hpp"
#include "shared_cache_storage.hpp"
#include "animation_cache_sha256.hpp"

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace fl_server_patch::resource_path_index {
namespace {
using U64=std::uint64_t;
constexpr char magic[8]={'F','L','P','A','T','H',2,0};
// All offsets in a slot refer to the string pool, not process-local pointers.
struct Slot { U64 hash, key, key_size, value, value_size; };
struct Header {
    char magic[8];
    U64 total, capacity, count, context_size, pool_size;
};
static_assert(sizeof(Header)==48 && sizeof(Slot)==40);
constexpr std::size_t max_probe=64; // Collision work bound, not cache size quota.
struct Session {
    pid_t pid=0;
    bool writer=false, failed=false, local=false;
    char token[48]{}, filename[160]{};
    char* context=nullptr;
    std::size_t context_size=0;
    Slot* slots=nullptr;
    char* pool=nullptr;
    std::size_t capacity=0, count=0, pool_size=0, pool_capacity=0;
    void* mapping=nullptr;
    std::size_t mapping_size=0;
    U64 hits=0, misses=0, probes=0, longest_probe=0, conflicts=0;
} current;
U64 sequence=0;

bool add(std::size_t a,std::size_t b,std::size_t& result)
{
    if (b>std::numeric_limits<std::size_t>::max()-a) return false;
    result=a+b; return true;
}
bool layout(std::size_t context,std::size_t capacity,std::size_t pool,
            std::size_t& slots_offset,std::size_t& pool_offset,std::size_t& total)
{
    std::size_t end;
    if (!add(sizeof(Header),context,end) || !add(end,7,end)
        || capacity>std::numeric_limits<std::size_t>::max()/sizeof(Slot)) return false;
    slots_offset=end&~std::size_t(7);
    return add(slots_offset,capacity*sizeof(Slot),pool_offset) && add(pool_offset,pool,total)
        && total<=static_cast<U64>(std::numeric_limits<off_t>::max());
}
U64 hash(View key)
{
    U64 value=14695981039346656037ULL;
    for (std::size_t i=0;i<key.size;++i) { value^=static_cast<unsigned char>(key.data[i]); value*=1099511628211ULL; }
    value^=value>>33; value*=0xff51afd7ed558ccdULL;
    value^=value>>33; value*=0xc4ceb9fe1a85ec53ULL;
    return value^(value>>33);
}
bool token_matches(View token)
{
    return current.pid==getpid() && current.token[0] && token.data
        && token.size==std::strlen(current.token) && !std::memcmp(token.data,current.token,token.size);
}
bool range(U64 offset,U64 length,std::size_t size) { return offset<=size && length<=size-offset; }
Slot* find(Slot* slots,std::size_t capacity,const char* pool,View key,U64 h,std::size_t& probes)
{
    if (!slots || !capacity) return nullptr;
    auto index=static_cast<std::size_t>(h)&(capacity-1);
    probes=0;
    while (probes<max_probe && probes<capacity) {
        ++probes;
        auto& slot=slots[index];
        if (!slot.key_size || (slot.hash==h && slot.key_size==key.size
            && !std::memcmp(pool+slot.key,key.data,key.size))) return &slot;
        index=(index+1)&(capacity-1);
    }
    return nullptr;
}
bool grow()
{
    const auto capacity=current.capacity ? current.capacity*2 : 256;
    if (capacity<current.capacity || capacity>std::numeric_limits<std::size_t>::max()/sizeof(Slot)) return false;
    auto* slots=static_cast<Slot*>(std::calloc(capacity,sizeof(Slot)));
    if (!slots) return false;
    for (std::size_t i=0;i<current.capacity;++i) {
        const auto& previous=current.slots[i];
        if (!previous.key_size) continue;
        std::size_t probes=0;
        auto* target=find(slots,capacity,current.pool,{current.pool+previous.key,static_cast<std::size_t>(previous.key_size)},previous.hash,probes);
        if (!target) { std::free(slots); return false; }
        *target=previous;
    }
    std::free(current.slots); current.slots=slots; current.capacity=capacity;
    return true;
}
bool reserve_pool(std::size_t required)
{
    if (required<=current.pool_capacity) return true;
    auto capacity=current.pool_capacity ? current.pool_capacity : 4096;
    while (capacity<required) {
        if (capacity>std::numeric_limits<std::size_t>::max()/2) { capacity=required; break; }
        capacity*=2;
    }
    void* grown=std::realloc(current.pool,capacity);
    if (!grown) return false;
    current.pool=static_cast<char*>(grown); current.pool_capacity=capacity; return true;
}
bool write_all(int fd,const void* bytes,std::size_t length)
{
    const auto* data=static_cast<const char*>(bytes);
    while (length) {
        // Bound individual syscalls; publication preallocates the whole index
        // under the shared tmpfs budget before any of these writes.
        const auto request=length>1024*1024 ? 1024*1024 : length;
        const auto result=write(fd,data,request);
        if (result<0 && errno==EINTR) continue;
        if (result<=0) return false;
        data+=result; length-=static_cast<std::size_t>(result);
    }
    return true;
}
bool publish()
{
    if (current.local || !current.writer || !cache_coordinator::is_manager() || current.failed || !current.count) return false;
    std::size_t slots_offset,pool_offset,total;
    if (!layout(current.context_size,current.capacity,current.pool_size,slots_offset,pool_offset,total)) return false;
    Header header{}; std::memcpy(header.magic,magic,sizeof(magic));
    header.total=total; header.capacity=current.capacity; header.count=current.count;
    header.context_size=current.context_size; header.pool_size=current.pool_size;
    char pending[96];
    std::snprintf(pending,sizeof(pending),".paths-pending-%ld-%llu",static_cast<long>(getpid()),static_cast<unsigned long long>(sequence));
    const int dir=cache_coordinator::snapshot_directory();
    if (dir<0) return false;
    const int fd=openat(dir,pending,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW,0600);
    if (fd<0) return false;
    const char padding[8]{};
    bool ok=shared_cache_storage::preallocate(fd,0,total)
        && write_all(fd,&header,sizeof(header)) && write_all(fd,current.context,current.context_size)
        && write_all(fd,padding,slots_offset-sizeof(header)-current.context_size)
        && write_all(fd,current.slots,current.capacity*sizeof(Slot)) && write_all(fd,current.pool,current.pool_size)
        && fchmod(fd,0400)==0;
    if (close(fd)!=0) ok=false;
    if (ok && cache_coordinator::is_manager() && renameat(dir,pending,dir,current.filename)==0) return true;
    (void)unlinkat(dir,pending,0); return false;
}
bool map_snapshot()
{
    const int dir=cache_coordinator::snapshot_directory();
    if (dir<0) return false;
    const int fd=openat(dir,current.filename,O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);
    if (fd<0) return false;
    struct stat st{};
    Header h{};
    bool ok=fstat(fd,&st)==0 && S_ISREG(st.st_mode) && st.st_uid==geteuid()
        && (st.st_mode&0222)==0 && (st.st_mode&0077)==0 && st.st_nlink<=1 && st.st_size>=static_cast<off_t>(sizeof(h))
        && pread(fd,&h,sizeof(h),0)==sizeof(h) && !std::memcmp(h.magic,magic,sizeof(magic))
        && h.total==static_cast<U64>(st.st_size) && h.context_size==current.context_size
        && h.capacity>=256 && !(h.capacity&(h.capacity-1)) && h.count<=h.capacity/2;
    std::size_t slots_offset=0,pool_offset=0,total=0;
    ok=ok && layout(h.context_size,h.capacity,h.pool_size,slots_offset,pool_offset,total) && total==h.total;
    void* mapped=ok ? mmap(nullptr,total,PROT_READ,MAP_SHARED,fd,0) : MAP_FAILED;
    close(fd);
    if (mapped==MAP_FAILED) return false;
    auto* bytes=static_cast<char*>(mapped);
    auto* slots=reinterpret_cast<Slot*>(bytes+slots_offset);
    char* pool=bytes+pool_offset;
    // Trust the manager's published payload; compare only the lookup context.
    ok=!std::memcmp(bytes+sizeof(h),current.context,current.context_size);
    std::size_t count=0;
    for (std::size_t i=0;ok && i<h.capacity;++i) {
        const auto& slot=slots[i];
        if (!slot.key_size) continue;
        ++count;
        ok=range(slot.key,slot.key_size,h.pool_size) && range(slot.value,slot.value_size,h.pool_size)
            && slot.value_size>0 && slot.value_size<=20;
        for (std::size_t j=0;ok && j<slot.value_size;++j)
            ok=pool[slot.value+j]>='0' && pool[slot.value+j]<='9';
    }
    if (!ok || count!=h.count) { munmap(mapped,total); return false; }
    current.mapping=mapped; current.mapping_size=total;
    current.slots=slots; current.pool=pool; current.capacity=h.capacity;
    current.count=h.count; current.pool_size=h.pool_size;
    return true;
}
}

void reset()
{
    if (current.mapping) munmap(current.mapping,current.mapping_size);
    else { std::free(current.slots); std::free(current.pool); }
    std::free(current.context); current={};
}

const char* begin(View context,bool& writer,bool local)
{
    reset(); writer=false;
    unsigned char generation[16]{};
    if (!context.data || !context.size || sequence==std::numeric_limits<U64>::max()) return nullptr;
    if (!local && (!cache_coordinator::snapshot_generation(generation)
        || cache_coordinator::snapshot_directory()<0)) return nullptr;
    current.local=local;
    char cwd[4096];
    if (!getcwd(cwd,sizeof(cwd))) return nullptr;
    const auto cwd_size=std::strlen(cwd)+1;
    if (!add(cwd_size,context.size,current.context_size)) return nullptr;
    current.context=static_cast<char*>(std::malloc(current.context_size));
    if (!current.context) { reset(); return nullptr; }
    std::memcpy(current.context,cwd,cwd_size);
    std::memcpy(current.context+cwd_size,context.data,context.size);
    unsigned char digest[32]; animation_cache::digest(current.context,current.context_size,digest);
    char gen[33]{}, key[65]{}; constexpr char hex[]="0123456789abcdef";
    for (unsigned int i=0;i<16;++i) { gen[2*i]=hex[generation[i]>>4]; gen[2*i+1]=hex[generation[i]&15]; }
    for (unsigned int i=0;i<32;++i) { key[2*i]=hex[digest[i]>>4]; key[2*i+1]=hex[digest[i]&15]; }
    std::snprintf(current.filename,sizeof(current.filename),"paths-v2-%s-%s.idx",gen,key);
    current.pid=getpid(); current.writer=local || cache_coordinator::is_manager();
    std::snprintf(current.token,sizeof(current.token),"%ld:%llu",static_cast<long>(current.pid),static_cast<unsigned long long>(++sequence));
    // A later VM/backend pass can reuse this generation's complete snapshot.
    // The designated manager must not overwrite it with a partial reload set.
    if (!local && map_snapshot()) current.writer=false;
    else if (!(current.writer && grow())) {
        std::fprintf(stderr,"[fl_server_patch] resource-path-index-v1: %s unavailable; native search\n",current.writer ? "builder" : "matching snapshot");
        reset(); return nullptr;
    }
    writer=current.writer;
    FL_PATCH_DEBUG_LOG(stderr,"[fl_server_patch] resource-path-index-v1: role=%s entries=%zu mapped_bytes=%zu\n",
                 local ? "local" : (writer ? "manager" : "reader"),current.count,current.mapping_size);
    return current.token;
}

View lookup(View token,View key)
{
    if (!token_matches(token) || current.failed || !key.data || !key.size) return {};
    std::size_t probes=0;
    const auto* slot=find(current.slots,current.capacity,current.pool,key,hash(key),probes);
    current.probes+=probes;
    if (probes>current.longest_probe) current.longest_probe=probes;
    if (!slot || !slot->key_size) { ++current.misses; return {}; }
    ++current.hits;
    return {current.pool+slot->value,static_cast<std::size_t>(slot->value_size)};
}

void record(View token,View key,View value)
{
    if (!token_matches(token) || !current.writer || current.failed || (!current.local && !cache_coordinator::is_manager())
        || !key.data || !key.size || !value.data || !value.size || value.size>20) return;
    for (std::size_t i=0;i<value.size;++i) if (value.data[i]<'0' || value.data[i]>'9') return;
    if (current.count>=current.capacity/2 && !grow()) { current.failed=true; return; }
    const auto h=hash(key); std::size_t probes=0;
    auto* slot=find(current.slots,current.capacity,current.pool,key,h,probes);
    current.probes+=probes;
    if (probes>current.longest_probe) current.longest_probe=probes;
    // Stop using this window on pathological collisions; never return a hash-only match.
    if (!slot) { current.failed=true; return; }
    if (slot->key_size) {
        if (slot->value_size!=value.size || std::memcmp(current.pool+slot->value,value.data,value.size)) {
            ++current.conflicts; current.failed=true;
        }
        return;
    }
    std::size_t value_at,end;
    if (!add(current.pool_size,key.size,value_at) || !add(value_at,value.size,end) || !reserve_pool(end)) {
        current.failed=true; return;
    }
    std::memcpy(current.pool+current.pool_size,key.data,key.size);
    std::memcpy(current.pool+value_at,value.data,value.size);
    *slot={h,current.pool_size,key.size,value_at,value.size}; current.pool_size=end; ++current.count;
}

void finish(View token,bool should_publish)
{
    if (!token_matches(token)) return;
    [[maybe_unused]] const bool published=should_publish && current.writer && publish();
#if FL_SERVER_PATCH_DIAGNOSTICS
    std::size_t slots_offset=0,pool_offset=0,index_bytes=0;
    (void)layout(current.context_size,current.capacity,current.pool_size,slots_offset,pool_offset,index_bytes);
    FL_PATCH_DEBUG_LOG(stderr,"[fl_server_patch] resource-path-index-v1: role=%s entries=%zu index_bytes=%zu hits=%llu misses=%llu probes=%llu max_probe=%llu conflicts=%llu failed=%s published=%s\n",
        current.writer ? "manager":"reader",current.count,index_bytes,static_cast<unsigned long long>(current.hits),
        static_cast<unsigned long long>(current.misses),static_cast<unsigned long long>(current.probes),
        static_cast<unsigned long long>(current.longest_probe),static_cast<unsigned long long>(current.conflicts),
        current.failed ? "true":"false",published ? "true":"false");
#endif
    reset();
}

bool seal(View token)
{
    if (!token_matches(token) || current.failed) return false;
    if (!current.writer) return true;
    if (!current.local && !publish()) return false;
    current.writer=false;
    // Keep the now-frozen private table for this manager. Readers map the
    // published inode; neither side records further entries into this snapshot.
#if FL_SERVER_PATCH_DIAGNOSTICS
    std::size_t slots_offset=0,pool_offset=0,total=0;
    (void)layout(current.context_size,current.capacity,current.pool_size,slots_offset,pool_offset,total);
    FL_PATCH_DEBUG_LOG(stderr,"[fl_server_patch] resource-path-index-v1: sealed entries=%zu index_bytes=%zu published=%s; continuing read-only lookup\n",current.count,total,current.local ? "false":"true");
#endif
    return true;
}
}
