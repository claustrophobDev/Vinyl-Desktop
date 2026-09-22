#include "vpn/SystemProxy.h"

#include <windows.h>
#include <wininet.h>

#include "app/Log.h"
#include "core/SingBoxConfig.h"
#include "core/Text.h"

namespace sysproxy {
namespace {

const wchar_t* kSettings = L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings";
// куда складываем то, что стояло в системе до нас
const wchar_t* kBackup = L"Software\\Vinyl";

std::wstring readString(HKEY key, const wchar_t* name) {
    wchar_t buffer[512] = {};
    DWORD size = sizeof(buffer);
    DWORD type = 0;
    if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(buffer), &size) != ERROR_SUCCESS) {
        return std::wstring();
    }
    return type == REG_SZ ? std::wstring(buffer) : std::wstring();
}

DWORD readDword(HKEY key, const wchar_t* name) {
    DWORD value = 0;
    DWORD size = sizeof(value);
    DWORD type = 0;
    if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(&value), &size) != ERROR_SUCCESS) {
        return 0;
    }
    return type == REG_DWORD ? value : 0;
}

void writeString(HKEY key, const wchar_t* name, const std::wstring& value) {
    RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                   (DWORD)((value.size() + 1) * sizeof(wchar_t)));
}

void writeDword(HKEY key, const wchar_t* name, DWORD value) {
    RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
}

// винда ходит по старым настройкам до перезахода, если ее не толкнуть
void announce() {
    InternetSetOptionW(nullptr, INTERNET_OPTION_SETTINGS_CHANGED, nullptr, 0);
    InternetSetOptionW(nullptr, INTERNET_OPTION_REFRESH, nullptr, 0);
}

} // namespace

bool ours(const std::wstring& server) {
    for (int i = 0; i < SingBoxConfig::kPortRange; i++) {
        const std::wstring probe = L"127.0.0.1:" + std::to_wstring(SingBoxConfig::kProxyPort + i);
        if (server.find(probe) != std::wstring::npos) return true;
    }
    return false;
}

Plan plan(bool nowEnabled, const std::wstring& nowServer, const Saved& saved) {
    Plan out;
    // Прокси выключен или стоит чужой — не наше дело. Человек мог прописать его сам,
    // пока мы не работали, и трогать это нельзя ни при каких обстоятельствах.
    if (!nowEnabled || !ours(nowServer)) return out;

    if (saved.valid && saved.enabled && !saved.server.empty()) {
        out.action = Plan::Action::Restore;
        out.server = saved.server;
        out.skip = saved.skip;
        return out;
    }
    out.action = Plan::Action::Clear;
    return out;
}

void remember() {
    HKEY settings = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kSettings, 0, KEY_READ, &settings) != ERROR_SUCCESS) return;
    Saved saved;
    saved.enabled = readDword(settings, L"ProxyEnable") != 0;
    saved.server = readString(settings, L"ProxyServer");
    saved.skip = readString(settings, L"ProxyOverride");
    RegCloseKey(settings);

    // Наш же адрес запоминать нельзя: так мы сохранили бы прокси от прошлого запуска
    // и потом честно его вернули.
    if (saved.enabled && ours(saved.server)) return;

    HKEY backup = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kBackup, 0, nullptr, 0, KEY_SET_VALUE, nullptr,
                        &backup, nullptr) != ERROR_SUCCESS) {
        return;
    }
    writeDword(backup, L"ProxyEnable", saved.enabled ? 1 : 0);
    writeString(backup, L"ProxyServer", saved.server);
    writeString(backup, L"ProxyOverride", saved.skip);
    writeDword(backup, L"ProxySaved", 1);
    RegCloseKey(backup);

    if (saved.enabled) applog::line("запомнили прокси системы: " + text::narrow(saved.server));
}

void restore() {
    HKEY settings = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kSettings, 0, KEY_READ | KEY_SET_VALUE, &settings) != ERROR_SUCCESS) {
        return;
    }

    const bool enabled = readDword(settings, L"ProxyEnable") != 0;
    const std::wstring server = readString(settings, L"ProxyServer");

    Saved saved;
    HKEY backup = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kBackup, 0, KEY_READ, &backup) == ERROR_SUCCESS) {
        saved.valid = readDword(backup, L"ProxySaved") != 0;
        saved.enabled = readDword(backup, L"ProxyEnable") != 0;
        saved.server = readString(backup, L"ProxyServer");
        saved.skip = readString(backup, L"ProxyOverride");
        RegCloseKey(backup);
    }

    const Plan what = plan(enabled, server, saved);
    switch (what.action) {
    case Plan::Action::Leave:
        RegCloseKey(settings);
        return;
    case Plan::Action::Restore:
        writeDword(settings, L"ProxyEnable", 1);
        writeString(settings, L"ProxyServer", what.server);
        if (what.skip.empty()) RegDeleteValueW(settings, L"ProxyOverride");
        else writeString(settings, L"ProxyOverride", what.skip);
        applog::line("вернули прокси системы: " + text::narrow(what.server));
        break;
    case Plan::Action::Clear:
        writeDword(settings, L"ProxyEnable", 0);
        RegDeleteValueW(settings, L"ProxyServer");
        applog::line("убрали за собой системный прокси, ядро не успело это сделать само");
        break;
    }
    announce();
    RegCloseKey(settings);
}

} // namespace sysproxy
