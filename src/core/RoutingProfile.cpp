#include "core/RoutingProfile.h"

#include <algorithm>

#include "core/Text.h"

namespace routing {
namespace {

constexpr size_t kMaxEntries = 20000;
constexpr size_t kMaxEntry = 512;

// В JSON Happ булевы значения бывают и строкой "true", и числом.
bool flag(const Json& node, const char* key, bool fallback) {
    auto it = node.find(key);
    if (it == node.end()) return fallback;
    if (it->is_boolean()) return it->get<bool>();
    if (it->is_number_integer()) return it->get<long long>() != 0;
    if (it->is_string()) {
        const std::string value = text::lower(text::trim(it->get<std::string>()));
        if (value == "true" || value == "1" || value == "yes") return true;
        if (value == "false" || value == "0" || value == "no") return false;
    }
    return fallback;
}

std::string str(const Json& node, const char* key) {
    auto it = node.find(key);
    if (it == node.end()) return std::string();
    if (it->is_string()) return text::trim(it->get<std::string>());
    if (it->is_number_integer()) return std::to_string(it->get<long long>());
    return std::string();
}

std::vector<std::string> list(const Json& node, const char* key) {
    std::vector<std::string> out;
    auto it = node.find(key);
    if (it == node.end() || !it->is_array()) return out;
    for (const Json& item : *it) {
        if (!item.is_string() || out.size() >= kMaxEntries) continue;
        const std::string value = text::trim(item.get<std::string>());
        if (value.empty() || value.size() > kMaxEntry || !text::isValidUtf8(value)) continue;
        if (std::find(out.begin(), out.end(), value) == out.end()) out.push_back(value);
    }
    return out;
}

bool httpUrl(const std::string& value) {
    const std::string lower = text::lower(value);
    return (text::startsWith(lower, "https://") || text::startsWith(lower, "http://")) && value.size() < 2048 &&
           std::none_of(value.begin(), value.end(), [](char c) { return static_cast<unsigned char>(c) <= ' '; });
}

std::string decodePayload(std::string payload) {
    payload = text::trim(payload);
    // ссылку могли закодировать процентами, пока она шла через чужую кнопку
    if (payload.find('%') != std::string::npos) payload = text::urlDecode(payload);
    while (!payload.empty() && payload.back() == '/') payload.pop_back();
    std::string decoded;
    if (!text::fromBase64(payload, decoded)) return std::string();
    return decoded;
}

void collect(const std::vector<std::string>& entries, const char* prefix, std::set<std::string>& out) {
    const std::string mark = prefix;
    for (const std::string& entry : entries) {
        const std::string lower = text::lower(entry);
        if (!text::startsWith(lower, mark)) continue;
        const std::string name = text::trim(lower.substr(mark.size()));
        if (!name.empty()) out.insert(name);
    }
}

std::string rules(size_t count) {
    const size_t tail = count % 100;
    const size_t last = count % 10;
    const char* word = (tail >= 11 && tail <= 14) ? "правил" : last == 1 ? "правило" : (last >= 2 && last <= 4) ? "правила" : "правил";
    return std::to_string(count) + " " + word;
}

} // namespace

bool isLink(const std::string& value) {
    return text::startsWith(text::lower(text::trim(value)), "happ://routing/");
}

bool parseLink(const std::string& value, Link& out) {
    out = Link{};
    const std::string link = text::trim(value);
    if (!isLink(link)) return false;
    const std::string rest = link.substr(std::string("happ://routing/").size());
    const std::string lower = text::lower(rest);
    if (lower == "off" || lower == "off/") {
        out.action = LinkAction::Off;
        return true;
    }
    std::string payload;
    if (text::startsWith(lower, "onadd/")) {
        out.action = LinkAction::Activate;
        payload = rest.substr(6);
    } else if (text::startsWith(lower, "add/")) {
        out.action = LinkAction::Add;
        payload = rest.substr(4);
    } else {
        return false;
    }
    const std::string json = decodePayload(payload);
    if (json.empty() || !fromJson(json, out.profile)) {
        out = Link{};
        return false;
    }
    return true;
}

std::vector<std::string> findLinks(const std::string& body) {
    std::vector<std::string> out;
    auto scan = [&out](const std::string& content) {
        for (const std::string& raw : text::split(content, '\n')) {
            const std::string line = text::trim(raw);
            if (isLink(line) && std::find(out.begin(), out.end(), line) == out.end()) out.push_back(line);
        }
    };
    const std::string raw = text::trim(body);
    scan(raw);
    if (out.empty()) {
        std::string decoded;
        if (text::fromBase64(raw, decoded)) scan(decoded);
    }
    return out;
}

bool fromJson(const std::string& json, RoutingProfile& out) {
    const Json root = Json::parse(json, nullptr, false);
    return fromValue(root, out);
}

bool fromValue(const Json& root, RoutingProfile& out) {
    if (root.is_discarded() || !root.is_object()) return false;
    // Профиль узнаём по его полям: случайный JSON профилем не считаем.
    static const char* const known[] = { "GlobalProxy", "DirectSites", "DirectIp", "ProxySites", "ProxyIp",
                                         "BlockSites", "BlockIp", "Geositeurl", "Geoipurl", "RouteOrder" };
    if (std::none_of(std::begin(known), std::end(known), [&root](const char* key) { return root.contains(key); })) {
        return false;
    }
    RoutingProfile profile;
    profile.name = text::sanitizeUtf8(str(root, "Name"));
    if (profile.name.size() > 64) profile.name = text::sanitizeUtf8(profile.name.substr(0, 64));
    if (profile.name.empty()) profile.name = "Маршруты";
    profile.globalProxy = flag(root, "GlobalProxy", true);

    const std::string orderValue = text::lower(str(root, "RouteOrder"));
    profile.routeOrder = "block-proxy-direct";
    {
        std::vector<std::string> parts = text::split(orderValue, '-');
        std::vector<std::string> sorted = parts;
        std::sort(sorted.begin(), sorted.end());
        if (sorted == std::vector<std::string>{ "block", "direct", "proxy" }) profile.routeOrder = orderValue;
    }
    const std::string strategy = str(root, "DomainStrategy");
    if (strategy == "AsIs" || strategy == "IPOnDemand" || strategy == "IPIfNonMatch") profile.domainStrategy = strategy;

    const std::string geosite = str(root, "Geositeurl");
    const std::string geoip = str(root, "Geoipurl");
    profile.geositeUrl = httpUrl(geosite) ? geosite : kDefaultGeosite;
    profile.geoipUrl = httpUrl(geoip) ? geoip : kDefaultGeoip;

    profile.directSites = list(root, "DirectSites");
    profile.proxySites = list(root, "ProxySites");
    profile.blockSites = list(root, "BlockSites");
    profile.proxyIp = list(root, "ProxyIp");
    profile.blockIp = list(root, "BlockIp");
    if (root.contains("DirectIp")) {
        profile.directIp = list(root, "DirectIp");
    } else {
        // как у профиля Happ по умолчанию: локальные сети напрямую
        profile.directIp = { "10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16", "169.254.0.0/16", "224.0.0.0/4",
                             "255.255.255.255" };
    }

    auto hosts = root.find("DnsHosts");
    if (hosts != root.end() && hosts->is_object()) {
        for (auto& [name, value] : hosts->items()) {
            if (!value.is_string() || profile.dnsHosts.size() >= 256) continue;
            const std::string host = text::lower(text::trim(name));
            const std::string address = text::trim(value.get<std::string>());
            if (!host.empty() && text::isIp(address)) profile.dnsHosts[host] = address;
        }
    }

    auto updated = root.find("LastUpdated");
    if (updated != root.end()) {
        if (updated->is_number_integer()) profile.lastUpdated = updated->get<long long>();
        else if (updated->is_string()) profile.lastUpdated = text::toLong(text::trim(updated->get<std::string>()), 0);
    }
    profile.subscriptionId = str(root, "VinylSubscription");
    out = std::move(profile);
    return true;
}

Json toJson(const RoutingProfile& profile) {
    Json out = Json::object();
    out["Name"] = profile.name;
    out["GlobalProxy"] = profile.globalProxy ? "true" : "false";
    out["RouteOrder"] = profile.routeOrder;
    out["DomainStrategy"] = profile.domainStrategy;
    out["Geositeurl"] = profile.geositeUrl;
    out["Geoipurl"] = profile.geoipUrl;
    out["DirectSites"] = profile.directSites;
    out["DirectIp"] = profile.directIp;
    out["ProxySites"] = profile.proxySites;
    out["ProxyIp"] = profile.proxyIp;
    out["BlockSites"] = profile.blockSites;
    out["BlockIp"] = profile.blockIp;
    out["DnsHosts"] = profile.dnsHosts;
    out["LastUpdated"] = std::to_string(profile.lastUpdated);
    if (!profile.subscriptionId.empty()) out["VinylSubscription"] = profile.subscriptionId;
    return out;
}

std::set<std::string> geositeCategories(const RoutingProfile& profile) {
    std::set<std::string> out;
    collect(profile.directSites, "geosite:", out);
    collect(profile.proxySites, "geosite:", out);
    collect(profile.blockSites, "geosite:", out);
    return out;
}

std::set<std::string> geoipCodes(const RoutingProfile& profile) {
    std::set<std::string> out;
    collect(profile.directIp, "geoip:", out);
    collect(profile.proxyIp, "geoip:", out);
    collect(profile.blockIp, "geoip:", out);
    out.erase("private");   // локальные сети ядро знает и без базы
    return out;
}

std::vector<std::string> order(const RoutingProfile& profile) {
    std::vector<std::string> parts = text::split(text::lower(profile.routeOrder), '-');
    std::vector<std::string> sorted = parts;
    std::sort(sorted.begin(), sorted.end());
    if (sorted != std::vector<std::string>{ "block", "direct", "proxy" }) return { "block", "proxy", "direct" };
    return parts;
}

std::string summary(const RoutingProfile& profile) {
    const size_t direct = profile.directSites.size() + profile.directIp.size();
    const size_t proxy = profile.proxySites.size() + profile.proxyIp.size();
    const size_t block = profile.blockSites.size() + profile.blockIp.size();
    std::string out = profile.globalProxy ? "Всё через VPN" : "Всё напрямую";
    if (profile.globalProxy && direct > 0) out += ", напрямую — " + rules(direct);
    if (!profile.globalProxy && proxy > 0) out += ", через VPN — " + rules(proxy);
    if (profile.globalProxy && proxy > 0) out += ", через VPN — " + rules(proxy);
    if (!profile.globalProxy && direct > 0) out += ", напрямую — " + rules(direct);
    if (block > 0) out += ", блокировка — " + rules(block);
    return out;
}

} // namespace routing
