#include "data/Storage.h"

#include <windows.h>

#include <fstream>
#include <sstream>
#include <algorithm>
#include <limits>
#include <set>

#include "app/Paths.h"
#include "core/Json.h"

namespace Storage {
namespace {

std::string str(const Json& json, const char* key, const char* fallback = "") {
    auto it = json.find(key);
    if (it == json.end() || !it->is_string()) return fallback;
    return it->get<std::string>();
}

long long num(const Json& json, const char* key) {
    auto it = json.find(key);
    if (it == json.end() || !it->is_number_integer()) return 0;
    if (it->is_number_unsigned()) {
        const auto value = it->get<unsigned long long>();
        return value > static_cast<unsigned long long>(LLONG_MAX) ? LLONG_MAX : static_cast<long long>(value);
    }
    return std::max(0ll, it->get<long long>());
}

bool boolean(const Json& json, const char* key, bool fallback) {
    auto it = json.find(key);
    if (it == json.end() || !it->is_boolean()) return fallback;
    return it->get<bool>();
}

std::vector<std::string> strings(const Json& json, const char* key) {
    std::vector<std::string> out;
    auto it = json.find(key);
    if (it == json.end() || !it->is_array()) return out;
    for (const Json& item : *it) {
        if (item.is_string() && !item.get<std::string>().empty()) out.push_back(item.get<std::string>());
    }
    return out;
}

} // namespace

std::string toJson(const AppState& state) {
    Json root = Json::object();
    root["version"] = 1;
    root["selectedId"] = state.selectedId;
    root["lastConnectedId"] = state.lastConnectedId;
    root["favorites"] = std::vector<std::string>(state.favorites.begin(), state.favorites.end());

    Json servers = Json::array();
    for (const Server& s : state.servers) {
        Json o = Json::object();
        o["id"] = s.id;
        o["name"] = s.name;
        o["protocol"] = protocolKey(s.protocol);
        o["host"] = s.host;
        o["port"] = s.port;
        o["link"] = s.link;
        o["flag"] = s.flag;
        if (!s.subscriptionId.empty()) o["subscriptionId"] = s.subscriptionId;
        if (!s.unsupported.empty()) o["unsupported"] = s.unsupported;
        servers.push_back(o);
    }
    root["servers"] = servers;

    Json subs = Json::array();
    for (const Subscription& s : state.subscriptions) {
        Json o = Json::object();
        o["id"] = s.id;
        o["name"] = s.name;
        o["url"] = s.url;
        o["updatedAt"] = s.updatedAt;
        o["upload"] = s.uploadBytes;
        o["download"] = s.downloadBytes;
        o["total"] = s.totalBytes;
        o["expireAt"] = s.expireAt;
        subs.push_back(o);
    }
    root["subscriptions"] = subs;

    Json routing = Json::object();
    routing["appMode"] = appModeKey(state.routing.appMode);
    routing["apps"] = state.routing.apps;
    routing["directDomains"] = state.routing.directDomains;
    routing["bypassBanks"] = state.routing.bypassBanks;
    routing["directRuSites"] = state.routing.directRuSites;
    routing["siteMode"] = siteModeKey(state.routing.siteMode);
    root["routing"] = routing;

    Json settings = Json::object();
    settings["transport"] = transportKey(state.settings.transport);
    settings["sort"] = serverSortKey(state.settings.sort);
    settings["ipv6"] = state.settings.ipv6;
    settings["dns"] = dnsKey(state.settings.dns);
    settings["customDnsUrl"] = state.settings.customDnsUrl;
    settings["outboundInterface"] = state.settings.outboundInterface;
    settings["autoConnect"] = state.settings.autoConnect;
    settings["killSwitch"] = state.settings.killSwitch;
    root["settings"] = settings;

    return root.dump(2);
}

AppState fromJson(const std::string& text) {
    AppState state;
    Json root;
    try {
        root = Json::parse(text);
    } catch (const std::exception&) {
        return state;
    }
    if (!root.is_object()) return state;

    auto serversIt = root.find("servers");
    std::set<std::string> serverIds;
    if (serversIt != root.end() && serversIt->is_array()) {
        for (const Json& o : *serversIt) {
            if (!o.is_object()) continue;
            Server s;
            Protocol protocol;
            if (!protocolFromKey(str(o, "protocol"), protocol)) continue;
            s.id = str(o, "id");
            s.link = str(o, "link");
            if (s.id.empty() || s.link.empty() || !serverIds.insert(s.id).second) continue;
            s.name = str(o, "name");
            s.protocol = protocol;
            s.host = str(o, "host");
            const long long port = num(o, "port");
            s.port = port <= 65535 ? static_cast<int>(port) : 0;
            s.flag = str(o, "flag", "\xF0\x9F\x8C\x90");
            s.subscriptionId = str(o, "subscriptionId");
            s.unsupported = str(o, "unsupported");
            state.servers.push_back(s);
        }
    }

    auto subsIt = root.find("subscriptions");
    std::set<std::string> subscriptionIds;
    if (subsIt != root.end() && subsIt->is_array()) {
        for (const Json& o : *subsIt) {
            if (!o.is_object()) continue;
            Subscription s;
            s.id = str(o, "id");
            s.url = str(o, "url");
            if (s.id.empty() || s.url.empty() || !subscriptionIds.insert(s.id).second) continue;
            s.name = str(o, "name");
            s.updatedAt = num(o, "updatedAt");
            s.uploadBytes = num(o, "upload");
            s.downloadBytes = num(o, "download");
            s.totalBytes = num(o, "total");
            s.expireAt = num(o, "expireAt");
            state.subscriptions.push_back(s);
        }
    }

    auto routingIt = root.find("routing");
    if (routingIt != root.end() && routingIt->is_object()) {
        const Json& r = *routingIt;
        appModeFromKey(str(r, "appMode"), state.routing.appMode);
        state.routing.apps = strings(r, "apps");
        state.routing.directDomains = strings(r, "directDomains");
        state.routing.bypassBanks = boolean(r, "bypassBanks", true);
        state.routing.directRuSites = boolean(r, "directRuSites", false);
        siteModeFromKey(str(r, "siteMode"), state.routing.siteMode);
    }

    auto settingsIt = root.find("settings");
    if (settingsIt != root.end() && settingsIt->is_object()) {
        const Json& s = *settingsIt;
        transportFromKey(str(s, "transport"), state.settings.transport);
        serverSortFromKey(str(s, "sort"), state.settings.sort);
        state.settings.ipv6 = boolean(s, "ipv6", false);
        dnsFromKey(str(s, "dns"), state.settings.dns);
        state.settings.customDnsUrl = str(s, "customDnsUrl");
        state.settings.outboundInterface = str(s, "outboundInterface");
        state.settings.autoConnect = boolean(s, "autoConnect", false);
        state.settings.killSwitch = boolean(s, "killSwitch", false);
    }

    std::string selected = str(root, "selectedId", kAutoServerId);
    if (selected == kAutoServerId || serverIds.count(selected)) state.selectedId = selected;

    // сервер мог исчезнуть из подписки, тогда и помнить нечего
    const std::string last = str(root, "lastConnectedId");
    if (serverIds.count(last)) state.lastConnectedId = last;

    // Звездочки держим только для тех серверов, что реально есть: иначе файл
    // пухнет от id серверов, которые панель выкинула год назад.
    for (const std::string& id : strings(root, "favorites")) {
        if (serverIds.count(id)) state.favorites.insert(id);
    }
    return state;
}

bool parse(const std::string& text, AppState& out) {
    Json root;
    try {
        root = Json::parse(text);
    } catch (const std::exception&) {
        return false;
    }
    if (!root.is_object()) return false;

    // Чужой json бывает и валидным. Наш узнаем по тому, что в нем есть хоть что-то
    // из знакомых разделов, иначе человек молча затрет свои настройки пустотой.
    const bool ours = root.contains("servers") || root.contains("subscriptions") ||
                      root.contains("routing") || root.contains("settings");
    if (!ours) return false;

    out = fromJson(text);
    return true;
}

bool saveTo(const AppState& state, const std::wstring& path) {
    std::ofstream out(path.c_str(), std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out << toJson(state);
    out.close();
    return (bool)out;
}

bool loadFrom(const std::wstring& path, AppState& out) {
    std::ifstream in(path.c_str(), std::ios::binary);
    if (!in) return false;
    std::ostringstream buffer;
    buffer << in.rdbuf();
    return parse(buffer.str(), out);
}

AppState load() {
    std::ifstream in(paths::stateFile().c_str(), std::ios::binary);
    if (!in) return AppState();
    std::ostringstream buffer;
    buffer << in.rdbuf();
    return fromJson(buffer.str());
}

bool save(const AppState& state) {
    // пишем в соседний файл и переименовываем, чтобы при выключении света не остался обрезок
    std::wstring target = paths::stateFile();
    std::wstring temp = target + L".tmp";
    {
        std::ofstream out(temp.c_str(), std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out << toJson(state);
        out.close();
        if (!out) return false;
    }
    return MoveFileExW(temp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
}

} // namespace Storage
