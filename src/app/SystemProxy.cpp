#include "app/SystemProxy.h"

#include <windows.h>
#include <wininet.h>

#include <string>

#include "app/Log.h"
#include "core/SingBoxConfig.h"

namespace sysproxy {
namespace {

const wchar_t* kKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings";

std::wstring readString(HKEY key, const wchar_t* name) {
    wchar_t buf[512] = {};
    DWORD size = sizeof(buf);
    DWORD type = 0;
    if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(buf), &size) != ERROR_SUCCESS) {
        return std::wstring();
    }
    if (type != REG_SZ) return std::wstring();
    return std::wstring(buf);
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

} // namespace

void clearIfOurs() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kKey, 0, KEY_READ | KEY_SET_VALUE, &key) != ERROR_SUCCESS) return;

    const std::wstring current = readString(key, L"ProxyServer");
    const bool enabled = readDword(key, L"ProxyEnable") != 0;

    // порт мог оказаться занят и ядро встало на соседний, поэтому смотрим весь диапазон
    bool ours = false;
    for (int i = 0; i < SingBoxConfig::kPortRange && !ours; i++) {
        const std::wstring probe = L"127.0.0.1:" + std::to_wstring(SingBoxConfig::kProxyPort + i);
        ours = current.find(probe) != std::wstring::npos;
    }

    if (enabled && ours) {
        DWORD off = 0;
        RegSetValueExW(key, L"ProxyEnable", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&off), sizeof(off));
        RegDeleteValueW(key, L"ProxyServer");
        applog::line("убрали за собой системный прокси, ядро не успело это сделать само");
        // без этого винда продолжает ходить по старым настройкам до перезахода
        InternetSetOptionW(nullptr, INTERNET_OPTION_SETTINGS_CHANGED, nullptr, 0);
        InternetSetOptionW(nullptr, INTERNET_OPTION_REFRESH, nullptr, 0);
    }
    RegCloseKey(key);
}

} // namespace sysproxy
