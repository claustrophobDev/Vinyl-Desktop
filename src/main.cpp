#include <windows.h>
#include <shellapi.h>

#include <string>
#include <thread>

#include "ui/MainWindow.h"
#include "app/Elevation.h"
#include "app/Env.h"
#include "app/Install.h"
#include "app/Log.h"
#include "app/Paths.h"
#include "vpn/SystemProxy.h"

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int cmdShow) {
    bool preview = false;
    bool tray = false;
    bool connectNow = false;
    DWORD takeover = 0;

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; argv != nullptr && i < argc; i++) {
        const std::wstring arg = argv[i];
        if (arg == L"--preview") preview = true;
        else if (arg == L"--tray") tray = true;
        else if (arg == L"--connect") connectNow = true;
        else if (arg == L"--takeover" && i + 1 < argc) takeover = (DWORD)_wtoi(argv[++i]);
    }
    if (argv) LocalFree(argv);

    // При повышении прав ждём, пока прежний процесс освободит мьютекс и туннель.
    if (takeover != 0) {
        elevation::markRelaunched();
        HANDLE previous = OpenProcess(SYNCHRONIZE, FALSE, takeover);
        if (previous != nullptr) {
            WaitForSingleObject(previous, 10000);
            CloseHandle(previous);
        }
    }

    HANDLE once = CreateMutexW(nullptr, TRUE, preview ? L"VinylDesktopPreview" : L"VinylDesktopSingleInstance");
    if (once && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND prev = FindWindowW(L"VinylMainWindow", nullptr);
        if (prev) {
            ShowWindow(prev, IsIconic(prev) ? SW_RESTORE : SW_SHOW);
            SetForegroundWindow(prev);
        }
        CloseHandle(once);
        return 0;
    }

    paths::ensureDataDir();
    applog::open();
    applog::line(tray ? "запуск в трее" : "запуск");

    std::jthread probe([] { env::writeToLog(env::take()); });

    // Восстанавливаем настройки прокси после аварийного завершения.
    sysproxy::restore();

    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 1;

    if (!preview) install::ensureRegistered();

    MainWindow win;
    if (!win.create(inst, !preview)) {
        MessageBoxW(nullptr, L"Не удалось создать окно", L"Vinyl", MB_ICONERROR);
        return 1;
    }
    win.show(tray ? SW_HIDE : cmdShow);
    if (connectNow) win.startConnect();

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    // Дожидаемся записи диагностики перед закрытием журнала.
    probe.join();
    CoUninitialize();
    applog::line("выход");
    applog::close();
    if (once) CloseHandle(once);
    return 0;
}
