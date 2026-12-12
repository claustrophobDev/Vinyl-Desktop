#include "app/Processes.h"

#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <iterator>
#include <set>
#include <vector>

#include "core/Text.h"

namespace processes {
namespace {

// служебные процессы винды в списке только мешают
bool boring(const std::string& exe) {
    static const char* list[] = {
        "system", "system idle process", "registry", "[system process]", "memory compression", "smss.exe", "csrss.exe", "wininit.exe",
        "services.exe", "lsass.exe", "winlogon.exe", "fontdrvhost.exe", "dwm.exe", "svchost.exe",
        "spoolsv.exe", "sihost.exe", "taskhostw.exe", "ctfmon.exe", "conhost.exe", "dllhost.exe",
        "runtimebroker.exe", "searchhost.exe", "startmenuexperiencehost.exe", "shellexperiencehost.exe",
        "textinputhost.exe", "lockapp.exe", "wudfhost.exe", "audiodg.exe", "memory compression",
        "securityhealthservice.exe", "wmiprvse.exe", "sppsvc.exe", "backgroundtaskhost.exe",
        "applicationframehost.exe", "sing-box.exe"
    };
    for (const char* item : list) {
        if (exe == item) return true;
    }
    return false;
}

// Ядра, которые запустили мы сами. Только по имени нельзя: такой же xray.exe может
// стоять у соседнего клиента, а только по родителю — браузер, открытый из Vinyl, тоже наш ребёнок.
bool ownCore(const std::string& exe, DWORD parent, DWORD self) {
    return parent == self && (exe == "sing-box.exe" || exe == "xray.exe");
}

// chrome.exe -> Chrome
std::wstring prettify(const std::string& exe) {
    std::string name = exe;
    size_t dot = name.rfind('.');
    if (dot != std::string::npos) name = name.substr(0, dot);
    if (name.empty()) return text::wide(exe);
    name[0] = (char)toupper((unsigned char)name[0]);
    return text::wide(name);
}

} // namespace

std::vector<std::string> allNames() {
    std::vector<std::string> out;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return out;

    std::set<std::string> seen;
    PROCESSENTRY32W entry = {};
    entry.dwSize = sizeof(entry);
    const DWORD self = GetCurrentProcessId();

    if (Process32FirstW(snapshot, &entry)) {
        do {
            std::string exe = text::lower(text::narrow(entry.szExeFile));
            // Свои ядра (sing-box, Xray рядом с ним) не чужой VPN-клиент.
            if (ownCore(exe, entry.th32ParentProcessID, self)) continue;
            if (exe.empty() || !seen.insert(exe).second) continue;
            out.push_back(exe);
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);

    std::sort(out.begin(), out.end());
    return out;
}

std::wstring describeFile(const std::wstring& path) {
    DWORD ignored = 0;
    const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &ignored);
    if (size == 0) return {};
    std::vector<BYTE> data(size);
    if (!GetFileVersionInfoW(path.c_str(), 0, size, data.data())) return {};
    struct Translation { WORD language; WORD codepage; };
    Translation* translations = nullptr;
    UINT length = 0;
    if (!VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation", reinterpret_cast<void**>(&translations), &length) ||
        length < sizeof(Translation)) return {};
    wchar_t key[64] = {};
    swprintf_s(key, L"\\StringFileInfo\\%04x%04x\\FileDescription", translations[0].language, translations[0].codepage);
    wchar_t* value = nullptr;
    if (!VerQueryValueW(data.data(), key, reinterpret_cast<void**>(&value), &length) || !value || length <= 1) return {};
    std::wstring out(value);
    while (!out.empty() && (out.back() == L' ' || out.back() == L'\0')) out.pop_back();
    // описание бывает длинной фразой, а бывает пустым "-": такие не берём
    if (out.size() < 2 || out.size() > 48) return {};
    return out;
}

std::vector<Item> running() {
    std::vector<Item> out;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return out;
    std::set<std::string> seen;
    PROCESSENTRY32W entry = {};
    entry.dwSize = sizeof(entry);
    const DWORD self = GetCurrentProcessId();
    if (Process32FirstW(snapshot, &entry)) {
        do {
            const std::string exe = text::lower(text::narrow(entry.szExeFile));
            // свои ядра в списке программ для маршрутов ни к чему
            if (ownCore(exe, entry.th32ParentProcessID, self)) continue;
            if (exe.empty() || boring(exe) || !seen.insert(exe).second) continue;
            Item item{ exe, prettify(exe), {} };
            // Путь даёт значок и человеческое название. Чужие службы путь не отдают
            // без прав — для них остаётся имя файла.
            if (HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID)) {
                wchar_t path[MAX_PATH * 2] = {};
                DWORD size = static_cast<DWORD>(std::size(path));
                if (QueryFullProcessImageNameW(process, 0, path, &size)) {
                    item.path.assign(path, size);
                    const std::wstring description = describeFile(item.path);
                    if (!description.empty()) item.title = description;
                }
                CloseHandle(process);
            }
            out.push_back(std::move(item));
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    std::sort(out.begin(), out.end(), [](const Item& a, const Item& b) {
        return text::lowerW(a.title) < text::lowerW(b.title);
    });
    return out;
}

} // namespace processes
