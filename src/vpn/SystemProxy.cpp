#include "vpn/SystemProxy.h"

#include <windows.h>
#include <wininet.h>
#include <objbase.h>

#include <cwctype>
#include <stdexcept>
#include <utility>
#include <vector>

#include "app/Log.h"
#include "core/SingBoxConfig.h"
#include "core/Text.h"

namespace sysproxy {
namespace {

const wchar_t* kSettings = L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings";
// куда складываем то, что стояло в системе до нас
const wchar_t* kBackup = L"Software\\Vinyl";

bool readString(HKEY key, const wchar_t* name, std::wstring& value) {
    DWORD size = 0;
    DWORD type = 0;
    LONG result = RegQueryValueExW(key, name, nullptr, &type, nullptr, &size);
    if (result == ERROR_FILE_NOT_FOUND) { value.clear(); return true; }
    if (result != ERROR_SUCCESS || type != REG_SZ || size > 1024 * 1024) return false;
    std::vector<wchar_t> buffer(size / sizeof(wchar_t) + 1, L'\0');
    if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(buffer.data()), &size) != ERROR_SUCCESS) {
        return false;
    }
    value = buffer.data();
    return true;
}

bool readDword(HKEY key, const wchar_t* name, DWORD& value) {
    value = 0;
    DWORD size = sizeof(value);
    DWORD type = 0;
    const LONG result = RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(&value), &size);
    return result == ERROR_FILE_NOT_FOUND || (result == ERROR_SUCCESS && type == REG_DWORD && size == sizeof(value));
}

bool writeString(HKEY key, const wchar_t* name, const std::wstring& value) {
    return RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                          (DWORD)((value.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}

bool writeDword(HKEY key, const wchar_t* name, DWORD value) {
    return RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value)) == ERROR_SUCCESS;
}

bool removeValue(HKEY key, const wchar_t* name) {
    const LONG result = RegDeleteValueW(key, name);
    return result == ERROR_SUCCESS || result == ERROR_FILE_NOT_FOUND;
}

bool forget(HKEY backup) {
    // Сначала снимаем признак валидности: прерванная уборка не оживит старую сессию.
    if (!removeValue(backup, L"ProxySaved")) return false;
    removeValue(backup, L"ProxyEnable");
    removeValue(backup, L"ProxyServer");
    removeValue(backup, L"ProxyOverride");
    removeValue(backup, L"ProxyPort");
    removeValue(backup, L"ProxyRestoring");
    removeValue(backup, L"ProxySession");
    removeValue(backup, L"ProxyActivating");
    removeValue(backup, L"ProxyActivated");
    return true;
}

bool readCurrent(const std::wstring& path, Saved& out) {
    HKEY settings = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, KEY_READ, &settings) != ERROR_SUCCESS) return false;
    DWORD enabled = 0;
    const bool ok = readDword(settings, L"ProxyEnable", enabled) &&
                    readString(settings, L"ProxyServer", out.server) &&
                    readString(settings, L"ProxyOverride", out.skip);
    RegCloseKey(settings);
    out.enabled = enabled != 0;
    return ok;
}

bool readSaved(HKEY backup, Saved& out) {
    DWORD valid = 0, enabled = 0, port = 0, restoring = 0, activating = 0, activated = 0;
    const bool ok = readDword(backup, L"ProxySaved", valid) &&
                    readDword(backup, L"ProxyEnable", enabled) &&
                    readDword(backup, L"ProxyPort", port) &&
                    readDword(backup, L"ProxyRestoring", restoring) &&
                    readDword(backup, L"ProxyActivating", activating) &&
                    readDword(backup, L"ProxyActivated", activated) &&
                    readString(backup, L"ProxySession", out.session) &&
                    readString(backup, L"ProxyServer", out.server) &&
                    readString(backup, L"ProxyOverride", out.skip);
    out.valid = valid != 0;
    out.enabled = enabled != 0;
    out.port = static_cast<int>(port);
    out.restoring = restoring != 0;
    out.activating = activating != 0;
    out.activated = activated != 0;
    return ok;
}

bool validPort(int port) {
    return port >= SingBoxConfig::kProxyPort && port < SingBoxConfig::kProxyPort + SingBoxConfig::kPortRange;
}

bool belongs(const Saved& saved, const Session& session) {
    return saved.valid && validPort(session.port) && saved.port == session.port &&
           !session.id.empty() && saved.session == session.id;
}

struct Key {
    HKEY value = nullptr;
    ~Key() { if (value) RegCloseKey(value); }
};

std::wstring trimmed(const std::wstring& value) {
    size_t first = 0, last = value.size();
    while (first < last && iswspace(value[first])) ++first;
    while (last > first && iswspace(value[last - 1])) --last;
    return value.substr(first, last - first);
}

// винда ходит по старым настройкам до перезахода, если ее не толкнуть
void announce() {
    InternetSetOptionW(nullptr, INTERNET_OPTION_SETTINGS_CHANGED, nullptr, 0);
    InternetSetOptionW(nullptr, INTERNET_OPTION_REFRESH, nullptr, 0);
}

} // namespace

bool ours(const std::wstring& server, int ownedPort) {
    if (server.empty()) return false;
    size_t begin = 0;
    bool found = false;
    while (begin < server.size()) {
        const size_t end = server.find(L';', begin);
        std::wstring endpoint = trimmed(server.substr(begin, end == std::wstring::npos ? end : end - begin));
        if (endpoint.empty()) return false;
        const size_t protocol = endpoint.find(L'=');
        if (protocol != std::wstring::npos) endpoint = trimmed(endpoint.substr(protocol + 1));
        if (endpoint.starts_with(L"http://")) endpoint.erase(0, 7);
        bool match = false;
        const int first = ownedPort > 0 ? ownedPort : SingBoxConfig::kProxyPort;
        const int count = ownedPort > 0 ? 1 : SingBoxConfig::kPortRange;
        for (int i = 0; i < count; ++i) {
            if (endpoint == L"127.0.0.1:" + std::to_wstring(first + i)) { match = true; break; }
        }
        // Смешанную строку нельзя целиком заменить: чужая часть могла появиться
        // от политики организации или ручной настройки во время нашей работы.
        if (!match) return false;
        found = true;
        if (end == std::wstring::npos) break;
        begin = end + 1;
    }
    return found;
}

Plan plan(bool nowEnabled, const std::wstring& nowServer, const Saved& saved,
          int ownedPort) {
    Plan out;
    // Прокси выключен или стоит чужой — не наше дело. Человек мог прописать его сам,
    // пока мы не работали, и трогать это нельзя ни при каких обстоятельствах.
    const int port = ownedPort > 0 ? ownedPort : saved.port;
    if (!saved.valid || saved.session.empty() || saved.port != port || !validPort(port)) return out;
    const bool ownEndpoint = ours(nowServer, port);
    // После частичной записи endpoint мог уже стать прежним корпоративным, а
    // флаг ещё не восстановился. Продолжаем только доказанно начатый откат и
    // только на одном из двух ожидаемых адресов, не на новом чужом прокси.
    const bool unfinished = (saved.restoring || saved.activating) && (ownEndpoint || nowServer == saved.server);
    if (!unfinished && (!saved.activated || !nowEnabled || !ownEndpoint)) return out;

    if (!saved.enabled || (!saved.server.empty() && !ours(saved.server, port))) {
        out.action = Plan::Action::Restore;
        out.server = saved.server;
        out.skip = saved.skip;
        out.enabled = saved.enabled;
        return out;
    }
    out.action = Plan::Action::Clear;
    return out;
}

RegistryStore::RegistryStore() : RegistryStore(kSettings, kBackup, true) {}

RegistryStore::RegistryStore(std::wstring settings, std::wstring backup, bool notify)
    : settings_(std::move(settings)), backup_(std::move(backup)), notify_(notify) {}

RegistryStore RegistryStore::sandbox(const std::wstring& root) {
    const std::wstring prefix = L"Software\\Vinyl\\Tests\\";
    if (!root.starts_with(prefix) || root.size() == prefix.size()) throw std::invalid_argument("unsafe proxy test root");
    for (wchar_t ch : root.substr(prefix.size())) {
        if (!iswalnum(ch) && ch != L'-') throw std::invalid_argument("unsafe proxy test root");
    }
    return RegistryStore(root + L"\\Settings", root + L"\\Session", false);
}

Session RegistryStore::begin(int ownedPort) {
    if (!validPort(ownedPort)) return {};
    // Незавершённый предыдущий откат нельзя затереть новым снимком.
    Key previous;
    const LONG exists = RegOpenKeyExW(HKEY_CURRENT_USER, backup_.c_str(), 0, KEY_READ, &previous.value);
    if (exists == ERROR_SUCCESS) {
        Saved pending;
        if (!readSaved(previous.value, pending) || pending.valid) return {};
    } else if (exists != ERROR_FILE_NOT_FOUND) return {};
    Saved saved;
    if (!readCurrent(settings_, saved)) return {};
    if (saved.enabled && ours(saved.server, ownedPort)) return {};
    GUID guid = {};
    wchar_t id[40] = {};
    if (FAILED(CoCreateGuid(&guid)) || StringFromGUID2(guid, id, 40) == 0) return {};

    Key backup;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, backup_.c_str(), 0, nullptr, 0, KEY_SET_VALUE, nullptr,
                        &backup.value, nullptr) != ERROR_SUCCESS) return {};
    // Валидность ставим последней; до неё ядро и Vinyl не меняют Windows.
    const bool ok = writeDword(backup.value, L"ProxySaved", 0) &&
                    writeDword(backup.value, L"ProxyEnable", saved.enabled ? 1 : 0) &&
                    writeString(backup.value, L"ProxyServer", saved.server) &&
                    writeString(backup.value, L"ProxyOverride", saved.skip) &&
                    writeDword(backup.value, L"ProxyPort", static_cast<DWORD>(ownedPort)) &&
                    writeString(backup.value, L"ProxySession", id) &&
                    writeDword(backup.value, L"ProxyActivating", 0) &&
                    writeDword(backup.value, L"ProxyActivated", 0) &&
                    writeDword(backup.value, L"ProxyRestoring", 0) &&
                    writeDword(backup.value, L"ProxySaved", 1);
    return ok ? Session{ ownedPort, id } : Session{};
}

bool RegistryStore::activate(const Session& session) {
    Key backup;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, backup_.c_str(), 0, KEY_READ | KEY_SET_VALUE, &backup.value) != ERROR_SUCCESS) return false;
    Saved saved, current;
    if (!readSaved(backup.value, saved) || !belongs(saved, session) || !readCurrent(settings_, current)) return false;
    if (saved.activated) return current.enabled && ours(current.server, session.port);
    if (saved.activating || saved.restoring || current.enabled != saved.enabled ||
        current.server != saved.server || current.skip != saved.skip) return false;

    Key settings;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, settings_.c_str(), 0, KEY_SET_VALUE, &settings.value) != ERROR_SUCCESS) return false;
    // Стадия сохраняется до первой записи: rollback узнает и частично включённый
    // адрес. Ядро уже готово, поэтому назначение localhost не создаёт мёртвый прокси.
    const bool ok = writeDword(backup.value, L"ProxyActivating", 1) &&
                    writeString(settings.value, L"ProxyServer", L"127.0.0.1:" + std::to_wstring(session.port)) &&
                    writeString(settings.value, L"ProxyOverride", L"<local>") &&
                    writeDword(settings.value, L"ProxyEnable", 1) &&
                    writeDword(backup.value, L"ProxyActivated", 1) &&
                    writeDword(backup.value, L"ProxyActivating", 0);
    if (notify_) announce();
    return ok;
}

bool RegistryStore::restore(const Session& session) {
    const bool specified = session.port != 0 || !session.id.empty();
    if (specified && (!validPort(session.port) || session.id.empty())) return false;
    Key settings;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, settings_.c_str(), 0, KEY_READ | KEY_SET_VALUE, &settings.value) != ERROR_SUCCESS) return false;
    DWORD enabled = 0;
    std::wstring server;
    if (!readDword(settings.value, L"ProxyEnable", enabled) || !readString(settings.value, L"ProxyServer", server)) return false;

    Key backup;
    const LONG opened = RegOpenKeyExW(HKEY_CURRENT_USER, backup_.c_str(), 0, KEY_READ | KEY_SET_VALUE, &backup.value);
    if (opened != ERROR_SUCCESS) return opened == ERROR_FILE_NOT_FOUND;
    Saved saved;
    if (!readSaved(backup.value, saved)) return false;
    // Старый экземпляр или отложенный callback не должен закрыть новую сессию.
    if (session && saved.valid && !belongs(saved, session)) return false;

    const Plan what = plan(enabled != 0, server, saved, session.port);
    bool ok = true;
    switch (what.action) {
    case Plan::Action::Leave:
        break;
    case Plan::Action::Restore:
        // Сначала сохраняем факт отката и выключаем флаг. Если запись прервётся,
        // повторная попытка узнает уже возвращённый адрес и доведёт её до конца.
        ok = writeDword(backup.value, L"ProxyRestoring", 1) &&
             writeDword(settings.value, L"ProxyEnable", 0) &&
             (what.skip.empty() ? removeValue(settings.value, L"ProxyOverride") : writeString(settings.value, L"ProxyOverride", what.skip)) &&
             (what.server.empty() ? removeValue(settings.value, L"ProxyServer") : writeString(settings.value, L"ProxyServer", what.server)) &&
             writeDword(settings.value, L"ProxyEnable", what.enabled ? 1 : 0);
        if (ok) applog::line("вернули прежние настройки системного прокси");
        break;
    case Plan::Action::Clear:
        ok = writeDword(backup.value, L"ProxyRestoring", 1) &&
             writeDword(settings.value, L"ProxyEnable", 0) && removeValue(settings.value, L"ProxyServer");
        if (ok) applog::line("убрали за собой системный прокси, сохранённый адрес повреждён");
        break;
    }
    if (notify_ && what.action != Plan::Action::Leave) announce();
    // Чужие настройки уже стоят — также заканчиваем сессию, не трогая их.
    if (ok) ok = forget(backup.value);
    return ok;
}

Session begin(int port) { return RegistryStore().begin(port); }
bool activate(const Session& session) { return RegistryStore().activate(session); }
bool restore(const Session& session) { return RegistryStore().restore(session); }

} // namespace sysproxy
