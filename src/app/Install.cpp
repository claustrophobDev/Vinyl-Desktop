#include "app/Install.h"

#include <windows.h>
#include <softpub.h>
#include <wintrust.h>
#include <shlobj.h>
#include <objbase.h>
#include <cstring>

#include "app/Autostart.h"
#include "app/Log.h"
#include "app/Paths.h"

namespace install {
namespace {

// пишем в HKCU, так не нужны права админа и запись не остается для других пользователей
const wchar_t* kUninstallKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Vinyl";
// Ссылки vinyl://import/... с кнопок "Добавить в Vinyl" на страницах подписок.
const wchar_t* kSchemeKey = L"Software\\Classes\\vinyl";

std::wstring schemeCommand() {
    return L"\"" + paths::exePath() + L"\" \"%1\"";
}

bool setString(HKEY key, const wchar_t* name, const std::wstring& value) {
    return RegSetValueExW(key, name, 0, REG_SZ,
                          reinterpret_cast<const BYTE*>(value.c_str()),
                          (DWORD)((value.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}

bool setDword(HKEY key, const wchar_t* name, DWORD value) {
    return RegSetValueExW(key, name, 0, REG_DWORD,
                          reinterpret_cast<const BYTE*>(&value), sizeof(value)) == ERROR_SUCCESS;
}

std::wstring programsDir() {
    wchar_t buf[MAX_PATH];
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_PROGRAMS, nullptr, SHGFP_TYPE_CURRENT, buf))) {
        return buf;
    }
    return std::wstring();
}

bool makeShortcut(const std::wstring& link, const std::wstring& target, const std::wstring& workDir) {
    IShellLinkW* shell = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_IShellLinkW, reinterpret_cast<void**>(&shell));
    if (FAILED(hr) || shell == nullptr) return false;

    bool ok = false;
    shell->SetPath(target.c_str());
    shell->SetWorkingDirectory(workDir.c_str());
    shell->SetDescription(L"Vinyl, VPN на sing-box");
    shell->SetIconLocation(target.c_str(), 0);

    IPersistFile* file = nullptr;
    if (SUCCEEDED(shell->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&file))) && file) {
        ok = SUCCEEDED(file->Save(link.c_str(), TRUE));
        file->Release();
    }
    shell->Release();
    return ok;
}

// сколько весит папка, винда показывает это в списке программ
DWORD folderSizeKb(const std::wstring& dir) {
    WIN32_FIND_DATAW item;
    HANDLE find = FindFirstFileW((dir + L"\\*").c_str(), &item);
    if (find == INVALID_HANDLE_VALUE) return 0;

    unsigned long long total = 0;
    do {
        std::wstring name = item.cFileName;
        if (name == L"." || name == L"..") continue;
        if (item.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            total += (unsigned long long)folderSizeKb(dir + L"\\" + name) * 1024ull;
        } else {
            total += ((unsigned long long)item.nFileSizeHigh << 32) | item.nFileSizeLow;
        }
    } while (FindNextFileW(find, &item));
    FindClose(find);
    return (DWORD)(total / 1024ull);
}

} // namespace

std::wstring shortcutPath() {
    std::wstring programs = programsDir();
    if (programs.empty()) return std::wstring();
    return programs + L"\\Vinyl.lnk";
}

bool isRegistered() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kUninstallKey, 0, KEY_READ, &key) != ERROR_SUCCESS) return false;

    // Обновляем сведения и после замены exe на новую версию в прежней папке.
    // RegGetValue гарантирует завершающий ноль даже для некорректной REG_SZ.
    const auto matches = [key](const wchar_t* name, const std::wstring& expected) {
        wchar_t value[MAX_PATH * 2] = {};
        DWORD size = sizeof(value);
        return RegGetValueW(key, nullptr, name, RRF_RT_REG_SZ, nullptr, value, &size) == ERROR_SUCCESS
            && expected == value;
    };
    const bool same = matches(L"InstallLocation", paths::exeDir())
        && matches(L"DisplayVersion", std::wstring(kVersion, kVersion + std::strlen(kVersion)));
    RegCloseKey(key);
    if (!same) return false;

    // Папку могли перенести: ссылки vinyl:// должны открывать именно этот exe.
    HKEY command = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, (std::wstring(kSchemeKey) + L"\\shell\\open\\command").c_str(), 0,
                      KEY_READ, &command) != ERROR_SUCCESS) return false;
    wchar_t value[MAX_PATH * 2] = {};
    DWORD size = sizeof(value);
    const bool scheme = RegGetValueW(command, nullptr, nullptr, RRF_RT_REG_SZ, nullptr, value, &size) == ERROR_SUCCESS &&
                        schemeCommand() == value;
    RegCloseKey(command);
    return scheme;
}

bool registerScheme() {
    HKEY root = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kSchemeKey, 0, nullptr, 0, KEY_WRITE, nullptr, &root, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    setString(root, nullptr, L"URL:Vinyl");
    setString(root, L"URL Protocol", L"");
    HKEY icon = nullptr;
    if (RegCreateKeyExW(root, L"DefaultIcon", 0, nullptr, 0, KEY_WRITE, nullptr, &icon, nullptr) == ERROR_SUCCESS) {
        setString(icon, nullptr, L"\"" + paths::exePath() + L"\",0");
        RegCloseKey(icon);
    }
    HKEY command = nullptr;
    bool ok = false;
    if (RegCreateKeyExW(root, L"shell\\open\\command", 0, nullptr, 0, KEY_WRITE, nullptr, &command, nullptr) == ERROR_SUCCESS) {
        ok = setString(command, nullptr, schemeCommand());
        RegCloseKey(command);
    }
    RegCloseKey(root);
    return ok;
}

bool registerApp() {
    std::wstring dir = paths::exeDir();
    std::wstring exe = paths::exePath();

    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kUninstallKey, 0, nullptr, 0,
                        KEY_WRITE, nullptr, &key, nullptr) != ERROR_SUCCESS) {
        return false;
    }

    setString(key, L"DisplayName", kDisplayName);
    setString(key, L"DisplayVersion", std::wstring(kVersion, kVersion + strlen(kVersion)));
    setString(key, L"Publisher", L"claustrophobDev");
    setString(key, L"DisplayIcon", exe);
    setString(key, L"InstallLocation", dir);
    setString(key, L"UninstallString", L"\"" + dir + L"\\uninstall.exe\"");
    setDword(key, L"NoModify", 1);
    setDword(key, L"NoRepair", 1);
    setDword(key, L"EstimatedSize", folderSizeKb(dir));
    RegCloseKey(key);

    std::wstring link = shortcutPath();
    if (!link.empty()) makeShortcut(link, exe, dir);
    if (!registerScheme()) applog::line("ссылки vinyl:// не прописались");
    return true;
}

bool unregisterApp() {
    std::wstring link = shortcutPath();
    if (!link.empty()) DeleteFileW(link.c_str());
    // задача автозапуска живет отдельно от нашей ветки реестра, иначе осталась бы
    // висеть в планировщике и пыталась запускать удаленную программу
    autostart::set(false);
    RegDeleteTreeW(HKEY_CURRENT_USER, kSchemeKey);
    return RegDeleteTreeW(HKEY_CURRENT_USER, kUninstallKey) == ERROR_SUCCESS;
}

void ensureRegistered() {
    if (isRegistered()) return;
    if (registerApp()) applog::line("программа прописана в системе");
    else applog::line("не получилось прописаться в системе, работаем как есть");
}

long signatureStatus(const std::wstring& path) {
    WINTRUST_FILE_INFO file = {};
    file.cbStruct = sizeof(file);
    file.pcwszFilePath = path.c_str();
    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    WINTRUST_DATA data = {};
    data.cbStruct = sizeof(data);
    data.dwUIChoice = WTD_UI_NONE;
    data.fdwRevocationChecks = WTD_REVOKE_NONE;
    data.dwUnionChoice = WTD_CHOICE_FILE;
    data.pFile = &file;
    data.dwStateAction = WTD_STATEACTION_VERIFY;
    data.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL;
    const LONG status = WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &action, &data);
    data.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &action, &data);
    return status;
}

} // namespace install
