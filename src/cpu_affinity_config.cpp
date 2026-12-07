#include "cpu_affinity_detail.hpp"
#include "startup_identity.hpp"

#include <algorithm>
#include <cerrno>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <set>
#include <unistd.h>

namespace fl_server_patch::cpu {

void log(const char* format, ...)
{
    va_list args;
    va_start(args, format);
    flockfile(stderr);
    std::fputs("[fl_server_patch] cpu: ", stderr);
    std::vfprintf(stderr, format, args);
    std::fputc('\n', stderr);
    funlockfile(stderr);
    va_end(args);
}

bool Mask::contains(const Mask& other) const
{
    for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu)
        if (other.has(cpu) && !has(cpu)) return false;
    return true;
}

bool Mask::overlaps(const Mask& other) const
{
    for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu)
        if (has(cpu) && other.has(cpu)) return true;
    return false;
}

std::string Mask::text() const
{
    std::string result;
    for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu) {
        if (!has(cpu)) continue;
        const int first = cpu;
        while (cpu + 1 < CPU_SETSIZE && has(cpu + 1)) ++cpu;
        if (!result.empty()) result += ',';
        result += std::to_string(first);
        if (cpu != first) result += '-' + std::to_string(cpu);
    }
    return result;
}

namespace {

std::string trim(const std::string& text)
{
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    const auto last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

bool number(const std::string& text, unsigned long& value, unsigned long maximum)
{
    value = 0;
    if (text.empty()) return false;
    for (const auto c : text) {
        if (c < '0' || c > '9' || value > maximum / 10
            || (value == maximum / 10 && static_cast<unsigned long>(c - '0') > maximum % 10))
            return false;
        value = value * 10 + static_cast<unsigned long>(c - '0');
    }
    return true;
}

bool world_id(const std::string& text, std::string& id)
{
    if (text.empty() || text.size() > 20) return false;
    for (const auto c : text) if (c < '0' || c > '9') return false;
    const auto first = text.find_first_not_of('0');
    id = first == std::string::npos ? "0" : text.substr(first);
    return true;
}

bool boolean(const std::string& text, bool& value)
{
    if (text == "true" || text == "1") { value = true; return true; }
    if (text == "false" || text == "0") { value = false; return true; }
    return false;
}

bool component(const char* text)
{
    return *text && std::strcmp(text, ".") && std::strcmp(text, "..")
        && !std::strchr(text, '/');
}

bool identify(Identity& identity)
{
    startup_identity::Arguments args;
    const char* error = nullptr;
    if (!startup_identity::read(args, error)) {
        log("skipped: %s", error ? error : "cannot read startup identity");
        return false;
    }
    if (!component(args.conf.data()) || !component(args.cluster.data())
        || !component(args.shard.data()) || args.root[0] != '/') {
        log("skipped: invalid root/conf_dir/cluster/shard path");
        return false;
    }
    identity.cluster = args.cluster.data();
    identity.shard = args.shard.data();
    char path[PATH_MAX];
    const int length = std::snprintf(path, sizeof(path), "%s/%s/%s/%s/server.ini",
        args.root.data(), args.conf.data(), args.cluster.data(), args.shard.data());
    if (length < 0 || length >= static_cast<int>(sizeof(path))) return false;
    std::string source;
    if (!read_text(path, source)) {
        log("skipped: cannot read world ID from %s", path);
        return false;
    }
    bool shard = false, found = false;
    for (std::size_t begin = 0; begin < source.size();) {
        const auto end = source.find('\n', begin);
        auto line = source.substr(begin, end == std::string::npos ? end : end - begin);
        begin = end == std::string::npos ? source.size() : end + 1;
        line = trim(line.substr(0, line.find_first_of("#;")));
        if (line.empty()) continue;
        if (line.front() == '[' && line.back() == ']') {
            auto section = trim(line.substr(1, line.size() - 2));
            for (auto& c : section) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            shard = section == "SHARD";
            continue;
        }
        if (!shard) continue;
        const auto equal = line.find('=');
        if (equal == std::string::npos) continue;
        auto key = trim(line.substr(0, equal));
        for (auto& c : key) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (key != "id") continue;
        if (found || !world_id(trim(line.substr(equal + 1)), identity.world_id)) {
            log("skipped: duplicate/invalid numeric [SHARD] id in %s", path);
            return false;
        }
        found = true;
    }
    if (!found) log("skipped: explicit numeric [SHARD] id required in %s", path);
    return found;
}

bool parse_source(Plan& plan)
{
    bool global = false;
    World* world = nullptr;
    std::set<std::string> keys, ids;
    unsigned int line_number = 0;
    for (std::size_t begin = 0; begin < plan.source.size();) {
        ++line_number;
        const auto end = plan.source.find('\n', begin);
        auto line = plan.source.substr(begin, end == std::string::npos ? end : end - begin);
        begin = end == std::string::npos ? plan.source.size() : end + 1;
        line = trim(line.substr(0, line.find('#')));
        if (line.empty()) continue;
        bool valid = line.size() <= 4096;
        if (valid && line.front() == '[' && line.back() == ']') {
            const auto section = trim(line.substr(1, line.size() - 2));
            if (section == "global" && !global) {
                global = true;
                world = nullptr;
                keys.clear();
                continue;
            }
            std::string id;
            if (global && section.compare(0, 6, "world:") == 0
                && world_id(trim(section.substr(6)), id) && ids.insert(id).second
                && plan.worlds.size() < 256) {
                plan.worlds.emplace_back();
                world = &plan.worlds.back();
                world->id = id;
                keys.clear();
                continue;
            }
            valid = false;
        }
        const auto equal = line.find('=');
        valid = valid && global && equal != std::string::npos;
        const auto key = valid ? trim(line.substr(0, equal)) : "";
        const auto value = valid ? trim(line.substr(equal + 1)) : "";
        valid = valid && !value.empty() && keys.insert(key).second;
        unsigned long n = 0;
        if (valid && world == nullptr) {
            if (key == "enabled") valid = boolean(value, plan.enabled);
            else if (key == "isolation") valid = boolean(value, plan.isolation);
            else if (key == "exclusive_physical_cores") valid = boolean(value, plan.exclusive_cores);
            else if (key == "game_cpus") valid = parse_mask(value.c_str(), plan.game);
            else if (key == "housekeeping_cpus") valid = parse_mask(value.c_str(), plan.housekeeping);
            else if (key == "cluster") plan.cluster = value;
            else if (key == "monitor_interval_ms") {
                valid = number(value, n, 60000) && n >= 100;
                // Retired setting accepted in existing plans.
            } else valid = false;
        } else if (valid) {
            if (key == "main_cpu") {
                valid = number(value, n, CPU_SETSIZE - 1);
                world->main_cpu = static_cast<int>(n);
            } else if (key == "worker_cpus") valid = parse_mask(value.c_str(), world->workers);
            else if (key == "numa_node") {
                if (value == "auto") world->numa_node = -2;
                else if (value == "none") world->numa_node = -1;
                else {
                    valid = number(value, n, CPU_SETSIZE - 1);
                    world->numa_node = static_cast<int>(n);
                }
            } else if (key.compare(0, 12, "thread.name.") == 0
                       || key.compare(0, 14, "thread.prefix.") == 0
                       || key.compare(0, 13, "thread.index.") == 0) {
                log("ignoring retired CPU setting %s; all auxiliary threads use worker_cpus", key.c_str());
            } else valid = false;
        }
        if (!valid) {
            log("skipped: invalid/duplicate CPU setting at line %u", line_number);
            return false;
        }
    }
    if (!global) log("skipped: CPU plan requires a [global] section");
    return global;
}

bool validate(Plan& plan)
{
    std::string text;
    Mask online;
    if (!read_text("/sys/devices/system/cpu/online", text)
        || !parse_mask(text.c_str(), online)) {
        log("skipped: cannot read supported online CPU topology (CPU IDs must be below %d)", CPU_SETSIZE);
        return false;
    }
    if (!plan.game.count() || !plan.housekeeping.count()
        || plan.game.overlaps(plan.housekeeping) || !online.contains(plan.game)
        || !online.contains(plan.housekeeping) || plan.worlds.empty()) {
        log("skipped: nonempty/disjoint online game and housekeeping CPU sets required");
        return false;
    }
    if (plan.isolation) {
        for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu) {
            if (online.has(cpu) && !plan.game.has(cpu) && !plan.housekeeping.has(cpu)) {
                log("skipped: isolation requires every online CPU in game or housekeeping set");
                return false;
            }
        }
    }
    Mask reserved;
    for (auto& world : plan.worlds) {
        if (!plan.game.has(world.main_cpu) || !world.workers.count()
            || !plan.game.contains(world.workers)) {
            log("skipped: world=%s has missing/out-of-pool main_cpu or worker_cpus", world.id.c_str());
            return false;
        }
        Mask core;
        core.add(world.main_cpu);
        if (plan.exclusive_cores) {
            char path[PATH_MAX];
            std::snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/topology/thread_siblings_list", world.main_cpu);
            Mask siblings;
            if (!read_text(path, text) || !parse_mask(text.c_str(), siblings)) {
                log("skipped: cannot read physical-core siblings for CPU %d", world.main_cpu);
                return false;
            }
            for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu)
                if (siblings.has(cpu) && online.has(cpu)) core.add(cpu);
        }
        if (!plan.game.contains(core) || reserved.overlaps(core)) {
            log("skipped: world=%s main physical core overlaps another main/system CPU; include online SMT siblings in game_cpus", world.id.c_str());
            return false;
        }
        // Distinct main cores remain mandatory. Auxiliary placement is explicit
        // in worker masks, including intentional main-core sharing.
        for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu)
            if (core.has(cpu)) reserved.add(cpu);
        if (world.numa_node == -2) world.numa_node = cpu_node(world.main_cpu);
        if (world.numa_node >= 0) {
            char path[PATH_MAX];
            std::snprintf(path, sizeof(path), "/sys/devices/system/node/node%d", world.numa_node);
            if (access(path, F_OK) != 0) {
                log("skipped: world=%s NUMA node %d does not exist", world.id.c_str(), world.numa_node);
                return false;
            }
        }
    }
    for (const auto& world : plan.worlds) {
        const int node = cpu_node(world.main_cpu);
        bool remote = false;
        for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu) {
            if (world.workers.has(cpu) && node >= 0 && cpu_node(cpu) != node) remote = true;
        }
        if (remote) log("world=%s auxiliary CPU masks cross the main CPU's NUMA node; keeping explicit placement", world.id.c_str());
    }
    return true;
}

} // namespace

bool parse_mask(const char* input, Mask& mask)
{
    mask = {};
    const auto text = trim(input);
    if (text.empty()) return false;
    for (std::size_t begin = 0; begin < text.size();) {
        const auto end = text.find(',', begin);
        const auto part = trim(text.substr(begin, end == std::string::npos ? end : end - begin));
        const auto dash = part.find('-');
        unsigned long first = 0, last = 0;
        if (!number(trim(part.substr(0, dash)), first, CPU_SETSIZE - 1)) return false;
        last = first;
        if (dash != std::string::npos && !number(trim(part.substr(dash + 1)), last, CPU_SETSIZE - 1)) return false;
        if (last < first) return false;
        for (auto cpu = first; cpu <= last; ++cpu) {
            if (mask.has(static_cast<int>(cpu))) return false;
            mask.add(static_cast<int>(cpu));
        }
        if (end == std::string::npos) break;
        begin = end + 1;
        if (begin == text.size()) return false;
    }
    return mask.count() > 0;
}

bool read_text(const char* path, std::string& text, std::size_t limit)
{
    text.clear();
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    char block[4096];
    bool ok = true;
    for (;;) {
        const auto size = read(fd, block, sizeof(block));
        if (size < 0 && errno == EINTR) continue;
        if (size < 0) { ok = false; break; }
        if (size == 0) break;
        if (text.size() + static_cast<std::size_t>(size) > limit) { ok = false; break; }
        text.append(block, static_cast<std::size_t>(size));
    }
    close(fd);
    return ok;
}

bool write_text(const char* path, const std::string& text)
{
    const int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return false;
    ssize_t size;
    do { size = write(fd, text.data(), text.size()); } while (size < 0 && errno == EINTR);
    const int error = errno;
    const bool ok = size >= 0 && static_cast<std::size_t>(size) == text.size();
    close(fd);
    errno = error;
    return ok;
}

int cpu_node(int cpu)
{
    char path[PATH_MAX];
    std::snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d", cpu);
    DIR* dir = opendir(path);
    if (!dir) return -1;
    int node = -1;
    while (const auto* entry = readdir(dir)) {
        unsigned long n = 0;
        if (!std::strncmp(entry->d_name, "node", 4)
            && number(entry->d_name + 4, n, CPU_SETSIZE - 1)) { node = static_cast<int>(n); break; }
    }
    closedir(dir);
    return node;
}

bool load_plan(const char* path, Plan& plan, Identity& identity, std::size_t& selected)
{
    if (!read_text(path, plan.source) || plan.source.find('\0') != std::string::npos) {
        log("skipped: cannot read CPU plan %s (max 64 KiB, no NUL)", path);
        return false;
    }
    if (!parse_source(plan)) return false;
    if (!plan.enabled) { log("disabled by CPU plan"); return false; }
    if (!identify(identity)) return false;
    if (!plan.cluster.empty() && plan.cluster != identity.cluster) {
        log("skipped: cluster=%s does not match plan cluster=%s", identity.cluster.c_str(), plan.cluster.c_str());
        return false;
    }
    selected = plan.worlds.size();
    for (std::size_t i = 0; i < plan.worlds.size(); ++i)
        if (plan.worlds[i].id == identity.world_id) selected = i;
    if (selected == plan.worlds.size()) {
        log("skipped: world id=%s shard=%s has no CPU entry", identity.world_id.c_str(), identity.shard.c_str());
        return false;
    }
    return validate(plan);
}

} // namespace fl_server_patch::cpu
