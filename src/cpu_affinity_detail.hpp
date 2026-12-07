#pragma once

#include <sched.h>
#include <sys/types.h>
#include <limits.h>
#include <string>
#include <vector>

namespace fl_server_patch::cpu {

struct Mask {
    cpu_set_t bits{};
    bool has(int cpu) const { return cpu >= 0 && cpu < CPU_SETSIZE && CPU_ISSET(cpu, &bits); }
    void add(int cpu) { CPU_SET(cpu, &bits); }
    int count() const { return CPU_COUNT(&bits); }
    bool contains(const Mask& other) const;
    bool overlaps(const Mask& other) const;
    bool operator==(const Mask& other) const { return CPU_EQUAL(&bits, &other.bits); }
    std::string text() const;
};

struct World {
    std::string id;
    int main_cpu = -1;
    Mask workers;
    int numa_node = -2; // -2 = main CPU's node, -1 = do not change memory policy.
};
struct Plan {
    bool enabled = true;
    bool isolation = false;
    bool exclusive_cores = true;
    std::string cluster;
    Mask game, housekeeping;
    std::vector<World> worlds;
    std::string source; // Exact plan agreement prevents live, conflicting reconfiguration.
};
struct Identity {
    std::string cluster, shard, world_id;
};
struct Lease {
    int directory = -1;
    int world_lock = -1;
    int group = -1;
    int origin = -1;
    pid_t owner = 0;
    bool isolated = false;
    bool owns_plan = false;
    std::size_t selected = 0;
};

bool parse_mask(const char* text, Mask& mask);
bool read_text(const char* path, std::string& text, std::size_t limit = 65536);
bool write_text(const char* path, const std::string& text);
void log(const char* format, ...) __attribute__((format(printf, 1, 2)));
bool load_plan(const char* path, Plan& plan, Identity& identity, std::size_t& selected);
bool acquire_lease(const Plan& plan, std::size_t selected, Lease& lease);
void release_lease(Lease& lease);
bool isolation_valid(const Plan& plan, const Lease& lease);
int cpu_node(int cpu);

} // namespace fl_server_patch::cpu
