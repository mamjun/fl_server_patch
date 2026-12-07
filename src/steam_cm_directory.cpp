#include "steam_cm_directory.hpp"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <pthread.h>
#include <spawn.h>
#include <sys/wait.h>

namespace fl_server_patch::cm_directory {
namespace {
const char* filename(SteamCmRegion region)
{
    return region == SteamCmRegion::shanghai ? "shanghai" : "hongkong";
}
std::string cache_path(SteamCmRegion region)
{
    const char* home = std::getenv("HOME");
    if (!home || *home != '/') return {};
    return std::string(home) + "/.cache/fl_server_patch/cm-" + filename(region);
}

// The dedicated server needs no Python development libraries. Run the HTTPS
// request and JSON parser in the system interpreter, outside the Steam job.
constexpr char refresh_script[] = R"PY(
import json, os, re, sys, tempfile, urllib.request
path, region = sys.argv[1:]
shanghai = region == 'shanghai'
directory = 'api.steamchina.com' if shanghai else 'api.steampowered.com'
city = r'(?:sha|pvg)' if shanghai else r'hkg'
url = 'https://' + directory + '/ISteamDirectory/GetCMListForConnect/v1/?cellid=168&maxcount=500&format=json'
with urllib.request.urlopen(url, timeout=10) as response:
    rows = json.load(response)['response']['serverlist']
entries = {}
for row in rows:
    dc, host = row.get('dc', ''), row.get('endpoint', '')
    if row.get('type') != 'websockets' or not re.fullmatch(city + r'[0-9]*', dc):
        continue
    if re.fullmatch(r'[a-z0-9.-]+\.(steamchina\.com|steamserver\.net):[0-9]{1,5}', host):
        entries[host] = dc
if not entries:
    sys.exit('Steam directory returned no preferred CM endpoints')
parent = os.path.dirname(path)
os.makedirs(parent, mode=0o700, exist_ok=True)
with tempfile.NamedTemporaryFile(mode='w', dir=parent, delete=False) as output:
    tmp = output.name
    try:
        for host, dc in entries.items():
            print(dc, host, file=output)
        output.close()
        os.replace(tmp, path)
    finally:
        if os.path.exists(tmp): os.unlink(tmp)
)PY";

void refresh(SteamCmRegion region)
{
    auto path = cache_path(region);
    if (path.empty()) return;
    const char* args[] = {"python3", "-I", "-c", refresh_script, path.c_str(), filename(region), nullptr};
    // In particular do not preload the game patch or its bundled libraries into Python.
    char system_path[] = "PATH=/usr/bin:/bin";
    char* env[] = {system_path, nullptr};
    pid_t pid;
    int err = posix_spawn(&pid, "/usr/bin/python3", nullptr, nullptr, const_cast<char**>(args), env);
    int status = -1;
    if (!err) {
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    }
    std::fprintf(stderr, "[fl_server_patch] CM %s directory refresh %s\n", filename(region),
                 !err && status == 0 ? "saved" : "failed");
}
void* refresh_both(void*)
{
    refresh(SteamCmRegion::shanghai);
    refresh(SteamCmRegion::hongkong);
    return nullptr;
}
} // namespace

std::vector<Node> cached_nodes(SteamCmRegion region)
{
    std::ifstream file(cache_path(region));
    std::vector<Node> nodes;
    Node node;
    while (nodes.size() < 32 && file >> node.dc >> node.host)
        nodes.push_back(node);
    if (!nodes.empty()) return nodes;
    // Official directory snapshot from 212. DNS resolves the current address.
    if (region == SteamCmRegion::shanghai)
        return {{"cmp2-sha1.steamchina.com:27019", "sha1"}, {"cmp1-sha1.steamchina.com:443", "sha1"}};
    return {{"cmp3-hkg1.steamserver.net:27021", "hkg1"}, {"cmp1-hkg1.steamserver.net:27022", "hkg1"}};
}

void refresh_after_connect()
{
    pthread_t thread;
    if (pthread_create(&thread, nullptr, refresh_both, nullptr) == 0) pthread_detach(thread);
}
} // namespace fl_server_patch::cm_directory
