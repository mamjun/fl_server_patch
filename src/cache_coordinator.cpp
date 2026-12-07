#include "diagnostics.hpp"
#include "cache_coordinator.hpp"
#include "shared_cache_storage.hpp"
#include "startup_identity.hpp"
#include "animation_cache_sha256.hpp"
#include "heap_probe_link.hpp"
#include "patch_locator.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <dirent.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <iterator>
#include <netdb.h>
#include <netinet/in.h>
#include <linux/magic.h>
#include <pthread.h>
#include <sys/file.h>
#include <sys/random.h>
#include <sys/mman.h>
#include <type_traits>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <time.h>
#include <unistd.h>

namespace fl_server_patch::cache_coordinator {
namespace {
enum class Location { local, remote, unknown };
struct Owner {
    char magic[8];
    std::uint32_t version, pid;
    std::uint64_t start_ticks;
    unsigned char generation[16];
    unsigned char shard_identity[32];
    std::uint32_t master, reserved;
};
static_assert(sizeof(Owner)==80);
// One preallocated tmpfs page per generation, written by the manager main thread.
static_assert(std::is_trivially_copyable_v<WorkshopStatus>);
static_assert(sizeof(WorkshopStatus) % sizeof(std::uint64_t) == 0);
static_assert(__atomic_always_lock_free(sizeof(std::uint64_t), nullptr));
using WorkshopWords = std::array<std::uint64_t, sizeof(WorkshopStatus) / sizeof(std::uint64_t)>;
struct WorkshopPage {
    std::uint64_t sequence, timed_out, timed_out_item;
    WorkshopWords words;
};
WorkshopPage* workshop_writer = nullptr;
constexpr char owner_magic[8]={'F','L','C','O','O','R','D',2};
constexpr const char* stage_names[]={"scan","cache-hooks","sync-roots","frontend-scripts","world-scripts","backend-assets","world-ready","hooks"};
static_assert(sizeof(stage_names)/sizeof(*stage_names)==static_cast<unsigned>(Stage::count));
constexpr Stage reserved_lua_stages[]={Stage::frontend_scripts,Stage::world_scripts,Stage::backend_assets};
constexpr off_t election_abandoned_size=1;
bool prepared=false, active=false, manager=false, waits_disabled=false, owner_bound=false;
bool configured_master=false, resource_stages=false, sync_stages=false;
bool has_shard_identity=false;
bool fixed_manager=false;
unsigned char manager_identity[32]{};
bool identity_stage=false, scan_stage=false;
bool frontend_script_stage=false, world_script_stage=false, backend_asset_stage=false;
bool backend_other_consumers=false;
bool reader_skip_updates=false;
pid_t process_pid=0;
unsigned int wait_seconds=600;
int coordinator_root=-1, directory=-1, entries=-1, lease=-1, host_lease=-1;
int snapshot_entries=-1, snapshot_lease=-1;
// The generation pin protects registration files until every shard has exited.
unsigned workshop_discovery_seconds = 0;
int workshop_intent = -1, workshop_access = -1;
bool continue_after_update = false, workshop_reading = false;
char workshop_ticket[64]{};
pthread_mutex_t snapshot_mutex=PTHREAD_MUTEX_INITIALIZER;
Owner owner{};
std::array<bool,static_cast<unsigned>(Stage::count)> completed{}, waited{};
bool discovery_exhausted=false;
double discovery_deadline=-1;
timespec initial_election_failure{};
std::atomic<unsigned long long> serial{0};

void log(const char* format, ...) __attribute__((format(printf,1,2)));
void log(const char* format, ...)
{
    std::fputs("[fl_server_patch] cache-coordinator-v2: ",stderr);
    va_list args; va_start(args,format); std::vfprintf(stderr,format,args); va_end(args);
    std::fputc('\n',stderr);
}

bool owned(const struct stat& st, bool dir)
{
    return st.st_uid==geteuid() && (st.st_mode&0077)==0
        && (dir ? S_ISDIR(st.st_mode) : S_ISREG(st.st_mode) && st.st_nlink<=1);
}

bool owned(int fd, bool dir)
{
    struct stat st{};
    return fstat(fd,&st)==0 && owned(st,dir);
}

int child_directory(int parent, const char* name)
{
    if (mkdirat(parent,name,0700)!=0 && errno!=EEXIST) return -1;
    const int fd=openat(parent,name,O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
    if (fd>=0 && !owned(fd,true)) { close(fd); return -1; }
    return fd;
}

bool component(const char* text)
{
    return *text && std::strcmp(text,".") && std::strcmp(text,"..")
        && std::strchr(text,'/')==nullptr && std::strchr(text,'\\')==nullptr;
}

char* trim(char* text)
{
    while (*text==' ' || *text=='\t' || *text=='\r' || *text=='\n') ++text;
    auto size=std::strlen(text);
    while (size && (text[size-1]==' ' || text[size-1]=='\t' || text[size-1]=='\r' || text[size-1]=='\n')) text[--size]='\0';
    return text;
}

// Read only role/address fields. Never print cluster credentials or other INI data.
bool shard_options(const char* path, int& master, char (&address)[256], bool required)
{
    FILE* file=std::fopen(path,"r");
    if (!file) return !required && errno==ENOENT;
    char line[4096]; bool section=false, valid=true, saw_master=false, saw_address=false;
    while (std::fgets(line,sizeof(line),file)) {
        if (std::strlen(line)==sizeof(line)-1 && !std::strchr(line,'\n')) { valid=false; break; }
        char* value=trim(line);
        if (!*value || *value=='#' || *value==';') continue;
        if (*value=='[') { section=std::strcmp(value,"[SHARD]")==0; continue; }
        if (!section) continue;
        char* equal=std::strchr(value,'=');
        if (!equal) continue;
        *equal='\0'; char* key=trim(value); value=trim(equal+1);
        if (!std::strcmp(key,"is_master")) {
            if (saw_master) { valid=false; break; }
            saw_master=true;
            if (!std::strcmp(value,"true")) master=1;
            else if (!std::strcmp(value,"false")) master=0;
            else { valid=false; break; }
        } else if (!std::strcmp(key,"master_ip")) {
            if (saw_address || !*value || std::strlen(value)>=sizeof(address)) { valid=false; break; }
            saw_address=true; std::strcpy(address,value);
        }
    }
    if (std::ferror(file)) valid=false;
    if (std::fclose(file)!=0) valid=false;
    return valid;
}

bool same_address(const sockaddr* a, const sockaddr* b)
{
    if (!a || !b || a->sa_family!=b->sa_family) return false;
    if (a->sa_family==AF_INET)
        return reinterpret_cast<const sockaddr_in*>(a)->sin_addr.s_addr
            ==reinterpret_cast<const sockaddr_in*>(b)->sin_addr.s_addr;
    if (a->sa_family==AF_INET6)
        return std::memcmp(&reinterpret_cast<const sockaddr_in6*>(a)->sin6_addr,
                           &reinterpret_cast<const sockaddr_in6*>(b)->sin6_addr,16)==0;
    return false;
}

Location master_location(const char* address)
{
    addrinfo hint{}; hint.ai_family=AF_UNSPEC; hint.ai_socktype=SOCK_STREAM;
    addrinfo* resolved=nullptr;
    if (getaddrinfo(address,nullptr,&hint,&resolved)!=0) return Location::unknown;
    ifaddrs* interfaces=nullptr;
    if (getifaddrs(&interfaces)!=0) { freeaddrinfo(resolved); return Location::unknown; }
    bool local=false, any=false, invalid=false;
    for (auto* item=resolved; item; item=item->ai_next) {
        const auto* a=item->ai_addr;
        if (!a) continue;
        if (a->sa_family==AF_INET) {
            const auto ip=ntohl(reinterpret_cast<const sockaddr_in*>(a)->sin_addr.s_addr);
            if (ip==0) invalid=true;
            if ((ip>>24)==127) local=true;
            any=true;
        } else if (a->sa_family==AF_INET6) {
            const auto& ip=reinterpret_cast<const sockaddr_in6*>(a)->sin6_addr;
            if (IN6_IS_ADDR_UNSPECIFIED(&ip)) invalid=true;
            if (IN6_IS_ADDR_LOOPBACK(&ip)) local=true;
            // IPv4-mapped literals are normalized below against IPv4 interfaces.
            if (IN6_IS_ADDR_V4MAPPED(&ip)) {
                sockaddr_in v4{}; v4.sin_family=AF_INET;
                std::memcpy(&v4.sin_addr,&ip.s6_addr[12],4);
                if ((ntohl(v4.sin_addr.s_addr)>>24)==127) local=true;
                for (auto* iface=interfaces; iface; iface=iface->ifa_next)
                    if (same_address(reinterpret_cast<sockaddr*>(&v4),iface->ifa_addr)) local=true;
            }
            any=true;
        }
        for (auto* iface=interfaces; iface; iface=iface->ifa_next)
            if (same_address(a,iface->ifa_addr)) local=true;
    }
    freeifaddrs(interfaces); freeaddrinfo(resolved);
    return invalid || !any ? Location::unknown : local ? Location::local : Location::remote;
}

std::uint64_t ticks(pid_t pid)
{
    char path[64], buffer[4096]; std::snprintf(path,sizeof(path),"/proc/%ld/stat",static_cast<long>(pid));
    const int fd=open(path,O_RDONLY|O_CLOEXEC);
    if (fd<0) return 0;
    const auto count=read(fd,buffer,sizeof(buffer)-1); close(fd);
    if (count<=0) return 0;
    buffer[count]='\0'; char* end=std::strrchr(buffer,')');
    if (!end || end[1]!=' ') return 0;
    char* save=nullptr; char* value=strtok_r(end+2," ",&save);
    if (!value || *value=='Z' || *value=='X') return 0;
    for (unsigned int field=3; field<22 && value; ++field) value=strtok_r(nullptr," ",&save);
    if (!value) return 0;
    char* tail=nullptr; const auto result=std::strtoull(value,&tail,10);
    return tail && !*tail ? result : 0;
}

// One cluster per host: include other installations/ELF generations, not just
// participants already bound to this namespace. Scan only during idle-host
// recovery; concurrent startup contenders also count as other processes.
bool sole_server_process()
{
    DIR* processes=opendir("/proc");
    if (!processes) return false;
    bool alone=true;
    for (;;) {
        errno=0;
        const auto* item=readdir(processes);
        if (!item) { if (errno) alone=false; break; }
        char* tail=nullptr;
        const long pid=std::strtol(item->d_name,&tail,10);
        if (!pid || !tail || *tail || pid==process_pid) continue;
        char path[64], executable[PATH_MAX];
        std::snprintf(path,sizeof(path),"/proc/%ld/exe",pid);
        const auto length=readlink(path,executable,sizeof(executable)-1);
        if (length<0) {
            if (errno==ENOENT || errno==ESRCH) continue;
            alone=false; break;
        }
        if (length>=static_cast<ssize_t>(sizeof(executable)-1)) { alone=false; break; }
        executable[length]='\0';
        const char* name=std::strrchr(executable,'/');
        name=name ? name+1 : executable;
        constexpr char prefix[]="dontstarve_dedicated_server";
        if (!std::strncmp(name,prefix,sizeof(prefix)-1)) { alone=false; break; }
    }
    closedir(processes);
    return alone;
}

bool manager_matches(const Owner& value)
{
    return !fixed_manager || !std::memcmp(value.shard_identity,manager_identity,sizeof(manager_identity));
}

bool same_owner(const Owner& a, const Owner& b)
{
    return a.pid==b.pid && a.start_ticks==b.start_ticks && a.master==b.master
        && !std::memcmp(a.generation,b.generation,sizeof(a.generation))
        && !std::memcmp(a.shard_identity,b.shard_identity,sizeof(a.shard_identity));
}

bool read_record(const char* name, Owner& value)
{
    const int fd=openat(directory,name,O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);
    if (fd<0) return false;
    struct stat st{};
    const bool valid=fstat(fd,&st)==0 && owned(st,false) && st.st_size==sizeof(value)
        && pread(fd,&value,sizeof(value),0)==sizeof(value)
        && !std::memcmp(value.magic,owner_magic,sizeof(owner_magic)) && value.version==2
        && value.pid>0 && value.start_ticks>0 && value.master<=1 && value.reserved==0;
    close(fd); return valid;
}

// A new executable/install namespace is not necessarily a first host startup.
// Inspect history without changing the long-lived root descriptor's offset.
bool host_has_manager_history()
{
    const int fd=openat(coordinator_root,".",O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
    if (fd<0) return true;
    DIR* namespaces=fdopendir(fd);
    if (!namespaces) { close(fd); return true; }
    bool history=false;
    for (;;) {
        errno=0;
        const auto* item=readdir(namespaces);
        if (!item) { history=errno!=0; break; }
        const char* name=item->d_name;
        if (std::strlen(name)!=64 || std::strspn(name,"0123456789abcdef")!=64) continue;
        char path[80]; std::snprintf(path,sizeof(path),"%s/current",name);
        struct stat record{};
        if (fstatat(coordinator_root,path,&record,AT_SYMLINK_NOFOLLOW)==0 || errno!=ENOENT) {
            history=true; break;
        }
    }
    closedir(namespaces);
    return history;
}

void object_name(const char* suffix, char (&name)[96])
{
    constexpr char hex[]="0123456789abcdef";
    for (unsigned int i=0; i<16; ++i) { name[2*i]=hex[owner.generation[i]>>4]; name[2*i+1]=hex[owner.generation[i]&15]; }
    std::snprintf(name+32,sizeof(name)-32,".%s",suffix);
}

// Return the publication error before cleanup can overwrite errno.
int publish_record(int parent, const char* name, const void* data, std::size_t size)
{
    char temp[80];
    int fd=-1;
    for (unsigned int i=0; i<64; ++i) {
        std::snprintf(temp,sizeof(temp),".stage-pending-%ld-%llu",static_cast<long>(getpid()),serial.fetch_add(1));
        fd=openat(parent,temp,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW,0600);
        if (fd>=0 || errno!=EEXIST) break;
    }
    if (fd<0) return errno;
    int error=0;
    if (!shared_cache_storage::preallocate(fd,0,size)) error=errno ? errno : EIO;
    std::size_t offset=0;
    while (!error && offset<size) {
        const auto n=write(fd,static_cast<const char*>(data)+offset,size-offset);
        if (n<0 && errno==EINTR) continue;
        if (n<=0) { error=n<0 ? errno : EIO; break; }
        offset+=static_cast<std::size_t>(n);
    }
    if (!error && fchmod(fd,0400)!=0) error=errno;
    if (close(fd)!=0 && !error) error=errno;
    if (!error) {
        if (renameat(parent,temp,parent,name)==0) return 0;
        error=errno;
    }
    (void)unlinkat(parent,temp,0);
    return error;
}

int publish(int parent, const char* name)
{
    return publish_record(parent, name, &owner, sizeof(owner));
}

int publish_stage_marker(const char* suffix)
{
    char name[96]{};
    object_name(suffix,name);
    return publish(directory,name);
}

// Readers only look in the coordination directory. Keep one complete Owner
// record per Lua barrier in the generation directory until that stage releases.
int reserve_lua_markers()
{
    for (Stage stage:reserved_lua_stages) {
        const int error=publish(snapshot_entries,stage_names[static_cast<unsigned>(stage)]);
        if (error) return error;
    }
    return 0;
}

int publish_completion(Stage stage)
{
    const char* suffix=stage_names[static_cast<unsigned>(stage)];
    for (Stage reserved:reserved_lua_stages) {
        if (stage!=reserved) continue;
        char name[96]{};
        object_name(suffix,name);
        if (renameat(snapshot_entries,suffix,directory,name)==0) return 0;
        return errno;
    }
    return publish_stage_marker(suffix);
}

int publish_scan_skipped()
{
    char skipped[96]{}, present[96]{};
    object_name("scan-skipped",skipped);
    object_name("present",present);
    // The generation-local presence record has no reader. Reuse it so the
    // skip signal requires neither a new inode nor cache pages.
    if (renameat(directory,present,directory,skipped)==0) return 0;
    return errno ? errno : EIO;
}

timespec election_failure_time()
{
    struct stat value{};
    if (fstatat(directory,"election.lock",&value,AT_SYMLINK_NOFOLLOW)==0
        && owned(value,false) && value.st_size==election_abandoned_size) return value.st_ctim;
    return {};
}

bool has_object(const char* suffix)
{
    char name[96]{}; object_name(suffix,name); Owner value{};
    return read_record(name,value) && same_owner(value,owner);
}

bool stage_required(Stage stage)
{
    switch (stage) {
    case Stage::scan: return scan_stage;
    case Stage::cache_hooks: return resource_stages;
    case Stage::frontend_scripts:
        return frontend_script_stage;
    case Stage::world_scripts:
        return world_script_stage;
    case Stage::backend_assets:
        return backend_asset_stage;
    case Stage::world_ready:
        return false;
    case Stage::sync_roots:
        return sync_stages;
    case Stage::hooks:
    case Stage::count:
        return false;
    }
    return false;
}

bool scan_consumer(const Config& config)
{
    return fl_heap_probe_entry_v1 != nullptr || config.workshop_download_guard
        || config.animation_parsed_snapshot || config.shard_rpc_optimization
        || config.raknet_reuse_socket_wrapper || config.migration_force_direct
        || config.migration_arrival_save_protection
        || config.klei_http_proxy || config.url_whitelist_unrestricted
        || config.suppress_mod_refused_path_log
        || config.suppress_minimap_addatlas_log || config.suppress_undefined_prefab_log
        || config.suppress_invalid_rpc_sender_log || config.rpc_sender_diagnostics
        || config.sync_cache_client_lookup || config.sync_batch_visibility_erase
        || config.sync_batch_visibility_insert || config.sync_skip_clean || config.sleep_awake_index
        || config.sleep_candidate_batch || config.frame_idle_gc || config.netvar_dirty_index
        || config.find_entities_refactor || config.find_entity_by || config.stagger_mob_wake
        || config.skip_brain_debug_snapshot || config.inventory_empty_armor_opt
        || config.fan_angle_cache || config.locomotor_update_opt || config.lua_query_throttle
        || config.lua_query_tags || config.lua_platform_lookup
        || config.animation_decompression_cache || config.po_cache
        || config.resource_buffer_fill || config.resource_fast_decompression
        || config.skip_unused_texture_decompression || config.lua_bytecode_cache
        || config.startup_skip_frontend || config.startup_skip_mod_scripts
        || config.mod_loading_optimizations || config.path_lookup_cache
        || config.shared_resource_path_cache;
}

bool snapshot_published()
{
    if (snapshot_entries<0) return false;
    struct stat value{};
    return fstatat(snapshot_entries,dst::locator::scan_snapshot_name,&value,AT_SYMLINK_NOFOLLOW)==0
        && owned(value,false);
}

bool live(const Owner& value)
{
    if (ticks(static_cast<pid_t>(value.pid))!=value.start_ticks) return false;
    const int probe=openat(directory,"manager.lock",O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
    if (probe<0) return false;
    bool busy=false;
    if (owned(probe,false)) {
        if (flock(probe,LOCK_SH|LOCK_NB)==0) (void)flock(probe,LOCK_UN);
        else busy=errno==EWOULDBLOCK || errno==EAGAIN;
    }
    close(probe); return busy;
}

double now()
{
    timespec value{};
    return clock_gettime(CLOCK_MONOTONIC,&value)==0 ? value.tv_sec+value.tv_nsec/1e9 : -1;
}
void pause_poll() { timespec delay{0,50000000}; (void)nanosleep(&delay,nullptr); }

constexpr char intent_lock[] = "workshop-intents-v2.lock";
constexpr char read_phase[] = "workshop-reading-v2";
constexpr char ticket_prefix[] = "workshop-pending-v2-";
constexpr char access_lock[] = "workshop-ugc-access-v1.lock";

int workshop_lock(int parent, const char* name, int operation, const char* waiting)
{
    const int fd = openat(parent, name, O_RDONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return -1;
    if (!owned(fd, false)) { close(fd); errno = EACCES; return -1; }
    double next_log = 0;
    for (;;) {
        if (flock(fd, operation | LOCK_NB) == 0) return fd;
        if (errno == EINTR) continue;
        if (errno != EWOULDBLOCK && errno != EAGAIN) { close(fd); return -1; }
        const double current = now();
        if (current >= next_log) {
            log_install("[fl_server_patch] Workshop queue: %s\n", waiting);
            next_log = current + 10;
        }
        timespec delay{0, 100000000};
        while (nanosleep(&delay, &delay) != 0 && errno == EINTR) {}
    }
}

// Called with exclusive admission after all living writers have released their
// shared intents. A ticket left here means its process exited without success.
bool seal_workshop_read_phase()
{
    if (faccessat(snapshot_entries, read_phase, F_OK, 0) == 0) return true;
    if (errno != ENOENT) return false;
    const int fd = openat(snapshot_entries, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return false;
    DIR* stream = fdopendir(fd);
    if (!stream) { close(fd); return false; }
    bool clean = false;
    for (;;) {
        errno = 0;
        const auto* entry = readdir(stream);
        if (!entry) { clean = errno == 0; break; }
        if (std::strncmp(entry->d_name, ticket_prefix, sizeof(ticket_prefix)-1) == 0) {
            log("Workshop writer did not complete (%s); refusing shared UGC", entry->d_name);
            break;
        }
    }
    closedir(stream);
    if (!clean) return false;
    const int sealed = openat(snapshot_entries, read_phase, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0400);
    if (sealed < 0) return false;
    close(sealed);
    return true;
}

bool bind_owner()
{
    if (pthread_mutex_lock(&snapshot_mutex)!=0) return false;
    struct Unlock {
        ~Unlock() { pthread_mutex_unlock(&snapshot_mutex); }
    } unlock;
    if (owner_bound) return snapshot_entries>=0;
    Owner value{};
    if (!read_record("current",value) || !manager_matches(value)) return false;
    if (!live(value)) return false;
    // Register at binding time, even before any lazy snapshot/cache load. The
    // next manager must not overlook an idle reader from this generation.
    int pin=-1;
    const int storage=shared_cache_storage::open_generation(entries,value.generation,false,pin);
    if (storage<0) return false;
    owner=value; owner_bound=true;
    snapshot_entries=storage; snapshot_lease=pin;
    return true;
}

void disable_waits(const char* reason)
{
    waits_disabled=true;
    log("stage waiting disabled: %s; readers never promote",reason);
}

bool open_namespace(const startup_identity::Arguments& args, char (&cluster_path)[PATH_MAX])
{
    if (!component(args.conf.data()) || !component(args.cluster.data()) || !component(args.shard.data())) return false;
    char requested[PATH_MAX];
    if (std::snprintf(requested,sizeof(requested),"%s/%s/%s",args.root.data(),args.conf.data(),args.cluster.data())
        >=static_cast<int>(sizeof(requested)) || !realpath(requested,cluster_path)) return false;
    char executable[PATH_MAX]{};
    const auto length=readlink("/proc/self/exe",executable,sizeof(executable)-1);
    if (length<=0 || length>=static_cast<ssize_t>(sizeof(executable)-1)) return false;
    executable[length]='\0';
    // Stat the running image, not its pathname (which an updater may replace).
    struct stat executable_status{};
    if (stat("/proc/self/exe",&executable_status)!=0
        || !S_ISREG(executable_status.st_mode) || executable_status.st_size<0) return false;
    const std::uint64_t executable_identity[]={
        static_cast<std::uint64_t>(executable_status.st_dev),
        static_cast<std::uint64_t>(executable_status.st_ino),
        static_cast<std::uint64_t>(executable_status.st_size),
        static_cast<std::uint64_t>(executable_status.st_mtim.tv_sec),
        static_cast<std::uint64_t>(executable_status.st_mtim.tv_nsec),
        static_cast<std::uint64_t>(executable_status.st_ctim.tv_sec),
        static_cast<std::uint64_t>(executable_status.st_ctim.tv_nsec)};
    // Isolate running ELF identities as well as installations and clusters.
    animation_cache::Sha256 hash;
    constexpr char identity_domain[]="coordinator-executable-metadata-v1";
    hash.append(identity_domain,sizeof(identity_domain));
    hash.append(cluster_path,std::strlen(cluster_path)+1);
    hash.append(executable,std::strlen(executable)+1);
    hash.append(executable_identity,sizeof(executable_identity));
    unsigned char digest[32]; hash.finish(digest);
    char key[65]{}; constexpr char hex[]="0123456789abcdef";
    for (unsigned int i=0;i<32;++i) { key[2*i]=hex[digest[i]>>4]; key[2*i+1]=hex[digest[i]&15]; }
    char base[128]; std::snprintf(base,sizeof(base),"/dev/shm/fl_server_patch-%lu-coord-v2",static_cast<unsigned long>(geteuid()));
    if (mkdir(base,0700)!=0 && errno!=EEXIST) return false;
    const int parent=open(base,O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
    if (parent<0) return false;
    struct statfs fs{};
    if (!owned(parent,true) || fstatfs(parent,&fs)!=0 || fs.f_type!=TMPFS_MAGIC) { close(parent); return false; }
    coordinator_root=parent;
    directory=child_directory(parent,key);
    if (directory<0) return false;
    entries=child_directory(directory,"entries");
    if (entries<0) return false;
    FL_PATCH_DEBUG_ONLY(log("storage=%s/%s/entries",base,key));
    return true;
}

bool wait_for_discovery(unsigned int minimum_wait=0)
{
    if (!active || process_pid!=getpid() || directory<0 || waits_disabled) return false;
    if (owner_bound) return true;
    if (!scan_stage && !identity_stage) return false;
    (void)bind_owner();
    const unsigned int budget = std::max(wait_seconds, minimum_wait);
    if (waits_disabled || owner_bound || !budget) return owner_bound;
    if (discovery_exhausted && budget == wait_seconds) return false;
    // Count from the original election. Optional cache waits can be zero even
    // when Workshop must still discover the downloader during concurrent startup.
    const double deadline = discovery_deadline + (budget - wait_seconds);
    log("waiting for initial manager discovery within %us discovery budget", budget);
    for (;;) {
        // A new failed attempt may leave an existing one-byte marker at the
        // same size. Compare its revision with the one seen before election.
        const auto failure=election_failure_time();
        if ((failure.tv_sec || failure.tv_nsec)
            && (failure.tv_sec!=initial_election_failure.tv_sec || failure.tv_nsec!=initial_election_failure.tv_nsec)) {
            disable_waits("manager could not publish presence: tmpfs space exhausted");
            return false;
        }
        const double current_time=now();
        if (discovery_deadline<0 || current_time<0) { disable_waits("stage clock unavailable"); return false; }
        if (current_time>=deadline) {
            discovery_exhausted=true;
            log("initial manager discovery timed out; later entries only probe current");
            return false;
        }
        pause_poll();
        (void)bind_owner();
        if (waits_disabled) return false;
        if (owner_bound) return true;
    }
}
}

bool enabled() { return active; }
bool needs_stage_hooks() { return active && resource_stages && directory>=0 && !waits_disabled && process_pid==getpid(); }
bool needs_scan() { return active && scan_stage; }
bool workshop_participant() { return active && has_shard_identity && process_pid==getpid(); }
bool skip_reader_workshop_updates() { return reader_skip_updates && owner_bound && !manager && process_pid==getpid(); }
bool reader_skip_workshop_updates_enabled() { return reader_skip_updates; }

bool begin_workshop_writer(bool continue_as_reader)
{
    if (!workshop_participant()) return true;
    if (!owner_bound && !wait_for_discovery(workshop_discovery_seconds)) return false;
    // Register before waiting for the manager. Readers hold this lock exclusively
    // while sealing admission, so registration cannot race the first reader.
    workshop_intent = workshop_lock(snapshot_entries, intent_lock, LOCK_SH, "registering UGC writer");
    if (workshop_intent < 0) return false;
    if (faccessat(snapshot_entries, read_phase, F_OK, 0) == 0 || errno != ENOENT) {
        log("Workshop update cannot start after this generation entered its read phase");
        return false;
    }
    std::snprintf(workshop_ticket, sizeof(workshop_ticket), "%s%ld", ticket_prefix, static_cast<long>(getpid()));
    const int fd = openat(snapshot_entries, workshop_ticket, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0400);
    if (fd < 0) return false;
    close(fd);
    continue_after_update = continue_as_reader;
    return true;
}

bool acquire_workshop_writer()
{
    if (!workshop_participant()) return true;
    if (workshop_intent < 0) return false;
    workshop_access = workshop_lock(coordinator_root, access_lock, LOCK_EX, "waiting for the active UGC writer");
    return workshop_access >= 0;
}

bool acquire_workshop_reader()
{
    if (!workshop_participant() || workshop_reading) return true;
    const int gate = workshop_lock(snapshot_entries, intent_lock, LOCK_EX, "waiting for registered UGC writers");
    if (gate < 0) return false;
    const bool clean = seal_workshop_read_phase();
    close(gate);
    if (!clean) return false;
    workshop_access = workshop_lock(coordinator_root, access_lock, LOCK_SH, "waiting for shared UGC read access");
    workshop_reading = workshop_access >= 0;
    return workshop_reading;
}

bool finish_workshop_ugc_update()
{
    if (workshop_intent < 0) return true;
    // Only verified native completion removes the ticket. Kernel close on an
    // abnormal exit releases the locks while preserving evidence for readers.
    if (workshop_access < 0 || unlinkat(snapshot_entries, workshop_ticket, 0) != 0) return false;
    close(workshop_access);
    workshop_access = -1;
    close(workshop_intent);
    workshop_intent = -1;
    return !continue_after_update || acquire_workshop_reader();
}

bool workshop_update_allowed() { return !workshop_participant() || (workshop_intent >= 0 && workshop_access >= 0); }

int publish_workshop(const WorkshopStatus& status)
{
    if (!is_manager()) return 0;
    if (!workshop_writer) {
        if (status.phase != WorkshopPhase::preparing) return EINVAL;
        char name[96]{};
        object_name("workshop-v2", name);
        const int fd = openat(directory, name, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0400);
        if (fd < 0) return errno;
        int error = 0;
        if (shared_cache_storage::preallocate(fd, 0, sizeof(WorkshopPage))) {
            void* page = mmap(nullptr, sizeof(WorkshopPage), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            if (page == MAP_FAILED) error = errno;
            else workshop_writer = static_cast<WorkshopPage*>(page);
        } else error = errno;
        close(fd);
        if (error) {
            unlinkat(directory, name, 0);
            return error;
        }
    }
    WorkshopWords words;
    std::memcpy(words.data(), &status, sizeof(status));
    __atomic_add_fetch(&workshop_writer->sequence, 1, __ATOMIC_SEQ_CST);
    for (std::size_t i = 0; i < std::size(words); ++i)
        __atomic_store_n(&workshop_writer->words[i], words[i], __ATOMIC_SEQ_CST);
    __atomic_add_fetch(&workshop_writer->sequence, 1, __ATOMIC_SEQ_CST);
    return 0;
}

static bool read_workshop(const WorkshopPage* page, WorkshopStatus& status)
{
    // Older workshop-v2 publishers can set the separate failure flag.
    if (__atomic_load_n(&page->timed_out, __ATOMIC_ACQUIRE)) {
        status.phase = WorkshopPhase::failed;
        status.item = __atomic_load_n(&page->timed_out_item, __ATOMIC_RELAXED);
        return true;
    }
    const auto sequence = __atomic_load_n(&page->sequence, __ATOMIC_SEQ_CST);
    if (!sequence || (sequence & 1)) return false;
    WorkshopWords words;
    for (std::size_t i = 0; i < std::size(words); ++i)
        words[i] = __atomic_load_n(&page->words[i], __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&page->sequence, __ATOMIC_SEQ_CST) != sequence) return false;
    std::memcpy(static_cast<void*>(&status), words.data(), sizeof(status));
    return true;
}

bool wait_for_workshop(unsigned int preparing_seconds, unsigned int stall_seconds)
{
    if (!workshop_participant() || is_manager()) return true;
    if (!owner_bound && !wait_for_discovery(stall_seconds)) {
        log("Workshop manager unavailable; refusing to read an unconfirmed UGC directory");
        return false;
    }
    const double started = now();
    if (started < 0) return false;
    char name[96]{};
    object_name("workshop-v2", name);
    struct Mapping {
        const WorkshopPage* page = nullptr;
        ~Mapping() { if (page) munmap(const_cast<WorkshopPage*>(page), sizeof(*page)); }
    } mapping;
    bool entered_update = false;
    double next_log = started;
    log("waiting for manager Workshop completion before game main");
    for (;;) {
        const double current_time = now();
        if (current_time < 0) return false;
        // Check liveness before opening the status. An owner can publish READY
        // and exit between two polls (notably an update-only process).
        const bool owner_live = live(owner);
        if (!mapping.page) {
            const int fd = openat(directory, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
            if (fd >= 0) {
                struct stat st{};
                if (fstat(fd, &st) == 0 && owned(st, false) && st.st_size == sizeof(WorkshopPage)) {
                    void* page = mmap(nullptr, sizeof(WorkshopPage), PROT_READ, MAP_SHARED, fd, 0);
                    if (page != MAP_FAILED) mapping.page = static_cast<const WorkshopPage*>(page);
                }
                close(fd);
            }
        }
        WorkshopStatus status{};
        const bool valid = mapping.page && read_workshop(mapping.page, status);
        // A completed generation remains readable after its owner exits.
        if (valid && status.phase == WorkshopPhase::ready) {
            log_install("[fl_server_patch] manager Workshop update complete; checking shared UGC access\n");
            return true;
        }
        if (valid && status.phase == WorkshopPhase::failed) {
            log("manager Workshop update failed (item=%llu); queued shard will not start",
                static_cast<unsigned long long>(status.item));
            return false;
        }
        Owner current{};
        if (!owner_live || !read_record("current", current) || !same_owner(owner, current)) {
            log("Workshop manager exited or generation changed; queued shard will not start");
            return false;
        }
        // Only the updater can sample Steam progress. Keep queuing across a delayed callback.
        if (valid && (status.phase == WorkshopPhase::waiting || status.phase == WorkshopPhase::finishing))
            entered_update = true;
        if (!entered_update && current_time - started >= preparing_seconds) {
            log("manager never entered Workshop update; queued shard will not start");
            return false;
        }
        if (current_time >= next_log) {
            if (valid) log_install("[fl_server_patch] Workshop queue: phase=%s pending=%u item=%llu bytes=%llu/%llu idle=%.0fs heartbeat_age=%.0fs\n",
                status.phase == WorkshopPhase::finishing ? "finishing" : status.phase == WorkshopPhase::waiting ? "waiting" : "preparing",
                status.pending, static_cast<unsigned long long>(status.item),
                static_cast<unsigned long long>(status.downloaded), static_cast<unsigned long long>(status.total),
                status.idle_seconds, current_time - status.heartbeat);
            else log_install("[fl_server_patch] Workshop queue: waiting for initial manager status\n");
            next_log = current_time + 10.0;
        }
        timespec delay{1, 0};
        while (nanosleep(&delay, &delay) != 0 && errno == EINTR) {}
    }
}
bool is_master_shard() { return configured_master && workshop_participant(); }
bool is_manager() { return active && manager && lease>=0 && process_pid==getpid(); }
int entries_directory() { return active ? entries : -1; }

bool scan_available()
{
    if (!active || process_pid!=getpid() || directory<0) return false;
    if (!owner_bound && !bind_owner()) return false;
    // The generation-local atomic snapshot is the completion signal. The
    // capability record still distinguishes it from legacy hook publication.
    return has_object("scan-capable") && snapshot_published();
}

bool snapshot_generation(unsigned char (&generation)[16])
{
    if (!active || process_pid!=getpid() || directory<0) return false;
    if (!bind_owner()) return false;
    std::memcpy(generation,owner.generation,sizeof(generation));
    return true;
}

int snapshot_directory()
{
    // A fork inherits the lease and mappings, but cannot bind/create new files.
    if (!active || process_pid!=getpid() || entries<0) return -1;
    // Deliberately no atexit close: native objects and inherited mappings may
    // survive module reporting/destructors. Kernel close at exit releases pins.
    return bind_owner() ? snapshot_entries : -1;
}

void prepare(const Config& config)
{
    if (prepared) return;
    prepared=true;
    // Lua bytecode is the only current consumer that must wait for both mod
    // script-load milestones. Asset caches consume the backend barrier. PO,
    // Steam CM, Workshop identity, and scan snapshots do not wait world-ready.
    scan_stage=scan_consumer(config);
    identity_stage=config.reader_skip_workshop_updates || config.steam_cm_cache_first;
    backend_other_consumers=config.shared_resource_path_cache
        || config.animation_decompression_cache || config.animation_parsed_snapshot;
    frontend_script_stage=config.lua_bytecode_cache;
    world_script_stage=config.lua_bytecode_cache;
    backend_asset_stage=config.lua_bytecode_cache || backend_other_consumers;
    resource_stages=frontend_script_stage || world_script_stage || backend_asset_stage;
    sync_stages=config.sync_cache_client_lookup || config.sync_batch_visibility_erase
        || config.sync_batch_visibility_insert || config.sleep_awake_index || config.sleep_candidate_batch;
    // Shared scan publication is itself a coordinator consumer. Keep the
    // coordinator active even when PO, Steam CM, Workshop, or cache consumers
    // alone do not require Lua/resource stage hooks.
    active=config.cache_coordination;
    if (!active) return;
    reader_skip_updates=config.reader_skip_workshop_updates;
    process_pid=getpid(); wait_seconds=config.cache_wait_seconds;
    workshop_discovery_seconds=config.workshop_download_stall_seconds;
    startup_identity::Arguments args; const char* error=nullptr; char cluster_path[PATH_MAX];
    has_shard_identity=startup_identity::read(args,error);
    if (!has_shard_identity || !open_namespace(args,cluster_path)) {
        waits_disabled=true;
        log("identity/storage unavailable (%s); no writer election",error ? error : "path or tmpfs");
        return;
    }
    fixed_manager=*config.cache_manager_shard!='\0';
    const bool selected_manager=fixed_manager && !std::strcmp(args.shard.data(),config.cache_manager_shard);
    if (fixed_manager)
        animation_cache::digest(config.cache_manager_shard,std::strlen(config.cache_manager_shard),manager_identity);
    char config_path[PATH_MAX], address[256]="127.0.0.1";
    int ignored=-1, master=-1;
    bool valid=std::snprintf(config_path,sizeof(config_path),"%s/cluster.ini",cluster_path)<static_cast<int>(sizeof(config_path))
        && shard_options(config_path,ignored,address,true);
    valid=valid && std::snprintf(config_path,sizeof(config_path),"%s/%s/server.ini",cluster_path,args.shard.data())<static_cast<int>(sizeof(config_path))
        && shard_options(config_path,master,address,true) && master>=0;
    configured_master=master==1;
    const auto location=valid && !fixed_manager
        ? (configured_master ? Location::local : master_location(address)) : Location::unknown;
    if (!valid || (!fixed_manager && location==Location::unknown)) {
        waits_disabled=true; log("role/master host ambiguous; cache reader only, no election"); return;
    }
    const int election=openat(directory,"election.lock",O_RDWR|O_CREAT|O_CLOEXEC|O_NOFOLLOW,0600);
    if (election<0 || !owned(election,false)) {
        if (election>=0) close(election);
        waits_disabled=true; log("election lock unavailable; reader only"); return;
    }
    // Holds election through old-generation cleanup and new presence publication.
    // Never held while loading resources or waiting for a manager stage.
    initial_election_failure=election_failure_time();
    const double election_start=now();
    const double election_deadline=election_start+config.cache_election_wait_seconds;
    if (election_start>=0) discovery_deadline=election_start+wait_seconds;
    int lock_result;
    bool election_timed_out=false;
    for (;;) {
        lock_result=flock(election,LOCK_EX|LOCK_NB);
        if (lock_result==0) break;
        if (errno!=EINTR && errno!=EWOULDBLOCK && errno!=EAGAIN) break;
        const auto current_time=now();
        if (discovery_deadline<0 || current_time<election_start) break;
        if (current_time>=election_deadline) { election_timed_out=true; break; }
        pause_poll();
    }
    if (lock_result!=0) {
        close(election);
        if (election_timed_out)
            log("election lock timed out after %us; reader only",config.cache_election_wait_seconds);
        else disable_waits("election lock or clock unavailable");
        return;
    }
    Owner existing{};
    const bool recorded=read_record("current",existing);
    unsigned char shard_identity[32];
    animation_cache::digest(args.shard.data(),std::strlen(args.shard.data()),shard_identity);
    const bool restarting_remote_owner=recorded && !existing.master && location==Location::remote
        && !std::memcmp(shard_identity,existing.shard_identity,sizeof(shard_identity));
    struct stat record_stat{};
    const int record_status=fstatat(directory,"current",&record_stat,AT_SYMLINK_NOFOLLOW);
    // An unreadable marker is not evidence that no manager ever existed.
    const bool any_record=record_status==0 || errno!=ENOENT;
    const bool owner_live=recorded && live(existing);
    const bool recover_idle=!fixed_manager && !owner_live
        && !configured_master && !restarting_remote_owner
        && ((!any_record && location==Location::local)
            || (recorded && ticks(static_cast<pid_t>(existing.pid))!=existing.start_ticks))
        && sole_server_process();
    if (owner_live) {
        // If the observed manager exits before its generation can be pinned,
        // the unbound reader still has its initial discovery budget.
        if (bind_owner()) {
            FL_PATCH_DEBUG_ONLY(log("shard=%s is_master=%s role=reader; bound live manager pid=%u",args.shard.data(),configured_master ? "true":"false",owner.pid));
        }
        if (!manager_matches(existing))
            log("live manager differs from configured shard=%s; reader only until it exits",config.cache_manager_shard);
    } else if (fixed_manager && !selected_manager) {
        log("awaiting configured manager shard=%s; reader only",config.cache_manager_shard);
    } else if (!fixed_manager && !configured_master && any_record && !restarting_remote_owner && !recover_idle) {
        // A different shard may recover a dead owner only during an idle-host
        // startup. Existing/concurrently starting servers keep it a reader.
        log("previous manager record remains; reader only, awaiting a live generation");
    } else if (selected_manager || (!fixed_manager && (configured_master || location==Location::remote || recover_idle))) {
        // Namespace election covers check+publication. This lifetime lock also
        // excludes a writer from a different executable/cache namespace.
        host_lease=openat(coordinator_root,"manager.lock",O_RDONLY|O_CREAT|O_CLOEXEC|O_NOFOLLOW,0600);
        if (host_lease<0 || !owned(host_lease,false) || flock(host_lease,LOCK_EX|LOCK_NB)!=0) {
            if (host_lease>=0) close(host_lease);
            host_lease=-1;
            waits_disabled=true; log("host manager lease unavailable; reader only");
            close(election); return;
        }
        // No local current can mean an executable upgrade or another install,
        // not a fresh host. Apply the same idle-host rule before any cleanup.
        // The host lease keeps another namespace from publishing concurrently.
        if (!fixed_manager && !any_record && host_has_manager_history() && !sole_server_process()) {
            log("manager history exists in another namespace and host is not idle; reader only");
            close(host_lease); host_lease=-1;
            close(election); return;
        }
        lease=openat(directory,"manager.lock",O_RDONLY|O_CREAT|O_CLOEXEC|O_NOFOLLOW,0600);
        if (lease>=0 && owned(lease,false) && flock(lease,LOCK_EX|LOCK_NB)==0) {
            if (!shared_cache_storage::prepare_manager(coordinator_root,directory,entries)) {
                waits_disabled=true;
                log("new generation refused: old participants remain or historical snapshot cleanup failed; restart the whole shard group");
                close(lease); lease=-1;
                close(host_lease); host_lease=-1;
                close(election); return;
            }
            owner={}; std::memcpy(owner.magic,owner_magic,sizeof(owner_magic));
            owner.version=2; owner.pid=static_cast<std::uint32_t>(getpid());
            owner.start_ticks=ticks(getpid()); owner.master=configured_master ? 1 : 0;
            std::memcpy(owner.shard_identity,shard_identity,sizeof(shard_identity));
            ssize_t random_bytes;
            do { random_bytes=getrandom(owner.generation,sizeof(owner.generation),0); } while (random_bytes<0 && errno==EINTR);
            char presence[96]{}; object_name("present",presence);
            int publication_error=EIO;
            if (owner.start_ticks && random_bytes==sizeof(owner.generation)) {
                snapshot_entries=shared_cache_storage::open_generation(entries,owner.generation,true,snapshot_lease);
                publication_error=snapshot_entries<0 ? (errno ? errno : EIO) : publish(directory,presence);
                // Readers use the capability marker to distinguish this
                // manager's Stage::scan barrier from legacy hooks.
                if (!publication_error) publication_error=publish_stage_marker("scan-capable");
                if (!publication_error) publication_error=reserve_lua_markers();
                if (!publication_error) publication_error=publish(directory,"current");
            }
            if (!publication_error) {
                if (ftruncate(election,0)!=0) log("cannot clear low-space marker");
                manager=true; owner_bound=true;
                if (recover_idle) log("replaced exited manager on idle host; shard=%s role=manager",args.shard.data());
                if (selected_manager) log("configured shard=%s role=manager",args.shard.data());
                FL_PATCH_DEBUG_ONLY(log("shard=%s is_master=%s role=manager; presence published before hook scan",args.shard.data(),configured_master ? "true":"false"));
            } else {
                // Only change the length of the existing tmpfs lock inode. A sparse
                // byte signals abandonment even when cache pages cannot be reserved.
                if (publication_error==ENOSPC && ftruncate(election,election_abandoned_size)!=0)
                    log("cannot set low-space marker");
                if (snapshot_entries>=0) {
                    for (Stage stage:reserved_lua_stages)
                        (void)unlinkat(snapshot_entries,stage_names[static_cast<unsigned>(stage)],0);
                    close(snapshot_entries);
                }
                if (snapshot_lease>=0) close(snapshot_lease);
                snapshot_entries=-1; snapshot_lease=-1;
                waits_disabled=true; log("cannot publish manager presence; reader fallback");
            }
        } else { waits_disabled=true; log("manager lease unavailable; reader fallback"); }
        if (!manager && lease>=0) { close(lease); lease=-1; }
        if (!manager && host_lease>=0) { close(host_lease); host_lease=-1; }
    } else {
        FL_PATCH_DEBUG_ONLY(log("shard=%s is_master=false master_host=local; awaiting Master, no election",args.shard.data()));
    }
    close(election);
    if (is_manager()) {
        // Readers may enable a cache that this manager disables. Publish the
        // corresponding release immediately so they do not wait for a stage
        // this generation cannot produce.
        if (!frontend_script_stage)
            skip_stage(Stage::frontend_scripts,"manager feature disabled");
        if (!world_script_stage)
            skip_stage(Stage::world_scripts,"manager feature disabled");
        if (!backend_asset_stage)
            skip_stage(Stage::backend_assets,"manager feature disabled");
        if (!resource_stages) skip_stage(Stage::world_ready,"manager has no Lua stage callbacks");
    }
}

void wait_for_owner()
{
    (void)wait_for_discovery();
}

void wait_for(Stage stage)
{
    const auto index=static_cast<unsigned int>(stage);
    if (!active || is_manager() || process_pid!=getpid() || directory<0 || waits_disabled
        || index>=waited.size() || waited[index] || !stage_required(stage)) return;
    if (!owner_bound && !wait_for_discovery()) return;
    double stage_start=-1;
    double next_owner_check=-1;
    for (;;) {
        const double current_time=now();
        if (current_time<0) { disable_waits("stage clock unavailable"); return; }
        if (stage_start<0) {
            // Discovery is independent. Once bound, this stage gets its own
            // full wait budget without replaying earlier stage consumption.
            stage_start=current_time;
            next_owner_check=current_time;
            FL_PATCH_DEBUG_ONLY(log("waiting stage=%s timeout=%us",stage_names[index],wait_seconds));
        }
        if (wait_seconds==0) return;
        if (waits_disabled) return;
        if (stage==Stage::scan) {
            // A skipped unified scan releases the barrier without satisfying
            // scan_available(). scan-capable precedes current for every new
            // manager, so its absence in a bound generation is a legacy owner.
            if (has_object("scan-capable") && snapshot_published()) {
                waited[index]=true;
                FL_PATCH_DEBUG_ONLY(log("stage=scan released by atomic snapshot"));
                return;
            }
            if (has_object("scan-skipped")) {
                waited[index]=true;
                log("stage=scan skipped by manager; dependent hooks skipped (no shared scan)");
                return;
            }
            if (!has_object("scan-capable")) {
                waited[index]=true;
                log("stage=scan unavailable from legacy manager; dependent hooks skipped (no shared scan)");
                return;
            }
        } else if (has_object(stage_names[index])) {
            // Complete immutable stages remain useful after the writer exits.
            // Older managers published hooks after native search/installation.
            waited[index]=true;
            FL_PATCH_DEBUG_ONLY(log("stage=%s released",stage_names[index]));
            return;
        } else if (stage==Stage::cache_hooks || stage==Stage::sync_roots) {
            // Old managers release native consumers only after their global
            // hook pass. The consumer still validates any shared data.
            if (has_object("hooks")) {
                waited[index]=true;
                FL_PATCH_DEBUG_ONLY(log("stage=%s released by legacy manager",stage_names[index]));
                return;
            }
        } else if (has_object("unavailable")) {
            waited[index]=true;
            FL_PATCH_DEBUG_ONLY(log("stage=%s released as unavailable",stage_names[index]));
            return;
        }
        // Stage readiness remains a 50ms poll. Manager death/generation
        // checks are slower and need not repeat at that frequency.
        if (current_time>=next_owner_check) {
            Owner current{};
            if (!live(owner) || !read_record("current",current) || !same_owner(owner,current)) {
                disable_waits("manager exited or generation changed"); return;
            }
            next_owner_check=current_time+1.0;
        }
        const double elapsed=now()-stage_start;
        if (elapsed>=wait_seconds) {
            waited[index]=true;
            log("stage=%s timed out; continuing with available cache",stage_names[index]);
            return;
        }
        pause_poll();
    }
}

void complete(Stage stage)
{
    const auto index=static_cast<unsigned int>(stage);
    if (!is_manager() || index>=completed.size() || completed[index]) return;
    if (stage==Stage::scan) {
        if (!snapshot_published()) {
            log("cannot complete stage=scan without an atomic scan snapshot");
            return;
        }
        completed[index]=true;
        FL_PATCH_DEBUG_ONLY(log("stage=scan completed by atomic snapshot"));
        if (publish_stage_marker(stage_names[index])!=0)
            log("cannot publish legacy stage=scan marker; atomic snapshot remains valid");
        return;
    }
    const int error=publish_completion(stage);
    if (error) { log("cannot publish stage=%s completion: %s",stage_names[index],std::strerror(error)); return; }
    completed[index]=true;
    FL_PATCH_DEBUG_ONLY(log("stage=%s published",stage_names[index]));
}

void skip_stage(Stage stage, const char* reason)
{
    if (!active || process_pid!=getpid()) return;
    const auto index=static_cast<unsigned>(stage);
    if (index>=waited.size() || waited[index] || completed[index]) return;
    log("stage=%s skipped: %s",stage_names[index],reason);
    if (!is_manager()) { waited[index]=true; return; }
    if (stage==Stage::scan) {
        if (publish_scan_skipped()!=0) {
            log("cannot publish stage=scan skipped marker");
            return;
        }
        completed[index]=true;
        FL_PATCH_DEBUG_ONLY(log("stage=scan published as skipped"));
        return;
    }
    // Other markers release readers to try available data, including fallback.
    complete(stage);
}

void skip_lua_stages(const char* reason)
{
    for (Stage stage : {Stage::frontend_scripts, Stage::world_scripts, Stage::backend_assets, Stage::world_ready})
        skip_stage(stage,reason);
}

void before_lua_stage(Stage stage, bool bytecode_ready)
{
    const bool script_stage=(stage==Stage::frontend_scripts && frontend_script_stage)
        || (stage==Stage::world_scripts && world_script_stage);
    const bool bytecode_backend=stage==Stage::backend_assets && backend_asset_stage
        && !backend_other_consumers;
    if (!bytecode_ready && (script_stage || bytecode_backend)) {
        skip_stage(stage,"Lua bytecode unavailable for this VM");
        return;
    }
    wait_for(stage);
}

void disable_bytecode_stages()
{
    frontend_script_stage=false;
    world_script_stage=false;
    backend_asset_stage=backend_other_consumers;
    resource_stages=backend_asset_stage;
    if (!active || process_pid!=getpid()) return;
    if (is_manager()) {
        skip_stage(Stage::frontend_scripts,"Lua bytecode cache disabled");
        skip_stage(Stage::world_scripts,"Lua bytecode cache disabled");
        if (!backend_asset_stage)
            skip_stage(Stage::backend_assets,"Lua bytecode cache disabled");
        if (!resource_stages)
            skip_stage(Stage::world_ready,"manager has no Lua stage callbacks");
    }
}

void arrive(Stage stage)
{
    if (is_manager()) complete(stage); else wait_for(stage);
}
} // namespace fl_server_patch::cache_coordinator
