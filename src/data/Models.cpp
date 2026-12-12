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

std::string serverBaseName(const std::string& name) {
    // Слова, которыми провайдеры помечают транспорт и резерв. Убираем их только целым
    // словом: «WS» из «NEWS» трогать нельзя. Эмодзи и кириллица — граница слова.
    static const char* const kMarks[] = { "xhttp", "xmc", "hy2s", "hysteria2", "hy2", "grpc", "ws", "reality",
                                          "reserve", "backup", "Резерв", "резерв", "РЕЗЕРВ", "\xF0\x9F\x9B\x9F" /* 🛟 */ };
    auto isWord = [](unsigned char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
    };
    // Регистр меняем только у латиницы и побайтно: позиции в строках должны совпадать.
    std::string lowered = name;
    for (char& c : lowered) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    std::string out;
    size_t i = 0;
    while (i < name.size()) {
        bool removed = false;
        for (const char* mark : kMarks) {
            const size_t length = std::char_traits<char>::length(mark);
            if (lowered.compare(i, length, mark) != 0) continue;
            const bool ascii = isWord(static_cast<unsigned char>(mark[0]));
            const bool startsWord = i == 0 || !isWord(static_cast<unsigned char>(name[i - 1]));
            const bool endsWord = i + length >= name.size() || !isWord(static_cast<unsigned char>(name[i + length]));
            if (ascii && !(startsWord && endsWord)) continue;
            i += length;
            removed = true;
            break;
        }
        if (!removed) out.push_back(name[i++]);
    }
    // лишние пробелы после вырезанного слова
    std::string squeezed;
    for (char c : out) {
        if (c == ' ' && (squeezed.empty() || squeezed.back() == ' ')) continue;
        squeezed.push_back(c);
    }
    return text::trim(squeezed);
}

namespace {

struct ServerOrigin {
    std::string host;
    std::vector<std::string> addresses;
    std::string subscription;
    std::string name;

    bool sharesAddressWith(const ServerOrigin& other) const {
        if (host.empty() || other.host.empty()) {
            return !name.empty() && subscription == other.subscription && name == other.name;
        }
        if (host == other.host) return true;
        const auto hasAddress = [&](const std::string& address) {
            return address == other.host ||
                   std::find(other.addresses.begin(), other.addresses.end(), address) != other.addresses.end();
        };
        return std::find(other.addresses.begin(), other.addresses.end(), host) != other.addresses.end() ||
               std::any_of(addresses.begin(), addresses.end(), hasAddress);
    }
};

ServerOrigin serverOrigin(const Server& server, const ServerAddresses& addresses) {
    ServerOrigin origin;
    origin.host = text::lower(text::trim(server.host));
    auto it = addresses.find(origin.host);
    if (!origin.host.empty() && origin.host.back() == '.') origin.host.pop_back();
    if (it == addresses.end()) it = addresses.find(origin.host);
    if (it != addresses.end()) origin.addresses = it->second;
    origin.subscription = server.subscriptionId;
    origin.name = serverBaseName(server.name);
    return origin;
}

} // namespace

std::vector<size_t> failoverOrder(const std::vector<Server>& servers, const Server& primary,
                                  const std::map<std::string, int>& pings, size_t limit,
                                  const ServerAddresses& addresses) {
    if (limit == 0) return {};
    struct Candidate {
        size_t index;
        int ping;
        bool sibling;
        ServerOrigin origin;
        bool selected = false;
    };
    const ServerOrigin primaryOrigin = serverOrigin(primary, addresses);
    std::vector<Candidate> candidates;
    for (size_t i = 0; i < servers.size(); ++i) {
        const Server& server = servers[i];
        if (server.id == primary.id || !server.unsupported.empty() || server.protocol == Protocol::WireGuard) continue;
        if (!server.link.empty() && server.link == primary.link) continue;
        ServerOrigin origin = serverOrigin(server, addresses);
        auto measured = pings.find(server.id);
        const int ping = measured == pings.end() ? 0 : measured->second;
        const bool sibling = origin.sharesAddressWith(primaryOrigin) ||
            (!origin.name.empty() && origin.name == primaryOrigin.name &&
             origin.subscription == primaryOrigin.subscription);
        if (ping < 0 && !sibling) continue;
        if (ping == 0 && !sibling &&
            (origin.host.empty() || origin.subscription != primaryOrigin.subscription)) continue;
        candidates.push_back({ i, ping, sibling, std::move(origin) });
    }
    std::stable_sort(candidates.begin(), candidates.end(), [](const Candidate& left, const Candidate& right) {
        const auto rank = [](const Candidate& candidate) {
            if (candidate.ping > 0) return candidate.sibling ? 0 : 1;
            return candidate.ping == 0 ? 2 : 3;
        };
        if (rank(left) != rank(right)) return rank(left) < rank(right);
        return left.ping > 0 && left.ping < right.ping;
    });

    std::vector<size_t> out;
    std::vector<const ServerOrigin*> picked = { &primaryOrigin };
    std::set<std::string> links;
    auto append = [&](Candidate& candidate) {
        const std::string& link = servers[candidate.index].link;
        if (candidate.selected || (!link.empty() && !links.insert(link).second)) return false;
        out.push_back(candidate.index);
        candidate.selected = true;
        return true;
    };

    // При отказе адреса разные транспорты на нём могут перестать отвечать одновременно.
    for (Candidate& candidate : candidates) {
        if (out.size() >= limit) break;
        if (candidate.ping < 0) break;
        const bool sharedAddress = std::any_of(picked.begin(), picked.end(), [&](const ServerOrigin* origin) {
            return candidate.origin.sharesAddressWith(*origin);
        });
        if (!sharedAddress && append(candidate)) picked.push_back(&candidate.origin);
    }
    for (Candidate& candidate : candidates) {
        if (out.size() >= limit) break;
        append(candidate);
    }
    return out;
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

bool isOpenableLink(const std::string& url) {
    std::string lower;
    lower.reserve(url.size());
    for (char c : url) {
        // управляющие символы и пробелы в ссылке — признак склейки, такое не открываем
        if (static_cast<unsigned char>(c) <= 0x20 || c == 0x7F || c == '"' || c == '\\') return false;
        lower.push_back(static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c));
    }
    if (lower.size() > 2048) return false;
    for (const char* scheme : { "https://", "http://", "tg://" }) {
        const size_t length = std::char_traits<char>::length(scheme);
        if (lower.compare(0, length, scheme) == 0 && lower.size() > length) return true;
    }
    return false;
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
