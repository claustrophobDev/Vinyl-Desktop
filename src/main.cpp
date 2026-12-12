#include <windows.h>
#include <shellapi.h>

#include <string>
#include <thread>
#include <utility>

#include "ui/MainWindow.h"
#include "app/Elevation.h"
#include "app/Env.h"
#include "app/Install.h"
#include "app/Log.h"
#include "app/Paths.h"
#include "app/Updater.h"
#include "vpn/SystemProxy.h"
#include "vpn/Tunnel.h"

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int cmdShow) {
    bool preview = false;   // отладочный запуск рядом с настоящим
    bool tray = false;      // так нас зовет автозапуск: окно не показываем
    bool connectNow = false;
    bool deckSetup = false;
    bool deckPrompt = false;
    DWORD takeover = 0;     // pid экземпляра, который сейчас закрывается ради нас
    // мы — новая версия из папки обновления: заменить файлы программы и уйти
    std::wstring applyTo;
    DWORD applyAfter = 0;
    std::wstring link;
    std::wstring runOnce;

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; argv != nullptr && i < argc; i++) {
        const std::wstring arg = argv[i];
        if (arg == L"--preview") preview = true;
        else if (arg == L"--tray") tray = true;
        else if (arg == L"--connect") connectNow = true;
        else if (arg == L"--deck-setup") deckSetup = true;
        else if (arg == L"--deck-prompt") deckPrompt = true;
        else if (arg == L"--run-once" && i + 1 < argc) runOnce = argv[++i];
        else if (arg == L"--takeover" && i + 1 < argc) takeover = (DWORD)_wtoi(argv[++i]);
        else if (arg == L"--apply-update" && i + 2 < argc) {
            applyTo = argv[++i];
            applyAfter = (DWORD)_wtoi(argv[++i]);
        }
        // браузер открывает нас ссылкой с кнопки "Добавить в Vinyl"
        else if (_wcsnicmp(arg.c_str(), L"vinyl://", 8) == 0) link = arg;
    }
    if (argv) LocalFree(argv);

    // Установщик обновления не открывает окно и не берёт мьютекс: старая версия ещё
    // закрывается, а запускать он будет уже обновлённую.
    if (!applyTo.empty()) return updater::apply(applyTo, applyAfter, connectNow);
    if (deckSetup) return install::deckSetup(deckPrompt);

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
            // Ссылку отдаём уже запущенному Vinyl: второй экземпляр жить не должен.
            if (!link.empty()) {
                COPYDATASTRUCT data = {};
                data.dwData = MainWindow::kLinkMessage;
                data.cbData = static_cast<DWORD>((link.size() + 1) * sizeof(wchar_t));
                data.lpData = const_cast<wchar_t*>(link.c_str());
                DWORD_PTR result = 0;
                SendMessageTimeoutW(prev, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&data), SMTO_ABORTIFHUNG, 5000, &result);
            }
            // разрешаем ему вытащить окно наверх: сами мы сейчас на переднем плане
            DWORD owner = 0;
            GetWindowThreadProcessId(prev, &owner);
            AllowSetForegroundWindow(owner);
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
    if (!preview) {
        install::ensureRegistered();
        install::launchDeckSetup(!tray && runOnce.empty());
    }

    MainWindow win;
    if (!win.create(inst, !preview && runOnce.empty(), !preview)) {
        MessageBoxW(nullptr, L"Не удалось создать окно", L"Vinyl", MB_ICONERROR);
        return 1;
    }
    win.show(tray ? SW_HIDE : cmdShow);
    if (!runOnce.empty()) win.startRunOnce(std::move(runOnce));
    else if (connectNow) win.startConnect();
    if (!link.empty()) win.handleLink(link);

    // Цикл ждёт сразу и ввод, и место под кадр анимации в swap chain. Ввод не стоит в
    // очереди за кадром: поток окна никогда не спит в ожидании развёртки. Таймаут —
    // страховка на случай, если драйвер так и не отпустит кадр: тогда рисуем по нему.
    MSG msg = {};
    bool running = true;
    while (running) {
        HANDLE frame = win.frameWaitable();
        const DWORD handles = frame ? 1 : 0;
        const DWORD result = MsgWaitForMultipleObjectsEx(handles, handles ? &frame : nullptr, handles ? 250 : INFINITE,
                                                         QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        for (int count = 0; count < 64 && PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE); ++count) {
            if (msg.message == WM_QUIT) {
                running = false;
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (running && frame && frame == win.frameWaitable() &&
            (result == WAIT_OBJECT_0 || result == WAIT_TIMEOUT)) win.frameReady();
    }

    // снимок дописывается в журнал, закрывать журнал раньше нельзя
    probe.join();
    CoUninitialize();
    applog::line("выход");
    applog::close();
    if (once) CloseHandle(once);
    return 0;
}
