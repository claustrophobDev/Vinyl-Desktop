#include "data/Storage.h"

#include <windows.h>

#include <fstream>
#include <sstream>
#include <algorithm>
#include <limits>
#include <set>

#include "app/Paths.h"
#include "core/Json.h"
#include "core/RoutingProfile.h"
#include "core/Text.h"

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
        if (!s.xray.empty()) o["xray"] = s.xray;
        if (!s.description.empty()) o["description"] = s.description;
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
        if (s.customName) o["customName"] = true;
        if (s.updateHours > 0) o["updateHours"] = s.updateHours;
        if (!s.supportUrl.empty()) o["supportUrl"] = s.supportUrl;
        if (!s.webPageUrl.empty()) o["webPageUrl"] = s.webPageUrl;
        if (!s.announce.empty()) o["announce"] = s.announce;
        if (!s.fallbackUrl.empty()) o["fallbackUrl"] = s.fallbackUrl;
        if (!s.renewUrl.empty()) o["renewUrl"] = s.renewUrl;
        if (!s.infoText.empty()) {
            o["infoColor"] = s.infoColor;
            o["infoText"] = s.infoText;
            o["infoButtonText"] = s.infoButtonText;
            o["infoButtonLink"] = s.infoButtonLink;
        }
        subs.push_back(o);
    }
    root["subscriptions"] = subs;

    Json routing = Json::object();
    routing["appMode"] = appModeKey(state.routing.appMode);
    routing["apps"] = state.routing.apps;
    routing["directDomains"] = state.routing.directDomains;
    routing["proxyDomains"] = state.routing.proxyDomains;
    routing["bypassBanks"] = state.routing.bypassBanks;
    routing["directRuSites"] = state.routing.directRuSites;
    routing["yamikoViaVpn"] = state.routing.yamikoViaVpn;
    Json profiles = Json::array();
    for (const RoutingProfile& profile : state.routing.profiles) profiles.push_back(::routing::toJson(profile));
    routing["profiles"] = profiles;
    routing["activeProfile"] = state.routing.activeProfile;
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
    settings["failover"] = state.settings.failover;
    if (!state.settings.relays.empty()) settings["relays"] = state.settings.relays;
    settings["theme"] = state.settings.theme;
    settings["themeMotion"] = state.settings.themeMotion;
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
            s.xray = str(o, "xray");
            s.description = str(o, "description");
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
            s.customName = boolean(o, "customName", false);
            s.updateHours = static_cast<int>(std::min(num(o, "updateHours"), 24ll * 30));
            s.supportUrl = str(o, "supportUrl");
            s.webPageUrl = str(o, "webPageUrl");
            s.announce = str(o, "announce");
            // Адреса и ссылки из файла проверяем заново: файл могли поправить руками.
            const std::string fallback = str(o, "fallbackUrl");
            if (fallback.rfind("https://", 0) == 0 || fallback.rfind("http://", 0) == 0) s.fallbackUrl = fallback;
            const std::string renew = str(o, "renewUrl");
            if (isOpenableLink(renew)) s.renewUrl = renew;
            s.infoText = str(o, "infoText");
            s.infoColor = str(o, "infoColor");
            s.infoButtonText = str(o, "infoButtonText");
            const std::string button = str(o, "infoButtonLink");
            if (isOpenableLink(button)) s.infoButtonLink = button;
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
        state.routing.yamikoViaVpn = boolean(r, "yamikoViaVpn", true);
        auto profiles = r.find("profiles");
        if (profiles != r.end() && profiles->is_array()) {
            for (const Json& item : *profiles) {
                RoutingProfile profile;
                if (!::routing::fromValue(item, profile)) continue;
                // имя — ключ профиля: повтор в файле не плодим
                const bool known = std::any_of(state.routing.profiles.begin(), state.routing.profiles.end(),
                                               [&profile](const RoutingProfile& p) { return p.name == profile.name; });
                if (!known) state.routing.profiles.push_back(std::move(profile));
            }
        }
        state.routing.activeProfile = str(r, "activeProfile");
        if (!state.routing.active()) state.routing.activeProfile.clear();
        siteModeFromKey(str(r, "siteMode"), state.routing.siteMode);
        if (r.contains("proxyDomains")) {
            state.routing.proxyDomains = strings(r, "proxyDomains");
        } else if (state.routing.siteMode == SiteMode::Only) {
            // До 1.12 список был общим. В режиме Only он означал "через VPN", и человек
            // собирал его именно так: переносим целиком, смысл каждой строки сохраняется.
            state.routing.proxyDomains = std::move(state.routing.directDomains);
            state.routing.directDomains.clear();
        }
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
        state.settings.failover = boolean(s, "failover", true);
        const auto relays = s.find("relays");
        if (relays != s.end() && relays->is_object()) {
            for (auto it = relays->begin(); it != relays->end(); ++it) {
                if (!it.value().is_string() || it.key().empty()) continue;
                auto relay = it.value().get<std::string>();
                if (!relay.empty() && it.key() != relay) state.settings.relays.emplace(it.key(), std::move(relay));
            }
        }
        // Ключ темы храним как есть, даже незнакомый: после отката версии и обратно
        // человек не теряет выбор. Мусор из правленого руками файла отбрасываем.
        const std::string theme = str(s, "theme", "original");
        const bool clean = !theme.empty() && theme.size() <= 32 &&
            std::all_of(theme.begin(), theme.end(), [](char ch) {
                return (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_';
            });
        state.settings.theme = clean ? theme : "original";
        state.settings.themeMotion = boolean(s, "themeMotion", true);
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

// Файл настроек мог побывать в Блокноте: тот сохраняет и с меткой UTF-8, и в «Юникоде»
// (UTF-16). Приводим всё к UTF-8, иначе разбор падает на первом же байте.
std::string decodeText(const std::string& raw) {
    auto fromWide = [](const wchar_t* data, int count) {
        if (count <= 0) return std::string();
        const int size = WideCharToMultiByte(CP_UTF8, 0, data, count, nullptr, 0, nullptr, nullptr);
        std::string out(static_cast<size_t>(std::max(0, size)), '\0');
        if (size > 0) WideCharToMultiByte(CP_UTF8, 0, data, count, out.data(), size, nullptr, nullptr);
        return out;
    };
    if (raw.size() >= 3 && raw.compare(0, 3, "\xEF\xBB\xBF") == 0) return raw.substr(3);
    const bool little = raw.size() >= 2 && raw[0] == '\xFF' && raw[1] == '\xFE';
    const bool big = raw.size() >= 2 && raw[0] == '\xFE' && raw[1] == '\xFF';
    if (!little && !big) return raw;
    std::wstring wide;
    wide.reserve((raw.size() - 2) / 2);
    for (size_t i = 2; i + 1 < raw.size(); i += 2) {
        const auto lo = static_cast<unsigned char>(raw[little ? i : i + 1]);
        const auto hi = static_cast<unsigned char>(raw[little ? i + 1 : i]);
        wide.push_back(static_cast<wchar_t>(lo | (hi << 8)));
    }
    return fromWide(wide.data(), static_cast<int>(wide.size()));
}

bool loadFrom(const std::wstring& path, AppState& out, std::string* why) {
    auto fail = [why](const char* reason) {
        if (why) *why = reason;
        return false;
    };
    std::ifstream in(path.c_str(), std::ios::binary);
    if (!in) return fail("Не удалось открыть файл");
    std::ostringstream buffer;
    buffer << in.rdbuf();
    const std::string text = decodeText(buffer.str());
    if (::text::trim(text).empty()) return fail("Файл пустой");
    Json root;
    try {
        root = Json::parse(text);
    } catch (const std::exception&) {
        return fail("Это не файл настроек Vinyl: внутри не JSON");
    }
    if (!root.is_object() || !parse(text, out)) {
        return fail("Это не файл настроек Vinyl: нет ни серверов, ни подписок, ни правил");
    }
    return true;
}

namespace {

enum class Read { Missing, Broken, Ok };

Read readState(const std::wstring& path, AppState& out) {
    std::ifstream in(path.c_str(), std::ios::binary);
    if (!in) return Read::Missing;
    std::ostringstream buffer;
    buffer << in.rdbuf();
    // Пустой или обнулённый файл — типичный след выключения питания посреди записи.
    return parse(buffer.str(), out) ? Read::Ok : Read::Broken;
}

std::wstring backupFile() { return paths::stateFile() + L".bak"; }

// Нечитаемый файл не удаляем: в нём может быть то, что человек захочет достать руками.
std::wstring setAside(const std::wstring& path) {
    SYSTEMTIME now = {};
    GetLocalTime(&now);
    wchar_t suffix[40] = {};
    swprintf_s(suffix, L".broken-%04d%02d%02d-%02d%02d%02d", now.wYear, now.wMonth, now.wDay,
               now.wHour, now.wMinute, now.wSecond);
    const std::wstring target = path + suffix;
    return MoveFileExW(path.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING) ? target : std::wstring();
}

bool writeDurably(const std::wstring& path, const std::string& body) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    bool ok = body.size() <= MAXDWORD &&
              WriteFile(file, body.data(), static_cast<DWORD>(body.size()), &written, nullptr) &&
              written == body.size();
    // Без сброса на диск NTFS переживает отключение питания с файлом нужной длины,
    // но из нулей. Переименование тогда заменило бы рабочие настройки мусором.
    ok = ok && FlushFileBuffers(file);
    CloseHandle(file);
    return ok;
}

} // namespace

LoadResult loadChecked() {
    LoadResult out;
    const std::wstring path = paths::stateFile();
    switch (readState(path, out.state)) {
    case Read::Ok:
        out.status = LoadStatus::Loaded;
        return out;
    case Read::Missing:
        // Основного файла нет, а копия есть: запись оборвалась между шагами замены.
        out.status = readState(backupFile(), out.state) == Read::Ok ? LoadStatus::Restored : LoadStatus::Fresh;
        if (out.status == LoadStatus::Fresh) out.state = AppState();
        return out;
    case Read::Broken:
        break;
    }
    out.setAside = setAside(path);
    out.state = AppState();
    out.status = readState(backupFile(), out.state) == Read::Ok ? LoadStatus::Restored : LoadStatus::Broken;
    if (out.status == LoadStatus::Broken) out.state = AppState();
    return out;
}

AppState load() {
    return loadChecked().state;
}

bool save(const AppState& state) {
    // пишем в соседний файл и переименовываем, чтобы при выключении света не остался обрезок
    const std::wstring target = paths::stateFile();
    const std::wstring temp = target + L".tmp";
    if (!writeDurably(temp, toJson(state))) {
        DeleteFileW(temp.c_str());
        return false;
    }
    // Прошлая версия уезжает в .bak одной операцией с заменой. Если основной файл потом
    // повредится, загрузка поднимет копию, а не начнёт с пустого списка.
    if (GetFileAttributesW(target.c_str()) != INVALID_FILE_ATTRIBUTES &&
        ReplaceFileW(target.c_str(), temp.c_str(), backupFile().c_str(),
                     REPLACEFILE_IGNORE_MERGE_ERRORS | REPLACEFILE_IGNORE_ACL_ERRORS, nullptr, nullptr)) {
        return true;
    }
    return MoveFileExW(temp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
}

} // namespace Storage
