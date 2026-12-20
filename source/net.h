#pragma once

// The console's HTTPS (net_switch.cpp): libcurl from devkitPro's switch-curl, TLS through the system's ssl service.
// Used by the Steam list fetch (steam_switch.cpp) and the updater (update_switch.cpp).
#include <string>
#include <vector>

namespace net {

// The console's internet connection (nifm), checked before anything is started.
bool online(std::string& why);

// Sockets and curl's global state, for the lifetime of the object only.
struct Session {
    bool ok = false;
    Session();
    ~Session();
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
};

// GET with redirects; true only on HTTP 200. headers: "Name: value" lines. max_bytes aborts a bigger body.
bool get(const std::string& url, std::string& body, std::string& why, const std::vector<std::string>& headers = {},
         size_t max_bytes = 16u << 20);

} // namespace net
