#include "app/Elevation.h"

#include <windows.h>
#include <shellapi.h>

#include "app/Log.h"
#include "app/Paths.h"

namespace elevation {
namespace {

bool gRelaunched = false;

} // namespace

bool isElevated() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;

    TOKEN_ELEVATION info = {};
    DWORD size = 0;
    const bool ok = GetTokenInformation(token, TokenElevation, &info, sizeof(info), &size) != 0;
    CloseHandle(token);
    return ok && info.TokenIsElevated != 0;
}

bool relaunch(const std::wstring& extraArgs) {
    // Свой pid отдаем новому процессу: он подождет, пока мы отпустим мьютекс и туннель,
    // иначе два экземпляра подерутся за адаптер и одиночный запуск.
    std::wstring args = L"--takeover " + std::to_wstring(GetCurrentProcessId());
    if (!extraArgs.empty()) args += L" " + extraArgs;

    const std::wstring exe = paths::exePath();
    const std::wstring dir = paths::exeDir();

    SHELLEXECUTEINFOW info = {};
    info.cbSize = sizeof(info);
    info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    info.lpVerb = L"runas";
    info.lpFile = exe.c_str();
    info.lpParameters = args.c_str();
    info.lpDirectory = dir.c_str();
    info.nShow = SW_SHOWNORMAL;

    if (!ShellExecuteExW(&info)) {
        const DWORD code = GetLastError();
        if (code == ERROR_CANCELLED) applog::line("в правах администратора отказано");
        else applog::line("не удалось перезапуститься с правами, ошибка " + std::to_string(code));
        return false;
    }
    if (info.hProcess) CloseHandle(info.hProcess);
    applog::line("перезапускаемся с правами администратора");
    return true;
}

void markRelaunched() { gRelaunched = true; }

bool relaunched() { return gRelaunched; }

} // namespace elevation
