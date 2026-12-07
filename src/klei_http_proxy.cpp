#include "diagnostics.hpp"
#include "patch_locator.hpp"
#include "klei_http_proxy.hpp"
#include "klei_http_proxy_profile.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <strings.h>
#include <sys/mman.h>
#include <unistd.h>

namespace fl_server_patch {
namespace {
using Address = std::uintptr_t;
// CURLcode and CURLoption use the C enum ABI. Only pointer-valued options are
// used here; the original libcurl PLT remains responsible for symbol resolution.
using Setopt = int (*)(void*, int, ...);
constexpr int option_url = 10002, option_proxy = 10004, option_noproxy = 10177;
Setopt native_setopt = nullptr;
char proxy_url[768]{};

void skip(const char* reason)
{
    std::fprintf(stderr, "[fl_server_patch] klei-http-proxy-v1 skipped: %s\n", reason);
}

bool klei_host(const char* url, char (&host)[254], const char*& path)
{
    if (!url) return false;
    const char* begin = nullptr;
    if (strncasecmp(url, "https://", 8) == 0) begin = url + 8;
    else if (strncasecmp(url, "http://", 7) == 0) begin = url + 7;
    else return false;
    const auto authority_size = std::strcspn(begin, "/?#");
    if (!authority_size || std::memchr(begin, '@', authority_size)) return false;
    path = begin + authority_size;
    const char* colon = static_cast<const char*>(std::memchr(begin, ':', authority_size));
    std::size_t length = colon ? static_cast<std::size_t>(colon - begin) : authority_size;
    if (colon) {
        const char* end = begin + authority_size;
        if (colon + 1 == end) return false;
        unsigned int port = 0;
        for (const char* p = colon + 1; p < end; ++p) {
            if (*p < '0' || *p > '9' || port > 6553) return false;
            port = port * 10 + static_cast<unsigned int>(*p - '0');
        }
        if (!port || port > 65535) return false;
    }
    if (length && begin[length - 1] == '.') --length;
    if (!length || length >= sizeof(host)) return false;
    std::size_t label = 0;
    for (std::size_t i = 0; i < length; ++i) {
        const unsigned char c = static_cast<unsigned char>(begin[i]);
        if (c == '.') {
            if (!label || begin[i - 1] == '-') return false;
            label = 0;
        } else {
            if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
                  || (c >= '0' && c <= '9') || c == '-')) return false;
            if ((!label && c == '-') || ++label > 63) return false;
        }
        host[i] = static_cast<char>(c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c);
    }
    if (!label || begin[length - 1] == '-') return false;
    host[length] = '\0';
    constexpr const char* domains[] = {"klei.com", "kleientertainment.com", "klei.ca"};
    for (const char* domain : domains) {
        const auto size = std::strlen(domain);
        if (length >= size && std::memcmp(host + length - size, domain, size) == 0
            && (length == size || host[length - size - 1] == '.')) return true;
    }
    return false;
}

bool lobby_registration(const char* path)
{
    // Match only the native lobby publication lifecycle, not lobby reads or
    // region discovery. Query/fragment text is not part of the request path.
    const auto length = std::strcspn(path, "?#");
    constexpr const char* endpoints[] = {
        "/lobby/write", "/lobby/update", "/lobby/keepAlive", "/lobby/delete"
    };
    for (const char* endpoint : endpoints)
        if (length == std::strlen(endpoint) && std::memcmp(path, endpoint, length) == 0)
            return true;
    return false;
}

int set_request_url(void* handle, int option, const char* url)
{
    char host[254]{};
    const char* path = nullptr;
    if (option != option_url || !klei_host(url, host, path)) return native_setopt(handle, option, url);
    const bool direct = lobby_registration(path);
    // Empty CURLOPT_PROXY forces direct traffic even with environment proxies.
    int result = native_setopt(handle, option_proxy, direct ? "" : proxy_url);
    if (result == 0 && !direct) result = native_setopt(handle, option_noproxy, "");
    if (result != 0) {
        // The native initializer ignores setopt's return. Leave this fresh handle
        // without a URL so an option failure cannot silently send a matched
        // request directly. The existing multi backend reports transfer failure.
        (void)native_setopt(handle, option_url, static_cast<const char*>(nullptr));
        std::fprintf(stderr, "[fl_server_patch] klei-http-proxy-v1 option failure: "
                     "host=%s code=%d; request URL cleared\n", host, result);
        return result;
    }
    return native_setopt(handle, option, url);
}

Address relative(Address at, std::size_t displacement, std::size_t next)
{
    std::int32_t delta;
    std::memcpy(&delta, reinterpret_cast<const void*>(at + displacement), sizeof(delta));
    return static_cast<Address>(static_cast<std::intptr_t>(at + next) + delta);
}

bool executable(const dst::Image& image, Address at, std::size_t size)
{
    return at >= image.base && dst::mapped(image, at - image.base, size, PF_R | PF_X, PF_W);
}

Address locate(const dst::Image& image, Address& setopt)
{
    const auto found = dst::locator::unique(image, dst::locator::prepare(klei_proxy_profile::request_setup.bytes));
    if (!found) return 0;
    setopt = relative(found + klei_proxy_profile::url_call_offset, 1, 5);
    return found + klei_proxy_profile::url_call_offset;
}

bool displacement(Address site, Address target, std::int32_t& result)
{
    const auto value = static_cast<std::int64_t>(target) - static_cast<std::int64_t>(site + 5);
    if (value < std::numeric_limits<std::int32_t>::min()
        || value > std::numeric_limits<std::int32_t>::max()) return false;
    result = static_cast<std::int32_t>(value);
    return true;
}

unsigned char* allocate_relay(Address site, std::size_t page_size, std::int32_t& call_delta)
{
    const auto aligned = site - site % page_size;
    constexpr Address step = 16 * 1024 * 1024;
    for (Address i = 1; i <= 64; ++i) {
        for (unsigned direction = 0; direction < 2; ++direction) {
            const auto distance = i * step;
            if ((direction && aligned < distance + page_size)
                || (!direction && aligned > std::numeric_limits<Address>::max() - distance)) continue;
            const auto hint = direction ? aligned - distance : aligned + distance;
            auto* memory = mmap(reinterpret_cast<void*>(hint), page_size, PROT_READ | PROT_WRITE,
                                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (memory == MAP_FAILED) continue;
            if (displacement(site, reinterpret_cast<Address>(memory), call_delta))
                return static_cast<unsigned char*>(memory);
            munmap(memory, page_size);
        }
    }
    return nullptr;
}

void restore_pages(const Address* pages, std::size_t count, std::size_t size)
{
    for (std::size_t i = 0; i < count; ++i) {
        if (mprotect(reinterpret_cast<void*>(pages[i]), size, PROT_READ | PROT_EXEC) != 0) {
            std::fprintf(stderr, "[fl_server_patch] klei-http-proxy-v1 cannot restore RX; aborting startup\n");
            _exit(EXIT_FAILURE);
        }
    }
}
}

void install_klei_http_proxy(const dst::Image& image, const Config& config)
{
    if (!config.klei_http_proxy) return;
    if (config.klei_proxy_url[0] == '\0') { skip("proxy URL not configured"); return; }
    Address setopt = 0;
    const auto call = locate(image, setopt);
    if (!call) { skip("HTTP URL call signature missing or ambiguous"); return; }
    const long page_query = sysconf(_SC_PAGESIZE);
    if (page_query < 32) { skip("invalid page size"); return; }
    const auto page_size = static_cast<std::size_t>(page_query);
    std::int32_t delta;
    auto* relay = allocate_relay(call, page_size, delta);
    if (!relay) { skip("near relay allocation failed"); return; }
    constexpr unsigned char code[] = {0xf3,0x0f,0x1e,0xfa,0xff,0x25,0,0,0,0};
    std::memcpy(relay, code, sizeof(code));
    const auto callback = reinterpret_cast<Address>(&set_request_url);
    std::memcpy(relay + sizeof(code), &callback, sizeof(callback));
    __builtin___clear_cache(reinterpret_cast<char*>(relay), reinterpret_cast<char*>(relay + 18));
    if (mprotect(relay, page_size, PROT_READ | PROT_EXEC) != 0) {
        munmap(relay, page_size); skip("cannot seal relay"); return;
    }
    const auto first = call - call % page_size;
    const auto last = (call + 4) - (call + 4) % page_size;
    const Address pages[] = {first, last};
    const std::size_t count = first == last ? 1 : 2;
    for (std::size_t i = 0; i < count; ++i) {
        if (!executable(image, pages[i], page_size)) {
            munmap(relay, page_size); skip("call page outside RX segment"); return;
        }
    }
    std::size_t writable = 0;
    for (; writable < count; ++writable)
        if (mprotect(reinterpret_cast<void*>(pages[writable]), page_size,
                     PROT_READ | PROT_WRITE | PROT_EXEC) != 0) break;
    if (writable != count) {
        restore_pages(pages, writable, page_size);
        munmap(relay, page_size); skip("cannot make call pages writable"); return;
    }
    native_setopt = reinterpret_cast<Setopt>(setopt);
    std::memcpy(proxy_url, config.klei_proxy_url, sizeof(proxy_url));
    std::memcpy(reinterpret_cast<void*>(call + 1), &delta, sizeof(delta));
    __builtin___clear_cache(reinterpret_cast<char*>(call), reinterpret_cast<char*>(call + 5));
    restore_pages(pages, count, page_size);
    fl_server_patch::log_install("[fl_server_patch] klei-http-proxy-v1 installed: Klei HTTP URL routing enabled; lobby registration direct\n");
    // The native call uses this RX relay until process exit. Never log proxy
    // URLs (which can contain credentials), request paths, headers or payloads.
}
}
