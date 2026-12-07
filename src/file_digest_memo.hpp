#pragma once
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace fl_server_patch::file_digest_memo {
// Per-thread, unbounded memo. A changed mtime refreshes the existing inode/key
// record. No lock or allocation survives a callback into Lua/the game.
inline bool same_stamp(const struct stat& a,const struct stat& b)
{
    return a.st_dev==b.st_dev && a.st_ino==b.st_ino && a.st_size==b.st_size
        && a.st_mtim.tv_sec==b.st_mtim.tv_sec && a.st_mtim.tv_nsec==b.st_mtim.tv_nsec;
}
struct Node {
    struct stat stamp;
    std::uint32_t kind;
    unsigned char context[32], value[32];
    Node* next;
};
struct Table {
    Node* buckets[4096]{};
    ~Table() {
        for (auto* head:buckets) while (head) {
            auto* next=head->next; std::free(head); head=next;
        }
    }
};
inline thread_local Table table;
inline std::size_t bucket(const struct stat& st,std::uint32_t kind,const unsigned char* context)
{
    std::uint64_t h=static_cast<std::uint64_t>(st.st_dev)
        ^ (static_cast<std::uint64_t>(st.st_ino)*0x9e3779b97f4a7c15ULL) ^ kind;
    for (unsigned int i=0;i<32;++i) h=(h^context[i])*1099511628211ULL;
    return h%4096;
}
inline Node* find(const struct stat& st,std::uint32_t kind,const unsigned char* context)
{
    for (auto* n=table.buckets[bucket(st,kind,context)];n;n=n->next)
        if (n->stamp.st_dev==st.st_dev && n->stamp.st_ino==st.st_ino
            && n->kind==kind && !std::memcmp(n->context,context,32)) return n;
    return nullptr;
}
inline bool lookup(const struct stat& st,std::uint32_t kind,const unsigned char* context,unsigned char* out)
{
    const auto* n=find(st,kind,context);
    if (!n || !same_stamp(n->stamp,st)) return false;
    std::memcpy(out,n->value,32); return true;
}
inline void remember(const struct stat& st,std::uint32_t kind,const unsigned char* context,const unsigned char* value)
{
    auto* n=find(st,kind,context);
    if (!n) {
        n=static_cast<Node*>(std::malloc(sizeof(Node)));
        if (!n) return;
        const auto index=bucket(st,kind,context);
        n->next=table.buckets[index]; table.buckets[index]=n;
    }
    n->stamp=st; n->kind=kind;
    std::memcpy(n->context,context,32); std::memcpy(n->value,value,32);
}

inline bool equals_file(int fd,const void* data,std::size_t size)
{
    unsigned char buffer[16384];
    const auto* bytes=static_cast<const unsigned char*>(data);
    std::size_t at=0;
    while (at<size) {
        const auto count=size-at<sizeof(buffer) ? size-at:sizeof(buffer);
        const auto n=pread(fd,buffer,count,static_cast<off_t>(at));
        if (n<0 && errno==EINTR) continue;
        if (n<=0 || std::memcmp(buffer,bytes+at,static_cast<std::size_t>(n))) return false;
        at+=static_cast<std::size_t>(n);
    }
    return true;
}

// Only verified file-loading call sites may supply a path. The first encounter
// additionally proves that the physical file equals the engine's actual bytes.
// Packed/preprocessed/generated input that does not match falls back to hashing.
template<class Compute>
void source_key(const char* path,const void* data,std::size_t size,std::uint32_t kind,
                const unsigned char* context,unsigned char* out,Compute compute)
{
    int fd=-1;
    struct stat before{};
    if (path && *path && data) {
        fd=open(path,O_RDONLY|O_CLOEXEC|O_NONBLOCK);
        if (fd>=0 && (fstat(fd,&before)!=0 || !S_ISREG(before.st_mode)
            || before.st_size<0 || static_cast<std::uint64_t>(before.st_size)!=size)) {
            close(fd); fd=-1;
        }
    }
    if (fd>=0 && lookup(before,kind,context,out)) { close(fd); return; }
    compute(out);
    if (fd>=0) {
        struct stat after{};
        if (equals_file(fd,data,size) && fstat(fd,&after)==0 && same_stamp(before,after))
            remember(before,kind,context,out);
        close(fd);
    }
}
} // namespace fl_server_patch::file_digest_memo
