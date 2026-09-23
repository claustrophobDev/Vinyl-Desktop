#include "data/Models.h"

#include <algorithm>
#include <climits>

#include "core/Flags.h"
#include "core/Text.h"

const char* serverSortKey(ServerSort s) {
    switch (s) {
    case ServerSort::Default: return "DEFAULT";
    case ServerSort::Ping:    return "PING";
    case ServerSort::Name:    return "NAME";
    case ServerSort::Country: return "COUNTRY";
    }
    return "DEFAULT";
}

bool serverSortFromKey(const std::string& key, ServerSort& out) {
    if (key == "DEFAULT") { out = ServerSort::Default; return true; }
    if (key == "PING")    { out = ServerSort::Ping;    return true; }
    if (key == "NAME")    { out = ServerSort::Name;    return true; }
    if (key == "COUNTRY") { out = ServerSort::Country; return true; }
    return false;
}

void sortServers(const std::vector<Server>& servers, std::vector<size_t>& indexes, ServerSort mode,
                 const std::map<std::string, int>& pings, const std::set<std::string>& favorites) {
    auto starred = [&](size_t i) {
        return i < servers.size() && favorites.count(servers[i].id) > 0;
    };
    // не пинговали или сервер не ответил — такие всегда в конец, а не в начало
    auto pingOf = [&](size_t i) {
        if (i >= servers.size()) return INT_MAX;
        auto it = pings.find(servers[i].id);
        return (it == pings.end() || it->second <= 0) ? INT_MAX : it->second;
    };
    auto nameOf = [&](size_t i) {
        return i < servers.size() ? text::lower(servers[i].name) : std::string();
    };
    // без флага страна неизвестна, такие уходят вниз списка
    auto countryOf = [&](size_t i) {
        std::string code = i < servers.size() ? Flags::codeOf(servers[i].flag) : std::string();
        return code.empty() ? std::string("ÿ") : code;
    };

    // stable_sort: при равных ключах порядок остается тем, что прислала панель
    std::stable_sort(indexes.begin(), indexes.end(), [&](size_t a, size_t b) {
        if (starred(a) != starred(b)) return starred(a);
        switch (mode) {
        case ServerSort::Ping: {
            const int left = pingOf(a);
            const int right = pingOf(b);
            if (left != right) return left < right;
            return false;
        }
        case ServerSort::Name:
            return nameOf(a) < nameOf(b);
        case ServerSort::Country: {
            const std::string left = countryOf(a);
            const std::string right = countryOf(b);
            if (left != right) return left < right;
            return nameOf(a) < nameOf(b);
        }
        case ServerSort::Default:
            return false;
        }
        return false;
    });
}

const char* protocolLabel(Protocol p) {
    switch (p) {
    case Protocol::Vless:       return "VLESS";
    case Protocol::Vmess:       return "VMess";
    case Protocol::Trojan:      return "Trojan";
    case Protocol::Shadowsocks: return "Shadowsocks";
    case Protocol::Hysteria2:   return "Hysteria2";
    case Protocol::Tuic:        return "TUIC";
    case Protocol::WireGuard:   return "WireGuard";
    case Protocol::AnyTls:      return "AnyTLS";
    case Protocol::Hysteria:    return "Hysteria";
    }
    return "VLESS";
}

const char* protocolKey(Protocol p) {
    switch (p) {
    case Protocol::Vless:       return "VLESS";
    case Protocol::Vmess:       return "VMESS";
    case Protocol::Trojan:      return "TROJAN";
    case Protocol::Shadowsocks: return "SHADOWSOCKS";
    case Protocol::Hysteria2:   return "HYSTERIA2";
    case Protocol::Tuic:        return "TUIC";
    case Protocol::WireGuard:   return "WIREGUARD";
    case Protocol::AnyTls:      return "ANYTLS";
    case Protocol::Hysteria:    return "HYSTERIA";
    }
    return "VLESS";
}

bool protocolFromKey(const std::string& key, Protocol& out) {
    static const Protocol all[] = {
        Protocol::Vless, Protocol::Vmess, Protocol::Trojan, Protocol::Shadowsocks,
        Protocol::Hysteria2, Protocol::Tuic, Protocol::WireGuard,
        Protocol::AnyTls, Protocol::Hysteria
    };
    for (Protocol p : all) {
        if (key == protocolKey(p)) {
            out = p;
            return true;
        }
    }
    return false;
}

bool protocolIsUdp(Protocol p) {
    return p == Protocol::Hysteria2 || p == Protocol::Tuic || p == Protocol::WireGuard ||
           p == Protocol::Hysteria;
}

const char* appModeKey(AppMode m) {
    switch (m) {
    case AppMode::All:    return "ALL";
    case AppMode::Only:   return "ONLY";
    case AppMode::Except: return "EXCEPT";
    }
    return "ALL";
}

bool appModeFromKey(const std::string& key, AppMode& out) {
    if (key == "ALL")    { out = AppMode::All;    return true; }
    if (key == "ONLY")   { out = AppMode::Only;   return true; }
    if (key == "EXCEPT") { out = AppMode::Except; return true; }
    return false;
}

const char* dnsTitle(RemoteDns d) {
    switch (d) {
    case RemoteDns::Cloudflare: return "Cloudflare";
    case RemoteDns::Google:     return "Google";
    case RemoteDns::Quad9:      return "Quad9";
    case RemoteDns::Custom:     return "Свой DoH";
    }
    return "Cloudflare";
}

const char* dnsAddress(RemoteDns d) {
    switch (d) {
    case RemoteDns::Cloudflare: return "1.1.1.1";
    case RemoteDns::Google:     return "8.8.8.8";
    case RemoteDns::Quad9:      return "9.9.9.9";
    case RemoteDns::Custom:     return "";
    }
    return "1.1.1.1";
}

const char* siteModeKey(SiteMode m) {
    return m == SiteMode::Only ? "ONLY" : "BYPASS";
}

bool siteModeFromKey(const std::string& key, SiteMode& out) {
    if (key == "BYPASS") { out = SiteMode::Bypass; return true; }
    if (key == "ONLY")   { out = SiteMode::Only;   return true; }
    return false;
}

const char* transportKey(Transport t) {
    return t == Transport::Proxy ? "PROXY" : "TUNNEL";
}

bool transportFromKey(const std::string& key, Transport& out) {
    if (key == "TUNNEL") { out = Transport::Tunnel; return true; }
    if (key == "PROXY")  { out = Transport::Proxy;  return true; }
    return false;
}

const char* dnsKey(RemoteDns d) {
    switch (d) {
    case RemoteDns::Cloudflare: return "CLOUDFLARE";
    case RemoteDns::Google:     return "GOOGLE";
    case RemoteDns::Quad9:      return "QUAD9";
    case RemoteDns::Custom:     return "CUSTOM";
    }
    return "CLOUDFLARE";
}

bool dnsFromKey(const std::string& key, RemoteDns& out) {
    if (key == "CLOUDFLARE") { out = RemoteDns::Cloudflare; return true; }
    if (key == "GOOGLE")     { out = RemoteDns::Google;     return true; }
    if (key == "QUAD9")      { out = RemoteDns::Quad9;      return true; }
    if (key == "CUSTOM")     { out = RemoteDns::Custom;     return true; }
    return false;
}
