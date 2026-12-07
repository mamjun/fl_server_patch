#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits.h>
#include <sys/stat.h>

namespace fl_server_patch::file_metadata_key {
// Non-cryptographic filename key. Never reads or validates file contents.
struct Key {
    std::uint64_t lanes[4]{14695981039346656037ULL, 1099511628211ULL,
                           0x9e3779b97f4a7c15ULL, 0xd6e8feb86659fd93ULL};
    void append(const void* input, std::size_t size) noexcept {
        const auto* bytes=static_cast<const unsigned char*>(input);
        for (std::size_t i=0;i<size;++i)
            for (unsigned int j=0;j<4;++j)
                lanes[j]=(lanes[j]^(static_cast<std::uint64_t>(bytes[i])+j*257U))*1099511628211ULL;
    }
    void number(std::uint64_t value) noexcept {
        unsigned char bytes[8];
        for (unsigned int i=0;i<8;++i) bytes[i]=static_cast<unsigned char>(value>>(i*8));
        append(bytes,sizeof(bytes));
    }
    void field(const void* data,std::size_t size) noexcept { number(size); append(data,size); }
    void finish(unsigned char (&out)[32]) const noexcept { std::memcpy(out,lanes,sizeof(lanes)); }
};
inline bool begin(const char* path, const char* domain, Key& key,
                  std::uint64_t* file_size=nullptr) noexcept {
    char resolved[PATH_MAX];
    struct stat st{};
    if (!path || !*path || !realpath(path,resolved) || stat(resolved,&st)!=0
        || !S_ISREG(st.st_mode) || st.st_size<0) return false;
    key.field(domain,std::strlen(domain));
    key.field(resolved,std::strlen(resolved));
    key.number(static_cast<std::uint64_t>(st.st_mtim.tv_sec));
    key.number(static_cast<std::uint64_t>(st.st_mtim.tv_nsec));
    key.number(static_cast<std::uint64_t>(st.st_size));
    if (file_size) *file_size=static_cast<std::uint64_t>(st.st_size);
    return true;
}
} // namespace fl_server_patch::file_metadata_key
