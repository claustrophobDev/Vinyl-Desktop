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
#include "vpn/Tunnel.h"

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int cmdShow) {
    bool preview = false;   // отладочный запуск рядом с настоящим
    bool tray = false;      // так нас зовет автозапуск: окно не показываем
    bool connectNow = false;
    DWORD takeover = 0;     // pid экземпляра, который сейчас закрывается ради нас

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

    // Нас перезапустили с правами администратора. Старый экземпляр уже закрывается,
    // но мьютекс и туннель он отпустит не мгновенно, поэтому ждем.
    if (takeover != 0) {
        elevation::markRelaunched();
        HANDLE previous = OpenProcess(SYNCHRONIZE, FALSE, takeover);
        if (previous != nullptr) {
            WaitForSingleObject(previous, 10000);
            CloseHandle(previous);
        }
    }

    // второй экземпляр не запускаем, просто показываем уже открытое окно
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

    // Снимок машины в журнал. Отдельным потоком: опрос процессов и адаптеров занимает
    // доли секунды, но окно из-за них открываться позже не должно.
    std::thread probe([] { env::writeToLog(env::take()); });

    // в прошлый раз ядро могли прибить вместе с настройками прокси в системе
    sysproxy::restore();

    // поток снимка надо дождаться на любом выходе, иначе рантайм убьет процесс
    struct Joiner {
        std::thread& worker;
        ~Joiner() { if (worker.joinable()) worker.join(); }
    } joiner{ probe };

    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 1;

    // ярлык и запись в системе делаем сами, чтобы программа находилась поиском винды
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

    // снимок дописывается в журнал, закрывать журнал раньше нельзя
    probe.join();
    CoUninitialize();
    applog::line("выход");
    applog::close();
    if (once) CloseHandle(once);
    return 0;
}
