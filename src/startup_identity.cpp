#include "startup_identity.hpp"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

namespace fl_server_patch::startup_identity {
namespace {
constexpr std::size_t command_line_limit = 256 * 1024;

struct Option {
    std::array<char,PATH_MAX> value{};
    bool present=false;
};

struct CommandLine {
    Option persistent_storage_root;
    Option conf_dir;
    Option cluster;
    Option shard;
};

bool copy_option(Option& option, const char* data, std::size_t size)
{
    if (size==0 || size>=option.value.size()) return false;
    std::memcpy(option.value.data(),data,size);
    option.value[size]='\0';
    option.present=true;
    return true;
}

bool option_match(const char* argument, std::size_t size, const char* name,
                  const char*& inline_value, std::size_t& inline_size, bool& has_inline)
{
    inline_value=nullptr; inline_size=0; has_inline=false;
    std::size_t offset=0;
    if (size>=2 && argument[0]=='-' && argument[1]=='-') offset=2;
    else if (size>=1 && argument[0]=='-') offset=1;
    else return false;
    const auto name_size=std::strlen(name);
    if (size-offset<name_size || std::memcmp(argument+offset,name,name_size)!=0) return false;
    offset+=name_size;
    if (offset==size) return true;
    if (argument[offset]!='=') return false;
    inline_value=argument+offset+1;
    inline_size=size-offset-1;
    has_inline=true;
    return true;
}

bool read_command_line(CommandLine& result, const char*& error)
{
    error=nullptr;
    const int fd=open("/proc/self/cmdline",O_RDONLY|O_CLOEXEC);
    if (fd<0) { error="cannot open /proc/self/cmdline"; return false; }
    std::array<char,command_line_limit> data{};
    std::size_t used=0;
    bool complete=false;
    while (used<data.size()) {
        const auto count=::read(fd,data.data()+used,data.size()-used);
        if (count<0 && errno==EINTR) continue;
        if (count<0) { close(fd); error="cannot read /proc/self/cmdline"; return false; }
        if (count==0) { complete=true; break; }
        used+=static_cast<std::size_t>(count);
    }
    close(fd);
    if (!complete || used==0) {
        error=complete ? "empty command line" : "command line exceeds safety limit";
        return false;
    }

    struct NamedOption { const char* name; Option* option; };
    const NamedOption options[] = {
        {"persistent_storage_root",&result.persistent_storage_root},
        {"conf_dir",&result.conf_dir},
        {"cluster",&result.cluster},
        {"shard",&result.shard},
    };

    std::size_t offset=0;
    while (offset<used) {
        const char* argument=data.data()+offset;
        const auto size=strnlen(argument,used-offset);
        if (offset+size>=used) { error="unterminated command-line argument"; return false; }
        const char* next=argument+size+1;
        const auto next_size=next<data.data()+used ? strnlen(next,
            static_cast<std::size_t>(data.data()+used-next)) : 0;
        for (const auto& item:options) {
            const char* inline_value=nullptr;
            std::size_t inline_size=0;
            bool has_inline=false;
            if (!option_match(argument,size,item.name,inline_value,inline_size,has_inline))
                continue;
            if (item.option->present) { error="duplicate identity option"; return false; }
            if (has_inline) {
                if (!copy_option(*item.option,inline_value,inline_size)) {
                    error="empty or oversized identity option"; return false;
                }
            } else {
                if (next>=data.data()+used || next_size==0
                    || !copy_option(*item.option,next,next_size)) {
                    error="missing or oversized identity option value"; return false;
                }
                // Consume the value so a value beginning with '-' is never
                // interpreted as a second option.
                offset+=next_size+1;
            }
            break;
        }
        offset+=size+1;
    }
    return true;
}

} // namespace

bool read(Arguments& result, const char*& error)
{
    CommandLine parsed;
    if (!read_command_line(parsed,error)) return false;
    if (!parsed.persistent_storage_root.present || !parsed.conf_dir.present
        || !parsed.cluster.present || !parsed.shard.present) {
        error="coordination requires explicit root/conf_dir/cluster/shard arguments";
        return false;
    }
    result.root=parsed.persistent_storage_root.value;
    result.conf=parsed.conf_dir.value;
    result.cluster=parsed.cluster.value;
    result.shard=parsed.shard.value;
    return true;
}
}
