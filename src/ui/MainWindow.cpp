#include "ui/MainWindow.h"
#include "ui/Theme.h"

#include "app/Autostart.h"
#include "app/Elevation.h"
#include "app/Log.h"
#include "app/Paths.h"
#include "app/Install.h"
#include "app/Report.h"
#include "app/Updater.h"
#include "core/Clock.h"
#include "core/LinkParser.h"
#include "core/Qr.h"
#include "core/RoutingProfile.h"
#include "core/SingBoxConfig.h"
#include "core/Text.h"
#include "net/Ping.h"
#include "ui/Clipboard.h"
#include "ui/Format.h"
#include "ui/Pace.h"
#include "ui/ReportDialogIds.h"
#include "ui/StreamView.h"
#include "ui/views/MiniView.h"

#include <windowsx.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <commdlg.h>

#include <fstream>
#include <filesystem>
#include <sstream>
#include <utility>
#include <algorithm>
#include <cmath>
#include <memory>

// в старых sdk этих констант нет
#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWCP_ROUND
#define DWMWCP_ROUND 2
#endif

static const wchar_t* kClassName = L"VinylMainWindow";
static const UINT WM_VINYL_TRAY = WM_APP + 1;
static const UINT WM_VINYL_STATE = WM_APP + 2;
static const UINT WM_VINYL_MODEL = WM_APP + 3;
// WM_CLOSE прячет окно в трей, а для перезапуска с правами нужно закрыться по-настоящему
static const UINT WM_VINYL_EXIT = WM_APP + 4;
static const UINT WM_VINYL_APPS = WM_APP + 5;
static const UINT WM_VINYL_TOAST = WM_APP + 6;
static const UINT WM_VINYL_LOG = WM_APP + 7;
static const UINT WM_VINYL_LINK = WM_APP + 8;
static const UINT WM_VINYL_NETWORK = WM_APP + 9;
static const UINT WM_VINYL_DIAGNOSTICS = WM_APP + 10;
static const UINT kTickTimer = 1;
static const UINT kReconnectTimer = 2;
static const UINT kSubTimer = 3;
static const UINT kHealthTimer = 4;
// Программа живёт в трее неделями: новую версию проверяем не только при запуске.
static const UINT kUpdateTimer = 5;
static const UINT kUpdateInterval = 6 * 60 * 60 * 1000;
// Смена сети приходит пачкой событий: проверяем связь, когда они улягутся.
static const UINT kNetworkTimer = 6;
static const UINT kRunOnceTimer = 7;
static const UINT kWifiTimer = 8;
static const UINT kPaintRetryTimer = 9;
// раз в полчаса смотрим, не протухли ли подписки
static const UINT kSubInterval = 30 * 60 * 1000;
// сколько серверов отдаем ядру на автовыборе: больше — лишние замеры каждые три минуты
static const size_t kAutoGroupSize = 16;

bool MainWindow::create(HINSTANCE inst, bool autoConnect, bool wifiAutoconnect) {
    inst_ = inst;

    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &MainWindow::wndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.hIconSm = wc.hIcon;
    wc.lpszClassName = kClassName;
    wc.hbrBackground = nullptr;
    if (!RegisterClassExW(&wc)) return false;

    // рамку рисуем сами, но окно обычное, чтобы остались тень, скругления и привязка к краям
    hwnd_ = CreateWindowExW(0, kClassName, L"Vinyl", WS_OVERLAPPEDWINDOW,
                            CW_USEDEFAULT, CW_USEDEFAULT, 1200, 820,
                            nullptr, nullptr, inst, this);
    if (!hwnd_) return false;

    // без этого окно остается с первым расчетом рамки и сверху висит родная полоса заголовка
    SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0,
                 SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    updateDpi();
    restorePlacement();

    // После перезапуска с правами окно выше по уровню целостности, чем браузер, который
    // открывает vinyl://. Без разрешения Windows молча выбросит ссылку от второго запуска.
    ChangeWindowMessageFilterEx(hwnd_, WM_COPYDATA, MSGFLT_ALLOW, nullptr);

    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd_, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    DWORD corner = DWMWCP_ROUND;
    DwmSetWindowAttribute(hwnd_, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));

    if (!painter_.create(hwnd_, dpi_)) return false;
    ui_.p = &painter_;


    wifiAutoconnect_ = wifiAutoconnect;
    features_ = features::load(paths::dataDir() + L"\\features.json");
    tray_.setPrivate(features_.stream);
    model_.load();
    refreshCache();
    cachedAutostart_ = autostart::enabled();
    HWND target = hwnd_;
    model_.onChanged([this] { postModelRefresh(); });
    model_.onMessage([this](const std::string& message) {
        say(message);
        postModelRefresh();
    });
    connection::Callbacks callbacks;
    // одно сообщение на всё: и ответ фонового потока, и смену состояния ядра
    callbacks.wake = [target] { PostMessageW(target, WM_VINYL_STATE, 0, 0); };
    callbacks.changed = [this](const connection::Snapshot& snapshot) { onConnectionChanged(snapshot); };
    callbacks.retryTimer = [this](unsigned ms) { return SetTimer(hwnd_, kReconnectTimer, ms, nullptr) != 0; };
    callbacks.cancelTimer = [this] { KillTimer(hwnd_, kReconnectTimer); };
    callbacks.message = [this](const std::string& message) { say(message); };
    callbacks.notify = [this](const std::wstring& message) { tray_.notify(L"Vinyl", message); };
    callbacks.showServers = [this] {
        refreshCache();
        setTab(Tab::Servers);
    };
    callbacks.requestElevation = [this] {
        if (runPhase_ == RunPhase::Finishing) return false;
        if (runPhase_ == RunPhase::Waiting) return elevation::relaunch(L"--run-once \"" + runPath_ + L"\"");
        return elevation::relaunch(L"--connect");
    };
    callbacks.exitForRelaunch = [target] { PostMessageW(target, WM_VINYL_EXIT, 0, 0); };
    controller_.callbacks(std::move(callbacks));

    applog::line("загружено серверов: " + std::to_string(model_.state().servers.size()));
    const std::string loadNotice = model_.takeLoadNotice();
    if (!loadNotice.empty()) {
        ask({ L"Файл настроек был повреждён", text::wide(loadNotice), L"Понятно", L"Открыть папку",
              nullptr, [] { ShellExecuteW(nullptr, L"open", paths::dataDir().c_str(), nullptr, nullptr, SW_SHOWNORMAL); } });
    }

    updateMotion();
    tray_.install(hwnd_, inst_, WM_VINYL_TRAY,
                  [this] { return trayMenuModel(); },
                  [this](const tray::Command& command) { onTrayCommand(command); });
    updateTrayTip();

    AppState state = model_.state();
    if (autoConnect && state.settings.autoConnect && !state.servers.empty()) controller_.toggle();

    // Список серверов у панели живет своей жизнью, а пинги за ночь устаревают.
    // Подтягиваем и то и другое сами, иначе автовыбор берет первый попавшийся сервер.
    model_.refreshStale();
    model_.pingAll();
    model_.checkUpdate();
    SetTimer(hwnd_, kSubTimer, kSubInterval, nullptr);
    SetTimer(hwnd_, kUpdateTimer, kUpdateInterval, nullptr);
    netWatch_.start([target] { PostMessageW(target, WM_VINYL_NETWORK, 0, 0); });
    if (!features_.wifi.empty() && wifiAutoconnect_) SetTimer(hwnd_, kWifiTimer, 5000, nullptr);

    // Чем кончилось обновление, после которого нас запустили.
    const std::string result = updater::takeResult();
    if (text::startsWith(result, "ok:")) {
        applog::line("обновление установлено: " + result.substr(3));
        notice(L"Vinyl обновлён до версии " + text::wide(result.substr(3)), ActNone, L"", 6000);
    } else if (text::startsWith(result, "fail:")) {
        applog::line("обновление не установилось: " + result.substr(5));
        ask({ L"Обновление не установилось",
              L"Прежняя версия на месте и работает. Причина: " + text::wide(result.substr(5)) +
              L"\n\nОбновление можно поставить вручную со страницы выпуска.",
              L"Понятно", L"", nullptr, nullptr });
    }
    return true;
}

void MainWindow::show(int cmdShow) {
    if (startMaximized_ && cmdShow != SW_HIDE && cmdShow != SW_MINIMIZE && cmdShow != SW_SHOWMINIMIZED &&
        cmdShow != SW_SHOWMINNOACTIVE) cmdShow = SW_SHOWMAXIMIZED;
    ShowWindow(hwnd_, cmdShow);
    UpdateWindow(hwnd_);
}

namespace {

std::wstring placementFile() { return paths::dataDir() + L"\\window.ini"; }

int readInt(const wchar_t* key, int fallback) {
    return static_cast<int>(GetPrivateProfileIntW(L"window", key, fallback, placementFile().c_str()));
}

void writeInt(const wchar_t* key, int value) {
    WritePrivateProfileStringW(L"window", key, std::to_wstring(value).c_str(), placementFile().c_str());
}

// Рабочая область монитора, на котором окно сейчас или окажется.
RECT workArea(HWND hwnd, const RECT* around = nullptr) {
    HMONITOR monitor = around ? MonitorFromRect(around, MONITOR_DEFAULTTONEAREST)
                            : MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info = { sizeof(info) };
    if (monitor && GetMonitorInfoW(monitor, &info)) return info.rcWork;
    RECT fallback = {};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &fallback, 0);
    return fallback;
}

} // namespace

void MainWindow::restorePlacement() {
    miniPinned_ = readInt(L"miniPinned", 0) != 0;
    // Положение из прошлого запуска, если тот монитор ещё на месте. Иначе по центру
    // рабочей области и не больше её: 1200x820 в логических точках на ноутбуке со
    // 150% масштаба просто не помещались по высоте.
    RECT saved = { readInt(L"left", 0), readInt(L"top", 0), readInt(L"right", 0), readInt(L"bottom", 0) };
    const bool known = saved.right - saved.left >= 200 && saved.bottom - saved.top >= 200 &&
                       MonitorFromRect(&saved, MONITOR_DEFAULTTONULL) != nullptr;
    if (known) {
        const RECT work = workArea(hwnd_, &saved);
        RECT r = saved;
        const LONG width = std::min(r.right - r.left, work.right - work.left);
        const LONG height = std::min(r.bottom - r.top, work.bottom - work.top);
        r.left = std::clamp(r.left, work.left, work.right - width);
        r.top = std::clamp(r.top, work.top, work.bottom - height);
        SetWindowPos(hwnd_, nullptr, r.left, r.top, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
        startMaximized_ = readInt(L"maximized", 0) != 0;
        updateDpi();
        return;
    }
    const RECT work = workArea(hwnd_);
    const int width = std::min((int)painter_.dp(1200.f), int((work.right - work.left) * 0.92f));
    const int height = std::min((int)painter_.dp(820.f), int((work.bottom - work.top) * 0.92f));
    SetWindowPos(hwnd_, nullptr, work.left + (work.right - work.left - width) / 2,
                 work.top + (work.bottom - work.top - height) / 2, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
    updateDpi();
}

void MainWindow::savePlacement() {
    if (mini_) return;
    WINDOWPLACEMENT placement = { sizeof(placement) };
    if (!hwnd_ || !GetWindowPlacement(hwnd_, &placement)) return;
    // rcNormalPosition в координатах рабочей области. Переводим в экранные, чтобы
    // окно не съезжало на высоту панели задач, если та стоит сверху или слева.
    RECT r = placement.rcNormalPosition;
    HMONITOR monitor = MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info = { sizeof(info) };
    if (monitor && GetMonitorInfoW(monitor, &info)) {
        OffsetRect(&r, info.rcWork.left - info.rcMonitor.left, info.rcWork.top - info.rcMonitor.top);
    }
    paths::ensureDataDir();
    writeInt(L"left", r.left);
    writeInt(L"top", r.top);
    writeInt(L"right", r.right);
    writeInt(L"bottom", r.bottom);
    writeInt(L"maximized", IsZoomed(hwnd_) ? 1 : 0);
}

void MainWindow::setMini(bool enabled) {
    if (mini_ == enabled) return;
    if (enabled && (dialogOpen_ || support_.visible() || preflightVisible_)) return;
    closeEditor(false);
    ui_.reset();
    ui_.hot = ui_.pressed = ActNone;
    focusVisible_ = false;
    if (enabled) {
        if (!GetWindowPlacement(hwnd_, &normalPlacement_)) return;
        savePlacement();
        if (IsZoomed(hwnd_) || IsIconic(hwnd_)) ShowWindow(hwnd_, SW_RESTORE);
        RECT current{};
        GetWindowRect(hwnd_, &current);
        const RECT* preferred = miniPlacement_.right > miniPlacement_.left &&
                                MonitorFromRect(&miniPlacement_, MONITOR_DEFAULTTONULL) ? &miniPlacement_ : &current;
        const RECT work = workArea(hwnd_, preferred);
        const int width = std::min(static_cast<int>(painter_.dp(432.f)), static_cast<int>(work.right - work.left));
        const int height = std::min(static_cast<int>(painter_.dp(242.f)), static_cast<int>(work.bottom - work.top));
        const LONG x = std::clamp(preferred == &current ? current.right - width : preferred->left,
                                  work.left, work.right - width);
        const LONG y = std::clamp(preferred->top, work.top, work.bottom - height);
        mini_ = true;
        SetWindowPos(hwnd_, miniPinned_ ? HWND_TOPMOST : HWND_NOTOPMOST, x, y, width, height, SWP_NOACTIVATE);
    } else {
        if (!IsIconic(hwnd_)) GetWindowRect(hwnd_, &miniPlacement_);
        mini_ = false;
        SetWindowPos(hwnd_, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE | SWP_NOACTIVATE);
        SetWindowPlacement(hwnd_, &normalPlacement_);
    }
    updateTimer();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::pickMiniServer() {
    if (controller_.snapshot().busy) return;
    const auto zone = std::find_if(ui_.zones.begin(), ui_.zones.end(),
                                   [](const Zone& item) { return item.id == ActMiniServer; });
    if (zone == ui_.zones.end()) return;
    POINT anchor{static_cast<LONG>(zone->rect.left), static_cast<LONG>(zone->rect.bottom)};
    ClientToScreen(hwnd_, &anchor);
    if (const auto command = tray::pickServer(hwnd_, trayMenuModel(), anchor)) onTrayCommand(*command);
}

void MainWindow::refreshActiveServer() {
    // Ядро отдает тег участника, а тег у нас — это id сервера. Переводим в имя,
    // чтобы человек видел, куда его сейчас ведет автовыбор.
    const std::string id = controller_.stats().activeMember();
    if (id.empty() || id == LinkParser::kProxyTag) {
        cachedActive_.clear();
        return;
    }
    Server found;
    cachedActive_ = model_.findServer(id, found) ? text::wide(found.name) : std::wstring();
}

void MainWindow::handleLink(const std::wstring& link) {
    if (features_.stream) return;
    std::string payload;
    if (!LinkParser::fromDeepLink(text::narrow(link), payload)) {
        applog::line("ссылка vinyl:// не разобрана");
        say("Ссылка не похожа ни на подписку, ни на ключ");
        return;
    }
    ShowWindow(hwnd_, IsIconic(hwnd_) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(hwnd_);
    // Профиль маршрутов меняет, что идёт мимо VPN: показываем, что именно, и спрашиваем.
    routing::Link route;
    if (routing::parseLink(payload, route)) {
        setTab(Tab::Routes);
        const bool off = route.action == routing::LinkAction::Off;
        ask({ off ? L"Выключить маршруты провайдера?" : L"Добавить профиль маршрутов?",
              off ? L"Сайты снова пойдут по вашим правилам из «Маршрутов»."
                  : L"«" + text::wide(route.profile.name) + L"»: " + text::wide(routing::summary(route.profile)) +
                    L".\n\nДобавляйте только профили от своего провайдера: профиль решает, какие сайты идут мимо VPN.",
              off ? L"Выключить" : L"Добавить", L"Отмена",
              [this, payload] { model_.addFromText(payload); },
              nullptr });
        return;
    }
    setTab(Tab::Servers);
    // Ссылку мог подсунуть любой сайт: без явного согласия ничего не добавляем,
    // и показываем, откуда подписка, а не только её название.
    const bool subscription = text::startsWith(text::lower(payload), "http");
    std::wstring origin;
    if (subscription) {
        std::string host = text::after(payload, "://", payload);
        host = text::before(host, "/", host);
        host = text::before(host, "?", host);
        host = text::after(host, "@", host);
        origin = text::wide(host);
    }
    ask({ subscription ? L"Добавить подписку?" : L"Добавить сервер?",
          subscription ? L"Адрес панели: " + origin + L"\n\nДобавляйте только подписки, которые получили от своего провайдера."
                       : L"Ключ передала другая программа или сайт. Добавляйте только то, что получили сами.",
          L"Добавить", L"Отмена",
          [this, payload] { model_.addFromText(payload); },
          nullptr });
}

void MainWindow::startConnect() {
    const auto& connection = controller_.snapshot();
    if (connection.busy || connection.vpn == VpnState::Running || connection.vpn == VpnState::Starting) return;
    controller_.toggle();
    showPreflight();
}

void MainWindow::showRunOnce() {
    if (features_.stream) return;
    if (dialogOpen_ || preflightVisible_) return;
    if (runPhase_ == RunPhase::Waiting) {
        ask({L"Отменить запуск?", L"Программа ещё не открыта.", L"Отменить запуск", L"Назад",
             [this] { finishRunOnce(false, "Запуск отменён"); }, nullptr});
        return;
    }
    if (runPhase_ == RunPhase::Running) {
        if (runOwnsVpn_) {
            ask({L"Сеанс приложения", runName_ + L" запущен. Можно оставить VPN включённым после его закрытия.",
                 L"Оставить VPN", L"Назад",
                 [this] { finishRunOnce(true, "VPN останется включённым"); }, nullptr});
        } else {
            ask({L"Сеанс приложения", runName_ + L" использует уже открытое подключение VPN.",
                 L"Прекратить отслеживание", L"Назад", [this] { finishRunOnce(true, {}); }, nullptr});
        }
        return;
    }
    if (runPhase_ == RunPhase::Finishing) return;
    if (controller_.snapshot().busy) {
        say("Дождитесь окончания подключения");
        return;
    }

    ShowWindow(hwnd_, IsIconic(hwnd_) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(hwnd_);
    std::wstring path(32768, L'\0');
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = hwnd_;
    dialog.lpstrFilter = L"Программы Windows (*.exe)\0*.exe\0";
    dialog.lpstrFile = path.data();
    dialog.nMaxFile = static_cast<DWORD>(path.size());
    dialog.lpstrTitle = L"Какую программу запустить с VPN?";
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&dialog)) return;
    path.resize(wcslen(path.c_str()));
    startRunOnce(std::move(path));
}

void MainWindow::startRunOnce(std::wstring path) {
    const auto& connection = controller_.snapshot();
    const bool connected = connection.vpn == VpnState::Running;
    if (runPhase_ != RunPhase::Idle || connection.busy || connection.recovering ||
        (!connected && connection.guardHeld) || connection.vpn == VpnState::Starting ||
        connection.vpn == VpnState::Stopping) {
        say("Дождитесь окончания подключения");
        return;
    }
    if (!isExecutablePath(path)) {
        say("Выберите файл программы .exe");
        return;
    }
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        say("Файл программы больше не доступен");
        return;
    }
    if (!connected) {
        Server server;
        if (!model_.pickServer(server)) {
            say("Сначала добавьте сервер");
            setTab(Tab::Servers);
            return;
        }
    }
    if (!SetTimer(hwnd_, kRunOnceTimer, 350, nullptr)) {
        say("Не удалось запустить сеанс программы");
        return;
    }
    runPath_ = std::move(path);
    runName_ = std::filesystem::path(runPath_).filename().native();
    runOwnsVpn_ = !connected;
    runPhase_ = RunPhase::Waiting;
    runDeadline_ = GetTickCount64() + 45000;
    runProbeRevision_.reset();
    if (!connected) {
        controller_.connect();
        showPreflight();
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::updateRunOnce() {
    const auto& connection = controller_.snapshot();
    if (runPhase_ == RunPhase::Finishing) {
        if (connection.busy) return;
        finishRunOnce(true, {});
        if (connection.vpn == VpnState::Running || connection.recovering || connection.guardHeld) controller_.disconnect();
        return;
    }
    if (runPhase_ == RunPhase::Running) {
        if (connection.vpn == VpnState::Stopping || connection.vpn == VpnState::Stopped) {
            finishRunOnce(true, {});
            return;
        }
        const auto state = program_.state();
        if (state == ProgramSession::State::Exited) finishRunOnce(false, "Программа закрыта");
        if (state == ProgramSession::State::Unknown) finishRunOnce(true, "Состояние программы недоступно. VPN остаётся включённым");
        return;
    }
    if (runPhase_ != RunPhase::Waiting) return;
    if (GetTickCount64() >= runDeadline_) {
        finishRunOnce(false, "Сервер не ответил. Программа не запущена");
        return;
    }
    if (connection.vpn == VpnState::Stopping || (!connection.busy && !connection.recovering &&
        (connection.vpn == VpnState::Error || connection.vpn == VpnState::Stopped))) {
        finishRunOnce(false, "VPN не подключился. Программа не запущена");
        return;
    }
    if (connection.vpn != VpnState::Running || connection.busy) return;

    const auto& stats = controller_.stats();
    const auto sample = stats.lastProbe();
    if (runProbeRevision_ != vpnRevision_) {
        runProbeRevision_ = vpnRevision_;
        runProbeSequence_ = sample.sequence;
        stats.probeNow();
        return;
    }
    if (sample.sequence == runProbeSequence_ || sample.delay <= 0) return;

    const DWORD error = program_.launch(runPath_);
    if (error != ERROR_SUCCESS) {
        finishRunOnce(false, "Не удалось запустить программу. Код Windows: " + std::to_string(error));
        return;
    }
    runPhase_ = RunPhase::Running;
    say("Программа запущена");
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::finishRunOnce(bool keepVpn, const std::string& message) {
    program_.reset();
    runPath_.clear();
    runName_.clear();
    if (!keepVpn && runOwnsVpn_) {
        runPhase_ = RunPhase::Finishing;
    } else {
        runPhase_ = RunPhase::Idle;
        runOwnsVpn_ = false;
        KillTimer(hwnd_, kRunOnceTimer);
    }
    if (!message.empty()) say(message);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::updateDpi() {
    dpi_ = GetDpiForWindow(hwnd_);
    if (dpi_ == 0) dpi_ = 96;
    painter_.setDpi(dpi_);
}

void MainWindow::openTool(ToolPage page) {
    toolPage_ = page;
    setTab(Tab::Tools);
    scroll_[static_cast<int>(Tab::Tools)] = 0.f;
    scrollTarget_[static_cast<int>(Tab::Tools)] = 0.f;
    if (page == ToolPage::Wifi) updateWifi(false);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

bool MainWindow::saveFeatures(const FeatureSettings& settings) {
    if (!features::save(paths::dataDir() + L"\\features.json", settings)) {
        say("Не удалось сохранить настройки");
        return false;
    }
    features_ = settings;
    return true;
}

void MainWindow::toggleStream() {
    auto next = features_;
    next.stream = !next.stream;
    if (!saveFeatures(next)) return;
    closeCommand();
    closeEditor(false);
    dialog_ = {};
    support_.close();
    dialogOpen_ = false;
    dialogFade_ = 0.f;
    preflightVisible_ = false;
    if (features_.stream) {
        serverSearch_.clear();
        appSearch_.clear();
        clipboardOffer_.clear();
        std::lock_guard lock(toastMutex_);
        toast_.clear();
        toastShown_.clear();
        toastAction_ = ActNone;
        toastShownAction_ = ActNone;
        toastFade_ = 0.f;
    }
    tray_.setPrivate(features_.stream);
    refreshCache();
    refreshConnections();
    updateTrayTip();
    ui_.reset();
    InvalidateRect(hwnd_, nullptr, FALSE);
    UpdateWindow(hwnd_);
}

void MainWindow::updateWifi(bool autoconnect) {
    wifiAutoCheck_ |= autoconnect;
    if (wifiRead_.valid()) return;
    wifiReadForAdd_ = !wifiAddSsid_.empty();
    try {
        wifiRead_ = std::async(std::launch::async, wifi::current);
    } catch (const std::system_error&) {
        wifiAutoCheck_ = false;
        wifiAddSsid_.clear();
        return;
    }
    updateTimer();
}

void MainWindow::finishWifi() {
    using namespace std::chrono_literals;
    if (!wifiRead_.valid() || wifiRead_.wait_for(0ms) != std::future_status::ready) return;
    try {
        network_ = wifiRead_.get();
    } catch (const std::exception&) {
        network_ = {{}, true};
    }
    const auto add = wifiReadForAdd_ ? std::exchange(wifiAddSsid_, {}) : std::string();
    const bool autoconnect = std::exchange(wifiAutoCheck_, false);
    if (!wifiAddSsid_.empty()) updateWifi(false);
    if (!add.empty() && !network_.unavailable && network_.ssid == add &&
        features_.wifi.size() < features::kWifiLimit &&
        std::find(features_.wifi.begin(), features_.wifi.end(), add) == features_.wifi.end()) {
        auto next = features_;
        next.wifi.push_back(add);
        if (saveFeatures(next)) {
            wifiArrival_.observe(network_, features_.wifi);
            if (wifiAutoconnect_) SetTimer(hwnd_, kWifiTimer, 5000, nullptr);
        }
    }
    if (tab_ == Tab::Tools) InvalidateRect(hwnd_, nullptr, FALSE);
    if (!autoconnect || !wifiAutoconnect_ ||
        !wifiArrival_.observe(network_, features_.wifi)) return;
    const auto& connection = controller_.snapshot();
    if (connection.busy || connection.recovering || connection.guardHeld ||
        (connection.vpn != VpnState::Stopped && connection.vpn != VpnState::Error)) return;
    Server server;
    if (model_.pickServer(server)) controller_.connect();
}

void MainWindow::toggleCommand() {
    if (command_.visible()) {
        closeCommand();
        return;
    }
    if (dialogOpen_ || support_.visible()) return;
    if (mini_) setMini(false);
    closeEditor(false);
    command_.open();
    command_.rebuild(features_.stream ? streamState_ : cached_, features_.stream);
    ui_.reset();
    focusVisible_ = false;
    updateTimer();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::closeCommand() {
    if (!command_.visible()) return;
    command_.close();
    ui_.reset();
    updateTimer();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::executeCommand(int index) {
    const auto* item = command_.result(index);
    if (!item) return;
    const auto command = *item;
    closeCommand();
    if (!command.serverId.empty()) chooseServer(command.serverId);
    else onClick(command.action);
}

void MainWindow::refreshConnections() {
    auto items = controller_.stats().connections();
    cachedConnections_ = features_.stream ? streamview::mask(std::move(items)) : std::move(items);
}

void MainWindow::postModelRefresh() {
    if (!modelRefreshPosted_.exchange(true) && !PostMessageW(hwnd_, WM_VINYL_MODEL, 0, 0))
        modelRefreshPosted_.store(false);
}

void MainWindow::refreshCache() {
    cached_ = model_.state();
    if (features_.stream) streamState_ = streamview::mask(cached_);
    if (command_.visible()) command_.rebuild(features_.stream ? streamState_ : cached_, features_.stream);
    applyTheme();
    serversView_.invalidate();
    cachedPings_ = model_.pings();
    cachedRefreshing_ = model_.refreshing();
    cachedRefreshErrors_ = model_.refreshErrors();
    cachedProfiles_.clear();
    for (const auto& [name, status] : model_.profileStatus()) {
        cachedProfiles_[name] = ProfileView{ status.preparing, status.ready, status.error, status.missing.size() };
    }
    cachedPinging_ = model_.pinging();
    hasCachedServer_ = model_.pickServer(cachedServer_);
    cachedUpdate_ = text::wide(model_.updateVersion());
    cachedWhere_ = text::wide(model_.whereAmI());
    cachedCheckingWhere_ = model_.checkingWhere();
    cachedUpdateProgress_ = model_.updateProgress();
    cachedUpdateReady_ = !model_.updateStaged().empty();
    // автозапуск тут не трогаем: это запрос к планировщику задач по com, а refreshCache
    // зовется на каждое изменение модели — во время пинга это десятки раз в секунду
}

// Тема из настроек. Незнакомый ключ (от будущей версии) — исходная тема, а не пустое окно.
void MainWindow::applyTheme() {
    const theme::Palette& wanted = theme::palette(theme::indexOf(cached_.settings.theme));
    if (std::strcmp(theme::active().key, wanted.key) != 0) {
        theme::apply(wanted.key);
        // у новой темы своя атмосфера; старая уходит вместе со своими часами
        atmosphere_ = atmosphere::make(theme::active().atmosphere);
        // поверхности и списки собраны из старых красок
        serversView_.invalidate();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
    theme::setMotion(cached_.settings.themeMotion);
}

// Фон темы движется, только если у темы он есть и человек не выключил движение
// ни в настройках, ни в Windows.
bool MainWindow::sceneLive() const {
    return !mini_ && atmosphere_ && theme::motion() && animations_;
}

ViewContext MainWindow::makeContext() {
    const connection::Snapshot& connection = controller_.snapshot();
    static const std::wstring empty;
    static const std::wstring privateError = L"Подробности скрыты в режиме стрима";
    const bool stream = features_.stream;
    const AppState& displayState = stream ? streamState_ : cached_;
    const Server* displayServer =
        (connection.vpn == VpnState::Running || connection.vpn == VpnState::Stopping) && !connection.server.id.empty()
            ? &connection.server : hasCachedServer_ ? &cachedServer_ : nullptr;
    if (stream && displayServer) {
        const auto server = std::find_if(streamState_.servers.begin(), streamState_.servers.end(),
                                         [&](const Server& item) { return item.id == displayServer->id; });
        if (server != streamState_.servers.end()) displayServer = &*server;
        else {
            streamServer_ = {};
            streamServer_.name = "Сервер VPN";
            displayServer = &streamServer_;
        }
    }
    return ViewContext{
        painter_, ui_,
        displayState, cachedPings_, cachedRefreshing_, apps_, logLines_,
        stream && !connection.error.empty() ? privateError : connection.error, appSearch_, serverSearch_,
        cachedUpdate_, stream ? empty : cachedWhere_, stream ? empty : cachedActive_, controller_.stats(), cachedConnections_,
        displayServer,
        &editRect_,
        connection.vpn,
        cachedPinging_,
        model_.needReconnect(),
        connection.proxyHint,
        !stream && cachedCheckingWhere_,
        (int)logSource_,
        cachedAutostart_,
        editTarget_ == EditTarget::Add,
        editTarget_ == EditTarget::Domain,
        editAction_, input_.value(), input_.state(),
        scroll(), angle_, appsLoading_,
        connection.checking, connection.checks.size(), (connection.recovering || connection.guardHeld) && !connection.busy,
        connection.vpn == VpnState::Running ? controller_.stats().latency() : 0,
        connection.vpn == VpnState::Running && controller_.stats().unreachable(),
        cached_.selectedId == kAutoServerId,
        cachedUpdateProgress_, cachedUpdateReady_, logScroll_, stream ? nullptr : &cachedRefreshErrors_,
        stream ? nullptr : &cachedProfiles_,
        atmosphere_ ? atmosphere_->time() : 0.f, stream, connection.guardHeld && connection.guardHealthy
    };
}

void MainWindow::noticeUpdate() {
    if (cachedUpdate_.empty()) return;
    if (notifiedUpdate_ != cachedUpdate_) {
        notifiedUpdate_ = cachedUpdate_;
        askedStaged_ = false;
        tray_.notify(L"Vinyl", L"Вышла версия " + cachedUpdate_ + L". Обновить можно в настройках");
    }
    // Скачали и проверили — спрашиваем один раз. Окно в трее вопросом не открываем:
    // кнопка "перезапустить и обновить" ждёт в настройках.
    if (cachedUpdateReady_ && !askedStaged_ && IsWindowVisible(hwnd_) && !dialogOpen_ && !support_.visible() && !features_.stream) {
        askedStaged_ = true;
        installUpdate();
    }
}

void MainWindow::offerUpdate() {
    if (cachedUpdateReady_) {
        installUpdate();
        return;
    }
    if (cachedUpdate_.empty() || cachedUpdateProgress_ >= 0) return;
    const std::wstring notes = text::wide(model_.updateNotes());
    ask({ L"Vinyl " + cachedUpdate_,
          (notes.empty() ? std::wstring(L"Что нового — на странице выпуска.") : notes) +
              L"\n\nСерверы, подписки и настройки останутся на месте.",
          L"Скачать и обновить", L"Страница выпуска",
          [this] { model_.downloadUpdate(); },
          [this] {
              const std::string url = model_.updateUrl();
              if (!url.empty()) ShellExecuteW(hwnd_, L"open", text::wide(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
          } });
}

void MainWindow::installUpdate() {
    const auto staged = model_.preparedUpdate();
    if (staged.path.empty()) return;
    const bool running = controller_.snapshot().vpn == VpnState::Running;
    ask({ L"Обновление готово",
          L"Vinyl " + text::wide(staged.version) + L" скачан и проверен. Программа закроется на пару секунд и откроется уже новой." +
              (running ? L" Подключение восстановится само." : L""),
          L"Перезапустить", L"Позже",
          [this, staged] {
              const bool reconnect = controller_.snapshot().vpn == VpnState::Running;
              const auto result = model_.launchPreparedUpdate(staged, reconnect);
              if (result == AppModel::InstallResult::Stale) {
                  say("Выпуск изменился. Проверьте обновления ещё раз");
              } else if (result == AppModel::InstallResult::Started) {
                  // Установщик ждёт нашего выхода. Выходим обычным путём, но не изнутри
                  // обработчика щелчка: он ещё трогает окно после этого колбэка.
                  PostMessageW(hwnd_, WM_VINYL_EXIT, 0, 0);
              } else {
                  say("Не удалось запустить установку. Попробуйте ещё раз");
              }
          },
          nullptr });
}

void MainWindow::say(const std::string& message) {
    if (message.empty()) return;
    std::lock_guard<std::mutex> lock(toastMutex_);
    toast_ = text::wide(message);
    // длинное объяснение за три секунды не прочитать
    toastUntil_ = GetTickCount64() + (toast_.size() > 60 ? 6000 : 3500);
    toastAction_ = ActNone;
    toastActionLabel_.clear();
    PostMessageW(hwnd_, WM_VINYL_TOAST, 0, 0);
}

void MainWindow::notice(const std::wstring& text, int action, const std::wstring& actionLabel, unsigned ms) {
    if (text.empty()) return;
    {
        std::lock_guard<std::mutex> lock(toastMutex_);
        toast_ = text;
        toastUntil_ = GetTickCount64() + ms;
        toastAction_ = action;
        toastActionLabel_ = actionLabel;
    }
    updateTimer();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::ask(Dialog dialog) {
    if (features_.stream) return;
    if (mini_) setMini(false);
    closeEditor(false);
    support_.close();
    dialog_ = std::move(dialog);
    dialogOpen_ = true;
    ui_.hot = ActNone;
    ui_.pressed = ActNone;
    // окно могло быть в трее: вопрос без окна никто не увидит
    if (!IsWindowVisible(hwnd_)) ShowWindow(hwnd_, SW_SHOW);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::closeDialog(bool primary) {
    if (!dialogOpen_) return;
    dialogOpen_ = false;
    // Действие забираем до вызова: оно может открыть следующий диалог.
    std::function<void()> action = primary ? std::move(dialog_.onPrimary) : std::move(dialog_.onSecondary);
    ui_.hot = ActNone;
    if (action) action();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::chooseServer(const std::string& id, bool confirmed) {
    const auto& current = controller_.snapshot();
    const auto latency = cachedPings_.find(id);
    if (!confirmed && id != cached_.selectedId && id != kAutoServerId &&
        current.vpn == VpnState::Running && !current.busy && !controller_.stats().unreachable() &&
        latency != cachedPings_.end() && latency->second == ping::kTimeout) {
        if (features_.stream) {
            notice(L"Сервер не ответил при последней проверке. Текущее подключение активно.",
                   ActNone, L"", 5500);
            return;
        }
        ask({L"Сервер не ответил",
             L"Последняя проверка этого сервера не прошла. Переключение может прервать доступ в интернет.",
             L"Переключить", L"Оставить текущий", [this, id] { chooseServer(id, true); }, nullptr});
        focus_ = ActDialogSecondary;
        focusVisible_ = true;
        return;
    }
    if (!model_.select(id)) return;
    refreshCache();
    // Выбор при живом подключении применяем сразу, как в трее. Раньше в окне ставилась
    // только галочка, а плашка "переподключить" висела на другом экране.
    const auto& connection = controller_.snapshot();
    if (connection.vpn == VpnState::Running && !connection.busy) controller_.connect();
}

LRESULT CALLBACK MainWindow::wndProc(HWND h, UINT msg, WPARAM w, LPARAM l) {
    MainWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto cs = reinterpret_cast<CREATESTRUCTW*>(l);
        self = reinterpret_cast<MainWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = h;
    } else {
        self = reinterpret_cast<MainWindow*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    }
    if (!self) return DefWindowProcW(h, msg, w, l);
    // Глубина вложенности: 1 — сообщение пришло из главного цикла программы, больше —
    // из модального цикла внутри нашего же обработчика (окно тащат, открыт диалог, меню).
    struct Depth {
        int& value;
        explicit Depth(int& v) : value(v) { ++value; }
        ~Depth() { --value; }
    } depth{ self->dispatchDepth_ };
    return self->onMessage(msg, w, l);
}

HANDLE MainWindow::frameWaitable() const {
    return frameWanted_ && painter_.paced() ? painter_.frameWaitable() : nullptr;
}

// Главный цикл дождался места в swap chain: рисуем следующий кадр анимации.
void MainWindow::frameReady() {
    frameWanted_ = false;
    render();
    // кадр нарисован целиком — отложенная перерисовка от системы уже не нужна
    ValidateRect(hwnd_, nullptr);
}

// Перерисовка по WM_PAINT. Поток окна не ждёт развёртку: если места под кадр нет,
// В главном цикле ждём сигнал вместе с вводом. При перетаскивании рамки
// отложенный кадр запрашивает таймер окна.
void MainWindow::paint() {
    // окно двигают без смены размера — прошлый кадр Windows переносит сама
    if (sizeMoving_ && !resized_) return;
    resized_ = false;
    if (painter_.ready() && painter_.paced() && !painter_.tryFrame(0)) {
        frameWanted_ = true;
        if (dispatchDepth_ > 1) SetTimer(hwnd_, kPaintRetryTimer, 16, nullptr);
        return;
    }
    render();
}

LRESULT MainWindow::onMessage(UINT msg, WPARAM w, LPARAM l) {
    if (tray_.handleMessage(msg, l)) return 0;
    switch (msg) {

    case WM_VINYL_EXIT:
        DestroyWindow(hwnd_);
        return 0;

    case WM_COPYDATA: {
        // второй запуск передал ссылку vinyl:// и сам завершился
        const auto* data = reinterpret_cast<const COPYDATASTRUCT*>(l);
        if (!data || data->dwData != kLinkMessage || !data->lpData || data->cbData == 0 ||
            data->cbData > 64 * 1024 * sizeof(wchar_t) || data->cbData % sizeof(wchar_t) != 0) return FALSE;
        std::wstring link(static_cast<const wchar_t*>(data->lpData), data->cbData / sizeof(wchar_t));
        while (!link.empty() && link.back() == L'\0') link.pop_back();
        // не изнутри SendMessage: отправитель ждёт ответа, а у нас впереди диалог
        PostMessageW(hwnd_, WM_VINYL_LINK, 0, reinterpret_cast<LPARAM>(new std::wstring(std::move(link))));
        return TRUE;
    }

    case WM_VINYL_NETWORK:
        // каждое событие откладывает проверку: ждём, пока сеть договорит
        if (!destroying_) SetTimer(hwnd_, kNetworkTimer, 3000, nullptr);
        return 0;

    case WM_VINYL_LINK: {
        std::unique_ptr<std::wstring> link(reinterpret_cast<std::wstring*>(l));
        if (link && !destroying_) handleLink(*link);
        return 0;
    }

    case WM_NCCALCSIZE: {
        if (w == TRUE) {
            if (IsZoomed(hwnd_)) {
                // в развернутом виде иначе часть окна уезжает за экран
                auto p = reinterpret_cast<NCCALCSIZE_PARAMS*>(l);
                int frame = GetSystemMetricsForDpi(SM_CXSIZEFRAME, dpi_) +
                            GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi_);
                p->rgrc[0].left += frame;
                p->rgrc[0].right -= frame;
                p->rgrc[0].bottom -= frame;
                p->rgrc[0].top += frame;
            }
            return 0;
        }
        break;
    }

    case WM_NCHITTEST: {
        POINT pt = { GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        RECT wr;
        GetWindowRect(hwnd_, &wr);
        int b = (int)painter_.dp(6.f);

        if (!mini_ && !IsZoomed(hwnd_)) {
            bool left = pt.x < wr.left + b;
            bool right = pt.x >= wr.right - b;
            bool top = pt.y < wr.top + b;
            bool bottom = pt.y >= wr.bottom - b;
            if (top && left) return HTTOPLEFT;
            if (top && right) return HTTOPRIGHT;
            if (bottom && left) return HTBOTTOMLEFT;
            if (bottom && right) return HTBOTTOMRIGHT;
            if (left) return HTLEFT;
            if (right) return HTRIGHT;
            if (top) return HTTOP;
            if (bottom) return HTBOTTOM;
        }

        POINT cp = pt;
        ScreenToClient(hwnd_, &cp);
        if (cp.y < (int)titleBarH()) {
            int id = ui_.hitTest((float)cp.x, (float)cp.y);
            if (id == ActMinimize || id == ActMaximize || id == ActCloseWindow ||
                id == ActMiniMode || id == ActMiniPin || id == ActRunOnce || id == ActCommand) return HTCLIENT;
            return HTCAPTION;
        }
        return HTCLIENT;
    }

    case WM_DPICHANGED: {
        dpi_ = HIWORD(w);
        painter_.setDpi(dpi_);
        RECT* target = reinterpret_cast<RECT*>(l);
        SetWindowPos(hwnd_, nullptr, target->left, target->top,
                     target->right - target->left, target->bottom - target->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    }

    case WM_GETMINMAXINFO: {
        // Минимум раньше был 1000x720 точек: на 1920x1080 со 150% это 1500x1080 пикселей,
        // больше рабочей области, и низ окна уходил под панель задач. Теперь экраны
        // ужимаются, меню сворачивается, а минимум никогда не больше самого монитора.
        auto mm = reinterpret_cast<MINMAXINFO*>(l);
        const RECT work = workArea(hwnd_);
        mm->ptMinTrackSize.x = std::min((LONG)painter_.dp(mini_ ? 432.f : 760.f), work.right - work.left);
        mm->ptMinTrackSize.y = std::min((LONG)painter_.dp(mini_ ? 242.f : 580.f), work.bottom - work.top);
        if (mini_) mm->ptMaxTrackSize = mm->ptMinTrackSize;
        return 0;
    }

    case WM_SYSCOMMAND:
        if (mini_ && ((w & 0xfff0) == SC_MAXIMIZE || (w & 0xfff0) == SC_SIZE)) return 0;
        break;

    // Окно тащат или тянут за край. Пока его только двигают, кадры не нужны вовсе:
    // картинку переносит сама Windows, а лишний кадр мешал бы ей поспевать за мышью.
    case WM_ENTERSIZEMOVE:
        sizeMoving_ = true;
        resized_ = false;
        break;

    case WM_EXITSIZEMOVE:
        sizeMoving_ = false;
        savePlacement();
        InvalidateRect(hwnd_, nullptr, FALSE);
        break;

    case WM_SIZE: {
        resized_ = true;
        if (w != SIZE_MINIMIZED) painter_.resize(LOWORD(l), HIWORD(l));
        closeEditor(false);
        updateTimer();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    }

    case WM_ACTIVATE:
        // в фокусе пластинке обычная частота, за другими окнами хватит половины
        updateTimer();
        if (LOWORD(w) != WA_INACTIVE && !destroying_) offerClipboard();
        break;

    case WM_SHOWWINDOW:
        if (!w) {
            KillTimer(hwnd_, kTickTimer);
            timerInterval_ = 0;
        } else {
            PostMessageW(hwnd_, WM_VINYL_TOAST, 0, 0);
        }
        break;

    case WM_SETTINGCHANGE:
        updateMotion();
        updateTimer();
        InvalidateRect(hwnd_, nullptr, FALSE);
        break;

    // сменили частоту или разрешение монитора: темп кадров считаем заново
    case WM_DISPLAYCHANGE:
        refreshMonitor_ = nullptr;
        InvalidateRect(hwnd_, nullptr, FALSE);
        break;

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(hwnd_, &ps);
        paint();
        EndPaint(hwnd_, &ps);
        return 0;
    }

    // Таймер больше не двигает анимации: он только будит окно на редкие вещи вроде
    // счетчиков скорости и всплывающего сообщения. Кадры гонит render().
    case WM_TIMER: {
        if (w == kPaintRetryTimer) {
            KillTimer(hwnd_, kPaintRetryTimer);
            if (IsWindowVisible(hwnd_) && !IsIconic(hwnd_)) InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        }
        if (w == kWifiTimer) {
            if (!destroying_ && !features_.wifi.empty()) updateWifi(true);
            return 0;
        }
        if (w == kRunOnceTimer) {
            if (!destroying_) updateRunOnce();
            return 0;
        }
        if (w == kSubTimer) {
            model_.refreshStale();
            return 0;
        }
        if (w == kReconnectTimer) {
            if (!destroying_) controller_.onRetryTimer();
            return 0;
        }
        if (w == kHealthTimer) {
            if (!destroying_) checkHealth();
            return 0;
        }
        if (w == kUpdateTimer) {
            if (!destroying_) model_.checkUpdate();
            return 0;
        }
        if (w == kNetworkTimer) {
            KillTimer(hwnd_, kNetworkTimer);
            if (!destroying_ && !features_.wifi.empty()) updateWifi(true);
            if (!destroying_) controller_.onNetworkChanged();
            return 0;
        }
        if (w != kTickTimer) return 0;
        const ULONGLONG now = GetTickCount64();
        finishWifi();
        bool needRedraw = finishLog() && tab_ == Tab::Settings;
        if (input_.blink(now)) needRedraw = true;
        if (command_.visible() && command_.input().blink(now)) needRedraw = true;
        if (controller_.snapshot().vpn == VpnState::Running && now / 1000 != lastStatsFrame_ / 1000) {
            lastStatsFrame_ = now;
            const auto& stats = controller_.stats();
            homeView_.sampleTraffic(stats.downSpeed(), stats.upSpeed(), now / 1000);
            if (tab_ == Tab::Connections) refreshConnections();
            refreshActiveServer();
            needRedraw |= mini_ || tab_ == Tab::Home || tab_ == Tab::Connections;
        }
        {
            std::lock_guard<std::mutex> lock(toastMutex_);
            // пока мышь над сообщением, оно не исчезает: человек тянется к его кнопке
            const bool hovered = ui_.hot == ActToast || (toastAction_ != ActNone && ui_.hot == toastAction_);
            if (!toast_.empty() && hovered && toastUntil_ < now + 1500) toastUntil_ = now + 1500;
            if (!toast_.empty() && now >= toastUntil_) {
                toast_.clear();
                toastAction_ = ActNone;
                needRedraw = true;
            }
        }
        if (ambientWanted() && pace::ambientDraws(windowState())) needRedraw = true;
        // Журнал на экране настроек живой: события подключения видно, не нажимая ничего.
        if (!mini_ && !features_.stream && tab_ == Tab::Settings && now - logReadAt_ >= 2000) reloadLog();
        if (needRedraw) InvalidateRect(hwnd_, nullptr, FALSE);
        updateTimer();
        return 0;
    }

    case WM_VINYL_LOG: {
        if (tab_ == Tab::Settings) {
            reloadLog();
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return 0;
    }

    case WM_VINYL_STATE:
        controller_.processPending();
        return 0;

    case WM_VINYL_DIAGNOSTICS:
        if (!destroying_) updateDiagnostics();
        return 0;

    case WM_VINYL_MODEL: {
        modelRefreshPosted_.store(false);
        refreshCache();
        warnSubscriptions();
        noticeUpdate();
        // Индексы списков обновятся при отрисовке. Заголовок и вкладки доступны сразу.
        std::erase_if(ui_.zones, [](const Zone& zone) {
            return actionBase(zone.id) >= kActRange ||
                (zone.id >= ActCommandResult && zone.id < ActCommandResult + CommandPalette::kVisible);
        });
        updateTimer();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    }

    case WM_VINYL_TOAST:
        updateTimer();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;

    case WM_VINYL_APPS: {
        if (appsWorker_.joinable()) appsWorker_.join();
        {
            std::lock_guard<std::mutex> lock(appsMutex_);
            apps_ = std::move(loadedApps_);
        }
        for (const auto& exe : cached_.routing.apps) {
            if (std::none_of(apps_.begin(), apps_.end(), [&](const auto& app) { return app.exe == exe; })) {
                apps_.push_back({exe, text::wide(exe)});
            }
        }
        appsLoading_ = false;
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    }

    case WM_SETCURSOR:
        if (LOWORD(l) == HTCLIENT) {
            // рука только над тем, что нажимается: журнал и подложка диалога — не кнопки
            const bool clickable = ui_.hot >= 0 && ui_.hot != ActLogScroll && ui_.hot != ActDialogBackdrop &&
                                   ui_.hot != ActSupportPanel && ui_.hot != ActSupportBackdrop;
            SetCursor(LoadCursorW(nullptr, clickable ? IDC_HAND : IDC_ARROW));
            return TRUE;
        }
        break;

    case WM_MOUSEMOVE: {
        if (sceneLive()) {
            const auto area = contentArea(painter_.size());
            targetPointerX_ = std::clamp((float(GET_X_LPARAM(l)) - (area.left + area.right) * .5f) /
                                        std::max(painter_.dp(1.f), (area.right - area.left) * .5f), -1.f, 1.f);
        }
        if (!tracking_) {
            TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hwnd_, 0 };
            TrackMouseEvent(&tme);
            tracking_ = true;
        }
        wheelCursor_.x = -1;
        int id = ui_.hitTest((float)GET_X_LPARAM(l), (float)GET_Y_LPARAM(l));
        if (id != ui_.hot) {
            ui_.hot = id;
            const bool clickable = id >= 0 && id != ActLogScroll && id != ActDialogBackdrop &&
                                   id != ActSupportPanel && id != ActSupportBackdrop;
            SetCursor(LoadCursorW(nullptr, clickable ? IDC_HAND : IDC_ARROW));
            updateTimer();
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return 0;
    }

    case WM_MOUSELEAVE: {
        targetPointerX_ = 0.f;
        tracking_ = false;
        wheelCursor_.x = -1;
        ui_.hot = ActNone;
        ui_.pressed = ActNone;
        updateTimer();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    }

    case WM_MOUSEWHEEL: {
        if (mini_ || tab_ == Tab::Home || dialogOpen_ || support_.visible() || preflightVisible_ || command_.visible()) return 0;
        int delta = GET_WHEEL_DELTA_WPARAM(w);
        if (tab_ == Tab::Settings && ui_.hot == ActLogScroll) {
            // Колесо над журналом крутит журнал. Упёрлись в край — дальше страницу.
            const float before = logScroll_;
            logScroll_ = std::clamp(logScroll_ - float(delta) / float(WHEEL_DELTA) * painter_.dp(54.f),
                                    0.f, settingsView_.logMax());
            if (logScroll_ != before) {
                InvalidateRect(hwnd_, nullptr, FALSE);
                return 0;
            }
        }
        if (editTarget_ == EditTarget::Domain || editTarget_ == EditTarget::CustomDns) closeEditor(false);
        // сколько строк за щелчок, спрашиваем у винды: у кого-то в настройках мыши стоит свое
        UINT lines = 3;
        SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
        if (lines == 0) lines = 3;
        if (lines > 20) lines = 20;   // при "на экран" винда присылает огромное число
        const float step = painter_.dp(24.f) * float(lines);
        setScroll(scrollTarget_[(int)tab_] - float(delta) / float(WHEEL_DELTA) * step);
        // под курсором теперь другая строка, иначе подсветка остается висеть на старой
        POINT cursor = { GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        ScreenToClient(hwnd_, &cursor);
        wheelCursor_ = cursor;
        updateTimer();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    }

    case WM_NCLBUTTONDBLCLK:
        // по полосе заголовка привычно разворачивать окно двойным щелчком
        if (w == HTCAPTION) {
            if (mini_) setMini(false);
            else ShowWindow(hwnd_, IsZoomed(hwnd_) ? SW_RESTORE : SW_MAXIMIZE);
            return 0;
        }
        break;

    case WM_LBUTTONDOWN: {
        int id = ui_.hitTest((float)GET_X_LPARAM(l), (float)GET_Y_LPARAM(l));
        ui_.pressed = id;
        focusVisible_ = false;
        SetCapture(hwnd_);
        if (command_.visible()) {
            if (id == ActCommandField) command_.mouse(painter_, static_cast<float>(GET_X_LPARAM(l)));
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        }
        if (editTarget_ != EditTarget::None && id == editAction_) {
            // ткнули в то же поле - ставим каретку туда, куда попали
            input_.placeCaret(w::caretAt(painter_, editRect_, input_.value(), input_.state().scrollX,
                                         (float)GET_X_LPARAM(l)));
            input_.wake(GetTickCount64());
        } else if (editTarget_ != EditTarget::None && id != ActAddField && id != ActDomainField &&
                   id != ActAppSearch && id != ActServerSearch && id != ActDomainAdd && id != ActAddSubmit &&
                   id != ActCustomDnsField && id != ActCustomDnsSave) {
            // новое название подписки щелчок мимо сохраняет, как в проводнике
            closeEditor(editTarget_ == EditTarget::RenameSubscription);
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    }

    case WM_LBUTTONUP: {
        int id = ui_.hitTest((float)GET_X_LPARAM(l), (float)GET_Y_LPARAM(l));
        int pressed = ui_.pressed;
        ui_.pressed = ActNone;
        ReleaseCapture();
        if (id >= 0 && id == pressed) onClick(id);
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    }

    case WM_CAPTURECHANGED:
        ui_.pressed = ActNone;
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;

    case WM_RBUTTONUP: {
        if (features_.stream || command_.visible()) return 0;
        if (dialogOpen_ || support_.visible()) return 0;
        const int id = ui_.hitTest((float)GET_X_LPARAM(l), (float)GET_Y_LPARAM(l));
        if (id < 0) return 0;
        const size_t index = (size_t)actionIndex(id);
        switch (actionBase(id)) {
        case ActServerBase: case ActServerDelete: case ActServerFav:
            serverMenu(index);
            break;
        case ActSubMenu: case ActSubRefresh: case ActSubDelete: case ActSubSupport:
        case ActSubInfoButton: case ActSubRenew:
            subscriptionMenu(index);
            break;
        case ActConnectionBase:
            onClick(id);
            break;
        default:
            break;
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    }

    case WM_CHAR: {
        if (command_.visible()) {
            if (w >= 32 && w != 127) {
                command_.input().insert(std::wstring(1, static_cast<wchar_t>(w)));
                command_.input().wake(GetTickCount64());
                command_.rebuild(features_.stream ? streamState_ : cached_, features_.stream);
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            return 0;
        }
        if (editTarget_ == EditTarget::None) return 0;
        // управляющие символы обрабатываются в WM_KEYDOWN
        if (w >= 32 && w != 127) {
            input_.insert(std::wstring(1, (wchar_t)w));
            input_.wake(GetTickCount64());
            syncSearch();
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return 0;
    }

    case WM_KEYDOWN:
        if (support_.visible()) {
            const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            if (w == VK_ESCAPE) onClick(ActSupportClose);
            else if (w == VK_TAB) moveFocus((GetKeyState(VK_SHIFT) & 0x8000) != 0);
            else if (ctrl && w == 'C') onClick(ActSupportCopy);
            else if (focusVisible_ && (w == VK_RETURN || w == VK_SPACE)) onClick(focus_);
            return 0;
        }
        if (features_.stream && w == 'V' && (GetKeyState(VK_CONTROL) & 0x8000) != 0) return 0;
        if (w == 'K' && (GetKeyState(VK_CONTROL) & 0x8000) != 0) {
            toggleCommand();
            return 0;
        }
        if (command_.visible()) {
            if (w == VK_ESCAPE) closeCommand();
            else if (w == VK_RETURN) executeCommand(command_.selected());
            else if (w == VK_UP || w == VK_DOWN) command_.move(w == VK_UP ? -1 : 1);
            else {
                const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
                const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
                if (!(features_.stream && ctrl && w == 'V')) command_.input().key(w, ctrl, shift, hwnd_);
                command_.input().wake(GetTickCount64());
                command_.rebuild(features_.stream ? streamState_ : cached_, features_.stream);
            }
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        }
        if (w == VK_TAB && editTarget_ == EditTarget::None) {
            moveFocus((GetKeyState(VK_SHIFT) & 0x8000) != 0);
            return 0;
        }
        if (dialogOpen_) {
            if (w == VK_RETURN || w == VK_SPACE) {
                // в диалоге Enter жмёт выбранную Tab-ом кнопку, без выбора — главную
                if (focusVisible_ && focus_ == ActDialogSecondary) closeDialog(false);
                else closeDialog(true);
            } else if (w == VK_ESCAPE) {
                closeDialog(false);
            }
            focusVisible_ = false;
            return 0;
        }
        if (preflightVisible_ && w == VK_ESCAPE) {
            preflightVisible_ = false;
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        }
        if (focusVisible_ && editTarget_ == EditTarget::None && (w == VK_RETURN || w == VK_SPACE) &&
            std::any_of(ui_.zones.begin(), ui_.zones.end(), [this](const Zone& zone) { return zone.id == focus_; })) {
            onClick(focus_);
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        }
        if (w == VK_ESCAPE && focusVisible_) {
            focusVisible_ = false;
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        }
        if (editTarget_ == EditTarget::None && (GetKeyState(VK_CONTROL) & 0x8000) != 0 && w >= '1' && w < '1' + kTabCount) {
            setTab(static_cast<Tab>(w - '1'));
            return 0;
        }
        if (editTarget_ != EditTarget::None) {
            const unsigned before = input_.revision();
            const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            switch (input_.key(w, ctrl, shift, hwnd_)) {
            case TextInput::Key::Commit: closeEditor(true); return 0;
            case TextInput::Key::Cancel: closeEditor(false); return 0;
            case TextInput::Key::Handled:
                // от стрелок список дергаться не должен, поэтому фильтр трогаем
                // только когда текст правда изменился
                if (input_.revision() != before) syncSearch();
                InvalidateRect(hwnd_, nullptr, FALSE);
                return 0;
            case TextInput::Key::Ignored: break;
            }
        }
        if (w == 'V' && (GetKeyState(VK_CONTROL) & 0x8000) != 0) {
            if (features_.stream) return 0;
            // Ctrl+V без открытого поля: на маршрутах это сайты, в остальных местах —
            // ключ или подписка. Искать кнопку "вставить" для этого не нужно.
            if (tab_ == Tab::Routes) {
                const std::wstring value = clip::get(hwnd_);
                if (value.empty()) say("В буфере обмена ничего нет");
                else model_.addDomains(text::narrow(value));
            } else {
                pasteFromClipboard();
            }
            return 0;
        }
        if (w == VK_SPACE && (mini_ || tab_ == Tab::Home)) { onClick(ActConnect); return 0; }
        if (w == 'M' && (GetKeyState(VK_CONTROL) & 0x8000) != 0) { setMini(!mini_); return 0; }
        if (mini_) break;
        if (w == VK_F5 && tab_ == Tab::Diagnostics) { startDiagnostics(false); return 0; }
        if (w == VK_F5 && tab_ == Tab::Servers) { model_.refreshAll(); return 0; }
        if (w == VK_F5 && tab_ == Tab::Routes) { refreshApps(); return 0; }
        if (tab_ != Tab::Home && (w == VK_NEXT || w == VK_PRIOR || w == VK_HOME || w == VK_END)) {
            const auto area = contentArea(painter_.size());
            float page = area.bottom - area.top - desktop::headerInset(painter_, tab_);
            setScroll(w == VK_HOME ? 0.f : w == VK_END ? contentHeight_ :
                      scrollTarget_[(int)tab_] + (w == VK_NEXT ? page : -page));
            updateTimer();
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        }
        break;

    case WM_CLOSE:
        closeCommand();
        savePlacement();
        preflightVisible_ = false;
        ShowWindow(hwnd_, SW_HIDE);  // закрытие прячет в трей, выход через меню трея
        return 0;

    case WM_QUERYENDSESSION:
        return TRUE;

    case WM_ENDSESSION:
        // Винда закрывает сеанс и просто прибьет нас следом. Ядро надо погасить самим:
        // после TerminateProcess в системе остается живой сетевой адаптер, и при
        // следующем входе туннель уже не поднимется.
        if (w) {
            destroying_ = true;
            diagnosticsScan_.stop();
            controller_.shutdown();
        }
        return 0;

    case WM_POWERBROADCAST:
        if (!destroying_ && (w == PBT_APMRESUMEAUTOMATIC || w == PBT_APMRESUMESUSPEND)) {
            if (w == PBT_APMRESUMEAUTOMATIC) recordDiagnosticEvent(L"Windows вышла из сна");
            controller_.onResume();
        }
        return TRUE;

    case WM_DESTROY:
        if (IsWindowVisible(hwnd_)) savePlacement();
        destroying_ = true;
        KillTimer(hwnd_, kRunOnceTimer);
        KillTimer(hwnd_, kWifiTimer);
        KillTimer(hwnd_, kPaintRetryTimer);
        program_.reset();
        netWatch_.stop();
        KillTimer(hwnd_, kNetworkTimer);
        diagnosticsScan_.stop();
        // сначала фоновые задачи: они дергают окно, и доработать после его смерти им нельзя
        controller_.shutdown();
        if (appsWorker_.joinable()) appsWorker_.join();
        model_.stop();
        // запись прошлого сеанса, оборванного падением, тоже вернём как было
        sysproxy::restore();
        KillTimer(hwnd_, kTickTimer);
        KillTimer(hwnd_, kSubTimer);
        KillTimer(hwnd_, kHealthTimer);
        KillTimer(hwnd_, kUpdateTimer);
        tray_.remove();
        painter_.discard();
        PostQuitMessage(0);
        return 0;
    }

    return DefWindowProcW(hwnd_, msg, w, l);
}

// --- отрисовка ---

D2D1_RECT_F MainWindow::contentArea(D2D1_SIZE_F size) const {
    return desktop::workspace(painter_, size);
}

void MainWindow::setScroll(float value) {
    D2D1_RECT_F area = contentArea(painter_.size());
    float view = area.bottom - area.top - desktop::headerInset(painter_, tab_);
    float maxScroll = contentHeight_ - view;
    if (maxScroll < 0) maxScroll = 0;
    if (value < 0) value = 0;
    if (value > maxScroll) value = maxScroll;
    scrollTarget_[(int)tab_] = value;
    if (!animations_) scroll_[(int)tab_] = value;
}

void MainWindow::updateMotion() {
    BOOL enabled = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0);
    animations_ = enabled != FALSE;
}

// Сколько времени прошло с прошлого кадра, и что из этого нужно подвинуть.
bool MainWindow::animate() {
    if (!qpcFreq_) {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        qpcFreq_ = f.QuadPart;
    }
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    float dt = lastFrame_ ? float(double(now.QuadPart - lastFrame_) / double(qpcFreq_)) : 0.f;
    lastFrame_ = now.QuadPart;
    // после паузы вроде перетаскивания окна не проматываем анимацию рывком
    if (dt > 0.1f) dt = 0.1f;
    // Кадр по развёрткам показывается ровно через целое число периодов: двигаем на это
    // время, а не на замеренное, которое гуляет на миллисекунду-другую.
    if (painter_.paced()) dt = pace::snapToVsync(dt, float(1.0 / refreshHz()));

    const VpnState vpn = controller_.snapshot().vpn;
    const bool running = vpn == VpnState::Running;
    const bool starting = vpn == VpnState::Starting;
    bool moving = ui_.animate(dt, animations_);

    // Угол идёт от настоящего времени, поэтому частота кадров на скорость не влияет.
    // Темп вращения выбирает render(): см. ui/Pace.h.
    if (discMoving() && (running || starting)) {
        angle_ = std::fmod(angle_ + dt * (starting ? 90.f : 24.f), 360.f);
    }

    // экспоненциальное приближение: не зависит от частоты кадров, на 60 и на 165 одинаково
    auto approach = [&](float& current, float target, float speed, float tolerance) {
        if (current == target) return;
        if (!animations_ || dt <= 0.f) {
            current = target;
            return;
        }
        current += (target - current) * (1.f - std::exp(-dt * speed));
        if (std::abs(target - current) < tolerance) current = target;
        else moving = true;
    };
    approach(pointerX_, animations_ ? targetPointerX_ : 0.f, 8.f, .001f);
    // помедленнее, чем было: иначе щелчок колеса успевает доехать до следующего и прокрутка идет ступеньками
    approach(scroll_[(int)tab_], scrollTarget_[(int)tab_], 17.f, 0.15f);

    bool hasToast = false;
    {
        std::lock_guard<std::mutex> lock(toastMutex_);
        hasToast = !toast_.empty();
        if (hasToast) {
            toastShown_ = toast_;
            toastShownAction_ = toastAction_;
            toastShownLabel_ = toastActionLabel_;
        }
    }
    approach(toastFade_, hasToast ? 1.f : 0.f, 14.f, 0.004f);
    approach(dialogFade_, dialogOpen_ ? 1.f : 0.f, 16.f, 0.004f);

    // Атмосфера темы. Её кадры не держат окно на частоте монитора: темп фона
    // выбирает render() через ambientSync.
    if (atmosphere_) atmosphere_->update(dt, painter_.size(), painter_.dp(1.f), pointerX_, sceneLive());
    return moving;
}

D2D1_COLOR_F MainWindow::ambientTarget() const {
    const auto& connection = controller_.snapshot();
    if (connection.checking || connection.vpn == VpnState::Starting || connection.vpn == VpnState::Stopping) return theme::warning;
    if (connection.vpn == VpnState::Running) return controller_.stats().unreachable() ? theme::danger : theme::success;
    if (connection.vpn == VpnState::Error) return theme::danger;
    return theme::accent;
}

bool MainWindow::discMoving() const {
    return animations_ && (mini_ || (theme::motion() && atmosphere_ && tab_ == Tab::Home));
}

bool MainWindow::ambientWanted() const {
    const VpnState vpn = controller_.snapshot().vpn;
    return sceneLive() || (discMoving() && (vpn == VpnState::Running || vpn == VpnState::Starting));
}

pace::Window MainWindow::windowState() const {
    pace::Window window;
    window.visible = IsWindowVisible(hwnd_) != FALSE;
    window.minimized = IsIconic(hwnd_) != FALSE;
    DWORD cloaked = 0;
    window.cloaked = SUCCEEDED(DwmGetWindowAttribute(hwnd_, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0;
    window.occluded = painter_.occluded();
    window.foreground = GetForegroundWindow() == hwnd_;
    return window;
}

void MainWindow::updateTimer() {
    // Таймер остался только для редких дел. Анимацию гонит цикл кадров в render(),
    // потому что WM_TIMER выше 64 кадров не умеет и его вытесняет колесико мыши.
    UINT interval = 0;
    if (!destroying_ && IsWindowVisible(hwnd_) && !IsIconic(hwnd_)) {
        if (controller_.snapshot().vpn == VpnState::Running) interval = 1000;
        if (interval == 0 && !mini_ && tab_ == Tab::Settings) interval = 2000;
        if (editTarget_ != EditTarget::None) interval = 100;   // мигание каретки
        if (command_.visible()) interval = 100;
        {
            std::lock_guard<std::mutex> lock(toastMutex_);
            if (!toast_.empty()) interval = 100;
        }
        if (ambientWanted()) {
            // По развёрткам кадры заказывает сам render(); таймеру остаётся заметить,
            // что закрытое окно снова видно. На старой цели темп по-прежнему держит таймер.
            const pace::Window window = windowState();
            const unsigned ambient = painter_.paced()
                ? pace::recheckInterval(window)
                : pace::ambientInterval(controller_.snapshot().vpn == VpnState::Starting, window);
            if (ambient != 0 && (interval == 0 || ambient < interval)) interval = ambient;
        }
    }
    if (!destroying_ && (wifiRead_.valid() || logRead_.valid())) {
        interval = interval ? std::min(interval, 50u) : 50u;
    }
    if (interval == timerInterval_) return;
    KillTimer(hwnd_, kTickTimer);
    timerInterval_ = interval;
    if (interval) SetTimer(hwnd_, kTickTimer, interval, nullptr);
}

// Частота монитора, на котором окно. Кешируем по монитору: спрашивать систему каждый
// кадр незачем, а переезд окна на другой монитор меняет ответ.
double MainWindow::refreshHz() {
    HMONITOR monitor = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
    if (monitor == refreshMonitor_ && refreshHz_ > 0.0) return refreshHz_;
    refreshMonitor_ = monitor;
    refreshHz_ = 60.0;
    MONITORINFOEXW info = {};
    info.cbSize = sizeof(info);
    DEVMODEW mode = {};
    mode.dmSize = sizeof(mode);
    if (GetMonitorInfoW(monitor, &info) && EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode) &&
        mode.dmDisplayFrequency > 1) {
        const DWORD hz = mode.dmDisplayFrequency;
        // 59, 119, 143… — это телевизионные 59,94 и родня, а не целые герцы
        const bool ntsc = hz == 23 || hz == 29 || hz == 47 || hz == 59 || hz == 71 || hz == 119 || hz == 143 || hz == 239;
        refreshHz_ = ntsc ? double(hz + 1) * 1000.0 / 1001.0 : double(hz);
    }
    return refreshHz_;
}

void MainWindow::render() {
    if (IsIconic(hwnd_)) return;
    if (!painter_.ready() && !painter_.create(hwnd_, dpi_)) return;

    const bool moving = animate();

    ui_.reset();
    ui_.offsetY = 0.f;
    painter_.begin(theme::background);
    D2D1_SIZE_F size = painter_.size();

    if (mini_) drawMiniPlayer(size);
    else drawFull(size);

    if (command_.visible()) command_.draw(ui_, D2D1::RectF(0.f, titleBarH(), size.width, size.height));
    drawChrome(size);
    if (!command_.visible() && !support_.visible()) drawToast(size);
    drawFocus();

    // Темп кадров. Переходы и наведение — на каждой развёртке, иначе они вязнут.
    // Фон (пластинка, снег, туман) — через целое число развёрток, около 60 кадров
    // на виду и 30 за другими окнами: ровно, без рывков таймера.
    const bool animating = moving || ui_.needsFrame;
    const unsigned ambientSync = ambientWanted() ? pace::ambientSync(refreshHz(), windowState()) : 0;
    painter_.setSyncInterval(animating || ambientSync == 0 ? 1 : ambientSync);

    if (!painter_.end()) {
        painter_.discard();
        painter_.create(hwnd_, dpi_);
        InvalidateRect(hwnd_, nullptr, FALSE);
    } else if (painter_.paced()) {
        // Следующий кадр заказываем главному циклу: он нарисует его, когда swap chain
        // отпустит место, — ровно к нужной развёртке. Поток окна при этом свободен:
        // мышь, перетаскивание окна и диалоги не ждут кадров.
        frameWanted_ = (animating || ambientSync != 0 || painter_.presentDeferred()) &&
                       IsWindowVisible(hwnd_) && !IsIconic(hwnd_) && !painter_.occluded();
    } else if (painter_.presentDeferred() && IsWindowVisible(hwnd_)) {
        SetTimer(hwnd_, kPaintRetryTimer, 16, nullptr);
    } else if (animating && IsWindowVisible(hwnd_)) {
        // старая цель Direct2D сама ждёт развёртку в EndDraw
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
    updateTimer();
}

void MainWindow::drawFull(D2D1_SIZE_F size) {
    // Атмосфера темы: фон лежит за панелью и карточками, передний план — поверх всего,
    // кроме диалогов и сообщений.
    const bool live = sceneLive();
    if (atmosphere_) atmosphere_->drawBack(painter_, size, ambientTarget(), 0.f, live);

    drawSidebar(size);

    D2D1_RECT_F area = contentArea(size);
    ViewContext context = makeContext();
    if (features_.stream && (tab_ == Tab::Routes || tab_ == Tab::Settings || tab_ == Tab::Diagnostics)) {
        drawPrivatePage(ui_, area);
        contentHeight_ = 0.f;
    } else switch (tab_) {
    case Tab::Home:     contentHeight_ = homeView_.draw(context, area); break;
    case Tab::Servers:  contentHeight_ = serversView_.draw(context, area); break;
    case Tab::Routes:   contentHeight_ = routesView_.draw(context, area); break;
    case Tab::Connections: contentHeight_ = connectionsView_.draw(context, area); break;
    case Tab::Diagnostics:
        contentHeight_ = diagnosticsView_.draw(ui_, area, scroll(), diagnosticReport_,
                                               controller_.snapshot(), vpnResultStale(), diagnosticEvents_);
        break;
    case Tab::Settings: contentHeight_ = settingsView_.draw(context, area); break;
    case Tab::Tools: contentHeight_ = drawTools(ui_, area, scroll(), toolPage_, features_, network_); break;
    }

    // длинная строка не влезает в поле, поэтому держим каретку в видимой части
    if (editTarget_ != EditTarget::None) {
        auto zone = std::find_if(ui_.zones.begin(), ui_.zones.end(),
                                 [this](const Zone& item) { return item.id == editAction_; });
        if (zone != ui_.zones.end()) {
            editRect_ = zone->rect;
            const float room = (editRect_.right - painter_.dp(10.f)) - (editRect_.left + painter_.dp(14.f));
            const float caretX = painter_.measure(input_.value().substr(0, input_.state().caret),
                                                  Font::BodyLarge, 100000.f).width;
            const float total = painter_.measure(input_.value(), Font::BodyLarge, 100000.f).width;
            float shift = input_.state().scrollX;
            if (caretX - shift > room - painter_.dp(6.f)) shift = caretX - room + painter_.dp(6.f);
            if (caretX - shift < 0.f) shift = caretX;
            shift = std::clamp(shift, 0.f, std::max(0.f, total - room + painter_.dp(6.f)));
            if (shift != input_.state().scrollX) {
                input_.setScrollX(shift);
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
        }
    }

    const float oldScroll = scroll();
    setScroll(scrollTarget_[(int)tab_]);
    // Удаление последней строки не должно оставлять экран за концом списка.
    float viewport = area.bottom - area.top - desktop::headerInset(painter_, tab_);
    scroll_[(int)tab_] = std::clamp(scroll(), 0.f, std::max(0.f, contentHeight_ - viewport));
    if (scroll() != oldScroll) InvalidateRect(hwnd_, nullptr, FALSE);

    if (atmosphere_) atmosphere_->drawFront(painter_, size, live);
    drawApplyPill(contentArea(size));
    drawDialog(size);
    support_.draw(ui_, D2D1::RectF(0.f, titleBarH(), size.width, size.height));

    // после прокрутки под курсором уже другая строка, иначе подсветка висит на старой
    if (wheelCursor_.x >= 0) {
        int id = ui_.hitTest((float)wheelCursor_.x, (float)wheelCursor_.y);
        if (id != ui_.hot) {
            ui_.hot = id;
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
    }

    if (!features_.stream && !dialogOpen_ && !support_.visible() && preflightVisible_) {
        diagnosticsView_.drawPreflight(ui_, contentArea(size),
                                       controller_.snapshot(), cached_.settings.transport == Transport::Tunnel);
    }
}

void MainWindow::drawMiniPlayer(D2D1_SIZE_F size) {
    const auto& connection = controller_.snapshot();
    const auto& stats = controller_.stats();
    MiniStatus view;
    view.connected = connection.vpn == VpnState::Running;
    view.busy = connection.busy;
    view.angle = angle_;
    view.tint = ambientTarget();
    view.status = connection.checking ? L"Проверка подключения" : statusText(connection.vpn);
    if (view.connected && stats.unreachable()) view.status = L"Сервер не отвечает";
    if (view.connected && !stats.unreachable()) view.latency = stats.latency();
    view.server = view.connected ? (!cachedActive_.empty() ? cachedActive_ : text::wide(connection.server.name))
                                 : hasCachedServer_ ? text::wide(cachedServer_.name) : L"Выбрать сервер";
    if (view.server.empty()) view.server = L"Выбрать сервер";
    if (runPhase_ == RunPhase::Waiting) view.session = L"Ждём VPN";
    else if (runPhase_ == RunPhase::Running) view.session = runName_;
    else if (runPhase_ == RunPhase::Finishing) view.session = L"Завершаем сеанс";
    if (features_.stream) {
        if (view.server != L"Выбрать сервер") view.server = L"Сервер VPN";
        if (!view.session.empty()) view.session = L"Сеанс приложения";
        view.canLaunch = false;
    }

    const float pad = painter_.dp(16.f);
    drawMini(ui_, D2D1::RectF(pad, titleBarH() + painter_.dp(4.f), size.width - pad, size.height - pad), view);
}

void MainWindow::drawChrome(D2D1_SIZE_F size) {
    const wchar_t* runLabel = features_.stream ? nullptr
        : runPhase_ == RunPhase::Idle ? L"Запуск с VPN" : L"Сеанс приложения";
    const float left = desktop::drawTitle(ui_, size, mini_, miniPinned_, IsZoomed(hwnd_) != FALSE,
                                          features_.stream, runLabel);
    if (!mini_ && atmosphere_) {
        atmosphere_->drawTitle(painter_, painter_.dp(features_.stream ? 288.f : 150.f), left,
                               painter_.dp(5.f), painter_.dp(1.f));
    }
}

void MainWindow::drawSidebar(D2D1_SIZE_F size) {
    const auto& connection = controller_.snapshot();
    const bool canRecover = (connection.recovering || connection.guardHeld) && !connection.busy;
    const bool busy = connection.busy || connection.checking ||
        (!canRecover && (connection.vpn == VpnState::Starting || connection.vpn == VpnState::Stopping));
    const bool canConnect = hasCachedServer_ || canRecover || connection.vpn == VpnState::Running;
    desktop::drawSidebar(ui_, size, tab_, !cachedUpdate_.empty(), tab_ != Tab::Home, !busy && canConnect, ambientTarget());
}

void MainWindow::moveFocus(bool back) {
    // Порядок — порядок отрисовки: слева направо и сверху вниз, как читается экран.
    std::vector<int> order;
    const auto skip = [this](int id) {
        if (support_.visible()) return !SupportView::isAction(id);
        if (id == ActLogScroll || id == ActDialogBackdrop || id == ActToast) return true;
        // под диалогом ничего не выбирается, кроме его кнопок
        return dialogOpen_ && id != ActDialogPrimary && id != ActDialogSecondary;
    };
    for (const Zone& zone : ui_.zones) {
        if (skip(zone.id) || std::find(order.begin(), order.end(), zone.id) != order.end()) continue;
        order.push_back(zone.id);
    }
    if (order.empty()) return;
    auto at = std::find(order.begin(), order.end(), focus_);
    if (!focusVisible_ || at == order.end()) {
        focus_ = back ? order.back() : order.front();
    } else if (back) {
        focus_ = at == order.begin() ? order.back() : *(at - 1);
    } else {
        focus_ = (at + 1) == order.end() ? order.front() : *(at + 1);
    }
    focusVisible_ = true;
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::drawFocus() {
    if (!focusVisible_) return;
    auto zone = std::find_if(ui_.zones.begin(), ui_.zones.end(), [this](const Zone& item) { return item.id == focus_; });
    if (zone == ui_.zones.end()) return;
    Painter& p = painter_;
    const auto r = w::inset(zone->rect, -p.dp(3.f), -p.dp(3.f));
    const float radius = std::min(p.dp(14.f), (r.bottom - r.top) * .5f);
    p.roundBorder(r, radius, theme::accentBright, p.dp(2.f));
}

void MainWindow::drawApplyPill(D2D1_RECT_F area) {
    const auto& connection = controller_.snapshot();
    if (tab_ == Tab::Home || !model_.needReconnect() || connection.vpn != VpnState::Running || connection.busy) return;
    Painter& p = painter_;
    const std::wstring label = L"Изменения применятся после переподключения";
    const std::wstring button = L"Применить";
    const float height = p.dp(52.f);
    const float buttonW = w::buttonWidth(p, button, glyph::refresh, p.dp(38.f));
    const float width = std::min(area.right - area.left,
                                 p.measure(label, Font::BodyMedium, 10000.f).width + buttonW + p.dp(72.f));
    const float cx = (area.left + area.right) * .5f;
    const auto r = D2D1::RectF(cx - width * .5f, area.bottom - height - p.dp(4.f), cx + width * .5f, area.bottom - p.dp(4.f));
    p.shadow(r, height * .5f, p.dp(18.f), .5f, p.dp(4.f));
    p.roundGradient(r, height * .5f, theme::surfaceHover, theme::surfaceHigh, Grad::Vertical);
    p.roundBorderGradient(r, height * .5f, w::alpha(theme::warning, .45f), w::alpha(theme::warning, .08f), 1.f, Grad::Vertical);
    p.text(glyph::refresh, Font::Icon, D2D1::RectF(r.left + p.dp(18.f), r.top, r.left + p.dp(40.f), r.bottom),
           theme::warning, Align::Center, VAlign::Middle);
    p.text(label, Font::BodyMedium, D2D1::RectF(r.left + p.dp(48.f), r.top, r.right - buttonW - p.dp(16.f), r.bottom),
           theme::text, Align::Left, VAlign::Middle);
    w::primaryButton(ui_, D2D1::RectF(r.right - buttonW - p.dp(7.f), r.top + p.dp(7.f), r.right - p.dp(7.f), r.bottom - p.dp(7.f)),
                     button, glyph::refresh, ActApplySettings);
}

void MainWindow::drawDialog(D2D1_SIZE_F size) {
    if (dialogFade_ <= 0.004f) return;
    Painter& p = painter_;
    const float fade = std::clamp(dialogFade_, 0.f, 1.f);
    // Затемняем всё под заголовком окна: кнопки свернуть и закрыть остаются доступны.
    const auto backdrop = D2D1::RectF(0.f, titleBarH(), size.width, size.height);
    p.rect(backdrop, w::alpha(theme::shade, .55f * fade));
    if (!dialogOpen_) return;
    ui_.zone(backdrop, ActDialogBackdrop);

    const float width = std::min(p.dp(520.f), size.width - p.dp(48.f));
    const float pad = p.dp(28.f);
    const float textWidth = width - pad * 2.f;
    // длинный текст не выталкивает кнопки за край окна: лишнее обрезается
    const float bodyH = std::min(p.paragraphHeight(dialog_.body, Font::BodyLarge, textWidth),
                                 std::max(p.dp(60.f), size.height - titleBarH() - p.dp(220.f)));
    const float buttonsH = p.dp(44.f);
    // QR берёт столько места, сколько осталось, но не меньше, чем читает камера телефона
    const float qrMax = std::max(p.dp(150.f), std::min(p.dp(300.f), width - pad * 2.f));
    const float qrSide = dialog_.qrSize > 0
        ? std::clamp(size.height - titleBarH() - bodyH - p.dp(250.f), p.dp(150.f), qrMax)
        : 0.f;
    const float qrBlock = qrSide > 0.f ? qrSide + p.dp(18.f) : 0.f;
    const float height = pad + p.dp(34.f) + p.dp(10.f) + qrBlock + bodyH + p.dp(26.f) + buttonsH + pad;
    const float lift = (1.f - fade) * p.dp(12.f);
    const auto card = D2D1::RectF((size.width - width) * .5f, (size.height - height) * .5f + lift,
                                  (size.width + width) * .5f, (size.height + height) * .5f + lift);
    p.shadow(card, p.dp(24.f), p.dp(32.f), .6f, p.dp(8.f));
    p.roundGradient(card, p.dp(24.f), theme::surfaceHigh, theme::surface, Grad::Vertical);
    p.roundBorderGradient(card, p.dp(24.f), theme::sheen(), w::alpha(theme::sheen(), .02f), 1.f, Grad::Vertical);
    ui_.zone(card, ActDialogBackdrop);

    float y = card.top + pad;
    p.text(dialog_.title, Font::TitleLarge, D2D1::RectF(card.left + pad, y, card.right - pad, y + p.dp(34.f)),
           theme::text, Align::Left, VAlign::Middle);
    y += p.dp(44.f);
    if (qrSide > 0.f) {
        const float cx = (card.left + card.right) * .5f;
        const auto box = D2D1::RectF(cx - qrSide * .5f, y, cx + qrSide * .5f, y + qrSide);
        // белая подложка со скруглением: сам код квадратный, тихая зона у него своя
        p.round(box, p.dp(14.f), D2D1::ColorF(0xFFFFFF));
        p.qrCode(dialog_.qr, dialog_.qrSize, w::inset(box, p.dp(6.f), p.dp(6.f)));
        y += qrBlock;
    }
    p.pushClip(D2D1::RectF(card.left + pad, y, card.right - pad, y + bodyH + p.dp(2.f)));
    p.paragraph(dialog_.body, Font::BodyLarge, D2D1::RectF(card.left + pad, y, card.right - pad, y + bodyH + p.dp(4.f)),
                theme::textSecond);
    p.popClip();
    y += bodyH + p.dp(26.f);

    float right = card.right - pad;
    const float primaryW = w::buttonWidth(p, dialog_.primary, nullptr, buttonsH);
    w::primaryButton(ui_, D2D1::RectF(right - primaryW, y, right, y + buttonsH), dialog_.primary, nullptr, ActDialogPrimary);
    right -= primaryW + p.dp(10.f);
    if (!dialog_.secondary.empty()) {
        const float secondaryW = w::buttonWidth(p, dialog_.secondary, nullptr, buttonsH);
        w::secondaryButton(ui_, D2D1::RectF(right - secondaryW, y, right, y + buttonsH), dialog_.secondary, nullptr,
                           ActDialogSecondary);
    }
}

void MainWindow::drawToast(D2D1_SIZE_F size) {
    if (features_.stream) return;
    if (toastFade_ <= 0.004f || toastShown_.empty()) return;
    Painter& p = painter_;
    const float fade = std::clamp(toastFade_, 0.f, 1.f);

    const float iconRoom = p.dp(34.f);
    const bool hasAction = toastShownAction_ != ActNone && !toastShownLabel_.empty();
    const float actionW = hasAction ? p.measure(toastShownLabel_, Font::LabelLarge, 1000.f).width + p.dp(32.f) : 0.f;
    float width = std::min(p.measure(toastShown_, Font::BodyLarge, size.width).width + iconRoom + p.dp(38.f) + actionW,
                           size.width - sidebarW() - p.dp(48.f));
    const float height = p.dp(48.f);
    // держим сообщение сверху по центру: внизу на главной лежит карточка сервера и они налезают
    const float cx = sidebarW() + (size.width - sidebarW()) / 2.f;
    // пока проявляется, сообщение съезжает сверху
    const float top = titleBarH() + p.dp(14.f) - (1.f - fade) * p.dp(16.f);
    D2D1_RECT_F r = D2D1::RectF(cx - width / 2, top, cx + width / 2, top + height);

    auto faded = [fade](D2D1_COLOR_F color) {
        return D2D1::ColorF(color.r, color.g, color.b, color.a * fade);
    };

    p.shadow(r, height / 2, p.dp(20.f), 0.55f * fade, p.dp(6.f));
    p.roundGradient(r, height / 2, faded(theme::surfaceHover), faded(theme::surfaceHigh), Grad::Vertical);
    p.roundBorderGradient(r, height / 2, faded(theme::sheen()), faded(w::alpha(theme::sheen(), 0.02f)),
                          1.f, Grad::Vertical);

    // кружок с галочкой слева, чтобы сообщение читалось как ответ на действие
    D2D1_POINT_2F mark = D2D1::Point2F(r.left + p.dp(25.f), (r.top + r.bottom) / 2.f);
    p.circle(mark, p.dp(11.f), faded(w::alpha(theme::accent, 0.22f)));
    p.text(glyph::check, Font::Icon,
           D2D1::RectF(mark.x - p.dp(11.f), mark.y - p.dp(11.f), mark.x + p.dp(11.f), mark.y + p.dp(11.f)),
           faded(theme::accentBright), Align::Center, VAlign::Middle);
    p.text(toastShown_, Font::BodyLarge,
           D2D1::RectF(r.left + iconRoom + p.dp(10.f), r.top, r.right - p.dp(18.f) - actionW, r.bottom),
           faded(theme::text), Align::Left, VAlign::Middle);
    if (fade < 0.5f) return;
    ui_.zone(r, ActToast);
    if (hasAction) {
        const auto button = D2D1::RectF(r.right - actionW - p.dp(8.f), r.top + p.dp(7.f), r.right - p.dp(8.f), r.bottom - p.dp(7.f));
        const float hover = ui_.hoverAmount(toastShownAction_);
        p.round(button, (button.bottom - button.top) * .5f, faded(w::alpha(theme::accent, .16f + hover * .14f)));
        p.text(toastShownLabel_, Font::LabelLarge, button, faded(theme::accentBright), Align::Center, VAlign::Middle);
        ui_.zone(button, toastShownAction_);
    }
}

// --- меню ---

namespace {

struct MenuItem {
    std::wstring text;
    bool enabled = true;
    bool checked = false;
};

// Системное меню у курсора. Пустой текст — разделитель. Возвращает номер пункта с 1, 0 — мимо.
UINT popupMenu(HWND owner, const std::vector<MenuItem>& items) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return 0;
    for (size_t i = 0; i < items.size(); ++i) {
        if (items[i].text.empty()) {
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            continue;
        }
        UINT flags = MF_STRING | (items[i].enabled ? 0 : MF_GRAYED) | (items[i].checked ? MF_CHECKED : 0);
        AppendMenuW(menu, flags, static_cast<UINT_PTR>(i + 1), items[i].text.c_str());
    }
    POINT point{};
    GetCursorPos(&point);
    SetForegroundWindow(owner);
    const UINT choice = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, point.x, point.y, 0, owner, nullptr);
    DestroyMenu(menu);
    return choice;
}

} // namespace

void MainWindow::showQr(const std::wstring& title, const std::string& payload, const std::wstring& hint) {
    const qr::Code code = qr::encode(payload);
    if (code.size == 0) {
        say("Ссылка слишком длинная для QR-кода. Скопируйте её текстом");
        return;
    }
    Dialog dialog{ title, hint, L"Готово", L"Скопировать", nullptr,
                   [this, payload] { say(clip::put(hwnd_, text::wide(payload)) ? "Скопировано" : "Не получилось скопировать"); } };
    dialog.qr = code.modules;
    dialog.qrSize = code.size;
    ask(std::move(dialog));
}

void MainWindow::openLink(const std::string& url) {
    // Ссылки приходят из ответа панели: открываем только веб и Telegram.
    if (!isOpenableLink(url)) {
        say("Эту ссылку открыть нельзя");
        return;
    }
    ShellExecuteW(hwnd_, L"open", text::wide(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void MainWindow::subscriptionMenu(size_t index) {
    if (index >= cached_.subscriptions.size()) return;
    const Subscription sub = cached_.subscriptions[index];
    const std::vector<MenuItem> items = {
        { L"Обновить сейчас" },
        { L"Переименовать" },
        { L"Скопировать ссылку подписки" },
        { L"Открыть страницу подписки", !sub.webPageUrl.empty() },
        { L"Написать в поддержку", !sub.supportUrl.empty() },
        { L"" },
        { L"Удалить подписку" },
        { L"" },
        { L"QR-код для телефона" },
    };
    switch (popupMenu(hwnd_, items)) {
    case 1: model_.refresh(sub.id); break;
    case 2:
        renameSubId_ = sub.id;
        openEditor(EditTarget::RenameSubscription, ActSubRename + static_cast<int>(index), text::wide(sub.name));
        break;
    case 3:
        // ссылка подписки — ключ к аккаунту у провайдера, но копирует её сам человек
        say(clip::put(hwnd_, text::wide(sub.url)) ? "Ссылка подписки скопирована" : "Не получилось скопировать");
        break;
    case 4: openLink(sub.webPageUrl); break;
    case 5: openLink(sub.supportUrl); break;
    case 7: {
        // по id, а не по номеру: пока меню было открыто, список мог обновиться
        const std::string name = model_.deleteSubscription(sub.id);
        if (!name.empty()) notice(L"Подписка «" + text::wide(name) + L"» удалена", ActUndo, L"Вернуть", 9000);
        break;
    }
    case 9:
        showQr(L"Подписка «" + text::wide(sub.name) + L"»", sub.url,
               L"Отсканируйте камерой в Vinyl на телефоне или другом клиенте. Это доступ к вашей подписке: "
               L"не показывайте код посторонним.");
        break;
    default: break;
    }
}

void MainWindow::serverMenu(size_t index) {
    if (index >= cached_.servers.size()) return;
    const Server server = cached_.servers[index];
    const bool broken = !server.unsupported.empty();
    const bool favorite = cached_.favorites.count(server.id) > 0;
    const bool running = controller_.snapshot().vpn == VpnState::Running;
    const std::vector<MenuItem> items = {
        { running ? L"Переключиться на этот сервер" : L"Выбрать", !broken && cached_.selectedId != server.id },
        { L"Проверить задержку", !broken },
        { favorite ? L"Убрать из избранного" : L"В избранное" },
        { L"Скопировать ключ" },
        { L"" },
        { L"Удалить сервер" },
        { L"" },
        { L"QR-код для телефона" },
    };
    switch (popupMenu(hwnd_, items)) {
    case 1: chooseServer(server.id); break;
    case 2: model_.pingOne(server.id); break;
    case 3: model_.toggleFavorite(server.id); break;
    case 4: say(clip::put(hwnd_, text::wide(server.link)) ? "Ключ скопирован" : "Не получилось скопировать"); break;
    case 6: {
        const std::string name = model_.deleteServer(server.id);
        if (!name.empty()) notice(L"Сервер «" + text::wide(name) + L"» удалён", ActUndo, L"Вернуть", 7000);
        break;
    }
    case 8:
        showQr(text::wide(server.name.empty() ? server.host : server.name), server.link,
               L"Отсканируйте камерой в Vinyl на телефоне или другом клиенте. Это ключ доступа к серверу: "
               L"не показывайте код посторонним.");
        break;
    default: break;
    }
}

// --- впн ---

void MainWindow::pickNetworkInterface() {
    const auto snapshot = env::take();
    const auto selected = text::wide(model_.state().settings.outboundInterface);
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING | (selected.empty() ? MF_CHECKED : 0), 1, L"Автоматически");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    std::vector<std::wstring> aliases;
    for (const auto& adapter : snapshot.adapters) {
        if (adapter.alias.empty() || adapter.link == env::Link::Loopback || adapter.alias.rfind(L"Vinyl-", 0) == 0) continue;
        aliases.push_back(adapter.alias);
        std::wstring label = adapter.alias;
        // Амперсанд в имени Windows должен отображаться, а не задавать mnemonic меню.
        size_t position = 0;
        while ((position = label.find(L'&', position)) != std::wstring::npos) { label.insert(position, 1, L'&'); position += 2; }
        if (!adapter.up) label += L" — отключён";
        else if (adapter.gateway) label += L" — маршрут по умолчанию";
        const UINT flags = MF_STRING | (!adapter.up ? MF_GRAYED : 0) | (selected == adapter.alias ? MF_CHECKED : 0);
        AppendMenuW(menu, flags, static_cast<UINT_PTR>(aliases.size() + 1), label.c_str());
    }
    POINT point{};
    GetCursorPos(&point);
    SetForegroundWindow(hwnd_);
    const UINT choice = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, point.x, point.y, 0, hwnd_, nullptr);
    DestroyMenu(menu);
    if (choice == 1) model_.setOutboundInterface("");
    else if (choice >= 2 && choice - 2 < aliases.size()) model_.setOutboundInterface(text::narrow(aliases[choice - 2]));
}

void MainWindow::pickRelayServer() {
    const auto state = model_.state();
    const auto selected = state.selectedId;
    if (selected.empty() || selected == kAutoServerId) {
        notice(L"Сначала выберите конечный сервер в списке", ActNone, L"", 5000);
        return;
    }

    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    const auto current = state.settings.relays.find(selected);
    AppendMenuW(menu, MF_STRING | (current == state.settings.relays.end() ? MF_CHECKED : 0), 1, L"Напрямую");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    std::vector<size_t> order;
    for (size_t i = 0; i < state.servers.size(); ++i) {
        if (state.servers[i].id != selected && state.servers[i].unsupported.empty()) order.push_back(i);
    }
    sortServers(state.servers, order, ServerSort::Ping, cachedPings_, state.favorites);
    for (size_t item = 0; item < order.size(); ++item) {
        const auto& server = state.servers[order[item]];
        std::wstring label = text::wide(server.name);
        if (!server.subscriptionId.empty()) {
            const auto sub = std::find_if(state.subscriptions.begin(), state.subscriptions.end(), [&](const Subscription& item) {
                return item.id == server.subscriptionId;
            });
            if (sub != state.subscriptions.end() && !sub->name.empty()) label += L" — " + text::wide(sub->name);
        }
        size_t position = 0;
        while ((position = label.find(L'&', position)) != std::wstring::npos) { label.insert(position, 1, L'&'); position += 2; }
        const auto ping = cachedPings_.find(server.id);
        if (ping != cachedPings_.end() && ping->second > 0) label += L"   " + std::to_wstring(ping->second) + L" мс";
        const bool checked = current != state.settings.relays.end() && current->second == server.id;
        AppendMenuW(menu, MF_STRING | (checked ? MF_CHECKED : 0), static_cast<UINT_PTR>(item + 2), label.c_str());
    }
    POINT point{};
    GetCursorPos(&point);
    SetForegroundWindow(hwnd_);
    const UINT choice = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, point.x, point.y, 0, hwnd_, nullptr);
    DestroyMenu(menu);
    if (choice == 1) model_.setRelay(selected, "");
    else if (choice >= 2 && choice - 2 < order.size()) model_.setRelay(selected, state.servers[order[choice - 2]].id);
}

void MainWindow::showDiagnostics() {
    preflightVisible_ = false;
    diagnosticsView_.showConnection();
    setTab(Tab::Diagnostics);
    scroll_[static_cast<int>(Tab::Diagnostics)] = 0.f;
    scrollTarget_[static_cast<int>(Tab::Diagnostics)] = 0.f;
    ui_.zones.clear();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::startDiagnostics(bool extended) {
    if (diagnosticReport_.state == diagnostics::State::Running) return;
    const auto& connection = controller_.snapshot();
    const auto* stats = connection.vpn == VpnState::Running && !connection.busy ? &controller_.stats() : nullptr;
    const HWND target = hwnd_;
    scannedVpnRevision_ = vpnRevision_;
    diagnosticReport_ = {};
    if (diagnosticsScan_.start({cached_.settings, stats, hasCachedServer_, extended}, [target] {
            PostMessageW(target, WM_VINYL_DIAGNOSTICS, 0, 0);
        })) {
        recordDiagnosticEvent(extended ? L"Начат минутный замер" : L"Начата быстрая проверка");
    }
    updateDiagnostics();
}

void MainWindow::updateDiagnostics() {
    auto next = diagnosticsScan_.report();
    if (next.adapterUp && diagnosticReport_.adapterUp && *next.adapterUp != *diagnosticReport_.adapterUp) {
        recordDiagnosticEvent(*next.adapterUp ? L"Сетевой интерфейс снова активен" : L"Сетевой интерфейс отключился");
    }
    if (next.https.attempts > diagnosticReport_.https.attempts &&
        (!diagnosticReport_.https.attempts || next.https.lastReply != diagnosticReport_.https.lastReply)) {
        recordDiagnosticEvent(next.https.lastReply ? L"Сайт проверки ответил по HTTPS" : L"Пропущен ответ HTTPS");
    }
    if (diagnosticReport_.state == diagnostics::State::Running && next.state != diagnostics::State::Running) {
        switch (next.state) {
        case diagnostics::State::Finished: recordDiagnosticEvent(L"Проверка завершена"); break;
        case diagnostics::State::Cancelled: recordDiagnosticEvent(L"Проверка остановлена"); break;
        case diagnostics::State::Failed: recordDiagnosticEvent(L"Проверка прервалась"); break;
        default: break;
        }
    }
    diagnosticReport_ = std::move(next);
    if (tab_ == Tab::Diagnostics) InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::recordDiagnosticEvent(const std::wstring& message) {
    SYSTEMTIME now{};
    GetLocalTime(&now);
    wchar_t time[16]{};
    swprintf_s(time, L"%02u:%02u:%02u", unsigned(now.wHour), unsigned(now.wMinute), unsigned(now.wSecond));
    if (diagnosticEvents_.size() == 16) diagnosticEvents_.erase(diagnosticEvents_.begin());
    diagnosticEvents_.push_back({time, message});
    if (tab_ == Tab::Diagnostics) InvalidateRect(hwnd_, nullptr, FALSE);
}

bool MainWindow::vpnResultStale() const {
    return diagnosticReport_.state != diagnostics::State::Idle && scannedVpnRevision_ != vpnRevision_;
}

void MainWindow::showPreflight() {
    if (features_.stream || mini_ || !controller_.snapshot().checking || !IsWindowVisible(hwnd_) || IsIconic(hwnd_)) return;
    preflightVisible_ = true;
    InvalidateRect(hwnd_, nullptr, FALSE);
}

namespace {

struct ReportPreview {
    report::Input input;
    std::wstring text;
    bool readLogs = false;
};

void showReportText(HWND dialog, ReportPreview& preview, bool journals) {
    if (journals && !preview.readLogs) {
        preview.input.appLog = report::tail(paths::logFile(), 80);
        preview.input.coreLog = report::tail(paths::coreLogFile(), 60);
        preview.input.xrayLog = report::tail(paths::xrayLogFile(), 30);
        preview.readLogs = true;
    }
    preview.text = text::wide(report::build(preview.input, journals));
    const bool displayed = SetDlgItemTextW(dialog, IDC_VINYL_REPORT_TEXT, preview.text.c_str()) != FALSE;
    EnableWindow(GetDlgItem(dialog, IDC_VINYL_REPORT_COPY), displayed);
    SendDlgItemMessageW(dialog, IDC_VINYL_REPORT_TEXT, EM_SETSEL, 0, 0);
}

INT_PTR CALLBACK reportDialog(HWND dialog, UINT message, WPARAM param, LPARAM data) {
    if (message == WM_INITDIALOG) {
        auto& preview = *reinterpret_cast<ReportPreview*>(data);
        SetWindowLongPtrW(dialog, DWLP_USER, reinterpret_cast<LONG_PTR>(&preview));
        showReportText(dialog, preview, false);
        return TRUE;
    }
    if (message == WM_CLOSE) {
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    auto* preview = reinterpret_cast<ReportPreview*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (!preview || message != WM_COMMAND) return FALSE;
    switch (LOWORD(param)) {
    case IDCANCEL:
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    case IDC_VINYL_REPORT_JOURNALS:
        if (HIWORD(param) != BN_CLICKED) return FALSE;
        showReportText(dialog, *preview, IsDlgButtonChecked(dialog, IDC_VINYL_REPORT_JOURNALS) == BST_CHECKED);
        return TRUE;
    case IDC_VINYL_REPORT_COPY:
        if (HIWORD(param) != BN_CLICKED ||
            !IsWindowEnabled(GetDlgItem(dialog, IDC_VINYL_REPORT_COPY))) return FALSE;
        if (clip::put(dialog, preview->text)) EndDialog(dialog, IDC_VINYL_REPORT_COPY);
        else SetDlgItemTextW(dialog, IDC_VINYL_REPORT_NOTE, L"Буфер обмена занят. Попробуйте скопировать ещё раз.");
        return TRUE;
    }
    return FALSE;
}

} // namespace

void MainWindow::copyReport() {
    const connection::Snapshot& connection = controller_.snapshot();
    ReportPreview preview;
    auto& input = preview.input;
    input.version = install::kVersion;
    input.state = model_.state();
    input.connection = connection.vpn;
    input.hadError = !connection.error.empty();
    input.checks = connection.checks;
    input.machine = env::take();
    input.latency = connection.vpn == VpnState::Running ? controller_.stats().latency() : 0;
    input.unreachable = connection.vpn == VpnState::Running && controller_.stats().unreachable();
    const INT_PTR result = DialogBoxParamW(inst_, MAKEINTRESOURCEW(IDD_VINYL_REPORT), hwnd_, reportDialog,
                                           reinterpret_cast<LPARAM>(&preview));
    if (result == IDC_VINYL_REPORT_COPY) say("Отчёт скопирован");
    else if (result == -1) say("Не удалось открыть отчёт");
}

void MainWindow::onConnectionChanged(const connection::Snapshot& snapshot) {
    if (preflightVisible_ && !snapshot.checking && (snapshot.busy || snapshot.error.empty())) {
        preflightVisible_ = false;
        ui_.zones.clear();
    }
    if (snapshot.vpn != diagnosticVpnState_) {
        const bool wasRunning = diagnosticVpnState_ == VpnState::Running;
        const bool running = snapshot.vpn == VpnState::Running;
        if (wasRunning || running) {
            ++vpnRevision_;
            homeView_.clearTraffic();
            lastStatsFrame_ = 0;
        }
        if (wasRunning && (snapshot.recovering || snapshot.vpn == VpnState::Error)) {
            lastDropAt_ = GetTickCount64();
            recordDiagnosticEvent(L"Соединение VPN прервалось");
        } else if (running && lastDropAt_) {
            const auto seconds = (GetTickCount64() - lastDropAt_) / 1000;
            recordDiagnosticEvent(L"VPN восстановил связь за " + std::to_wstring(seconds) + L" с");
            lastDropAt_ = 0;
        } else if (snapshot.vpn == VpnState::Starting) {
            recordDiagnosticEvent(snapshot.recovering ? L"VPN переподключается" : L"Запуск подключения VPN");
        } else {
            recordDiagnosticEvent(L"VPN · " + statusText(snapshot.vpn));
        }
        if (snapshot.vpn == VpnState::Stopping || snapshot.vpn == VpnState::Stopped) lastDropAt_ = 0;
        diagnosticVpnState_ = snapshot.vpn;
    }
    if (snapshot.vpn != VpnState::Running) {
        cachedActive_.clear();
        KillTimer(hwnd_, kHealthTimer);
        lastUnreachable_ = false;
        lastOnBackup_ = false;
        lastLatency_ = 0;
    } else {
        SetTimer(hwnd_, kHealthTimer, 2000, nullptr);
    }
    updateTrayTip();
    updateTimer();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::warnSubscriptions() {
    const long long now = clk::nowMs();
    const long long day = 24ll * 60 * 60 * 1000;
    for (const Subscription& sub : cached_.subscriptions) {
        // пока подписка ни разу не обновилась, сроков и трафика у нас нет
        if (sub.updatedAt <= 0) continue;
        const std::wstring name = L"«" + text::wide(sub.name) + L"»";
        std::string key;
        std::wstring message;
        if (sub.expireAt > 0 && sub.expireAt <= now) {
            key = sub.id + ":expired";
            message = L"Подписка " + name + L" закончилась. Продлите её у провайдера";
        } else if (sub.expireAt > 0 && sub.expireAt - now < 3 * day) {
            const long long days = std::max(1ll, (sub.expireAt - now + day - 1) / day);
            key = sub.id + ":expiring";
            message = L"Подписка " + name + L" закончится через " + std::to_wstring(days) +
                      (days == 1 ? L" день" : L" дня");
        } else if (sub.totalBytes > 0 &&
                   double(sub.uploadBytes) + double(sub.downloadBytes) >= double(sub.totalBytes) * 0.9) {
            key = sub.id + ":traffic";
            message = L"В подписке " + name + L" осталось меньше 10% трафика";
        }
        if (key.empty() || !warned_.insert(key).second) continue;
        applog::line("предупреждение о подписке: " + key);
        notice(message, ActNone, L"", 8000);
        tray_.notify(L"Vinyl", message);
    }
}

void MainWindow::checkHealth() {
    const auto& connection = controller_.snapshot();
    if (connection.vpn != VpnState::Running) return;
    const bool down = controller_.stats().unreachable();
    const int latency = controller_.stats().latency();
    const bool autoSelect = cached_.selectedId == kAutoServerId;
    // Страховка: за выбранным сервером стоят запасные, и уходит на них сама проверка связи.
    const bool guarded = controller_.stats().guarded();
    const bool backup = controller_.stats().onBackup();
    if (backup != lastOnBackup_) {
        lastOnBackup_ = backup;
        refreshActiveServer();
        if (backup) {
            tray_.notify(L"Vinyl", cachedActive_.empty() ? std::wstring(L"Сервер перестал отвечать. Работаем через запасной")
                                                         : L"Сервер перестал отвечать. Работаем через запасной: " + cachedActive_);
        } else {
            tray_.notify(L"Vinyl", L"Выбранный сервер снова отвечает, вернулись на него");
        }
        updateTrayTip();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
    if (down && !connection.busy) {
        // Прежде чем винить сервер, один раз перезапускаем ядро: после смены сети или сна
        // туннель бывает жив формально, а маршруты в системе уже другие. Группе даём
        // сначала перемерить участников — у неё есть свой способ уйти с мёртвого.
        const ULONGLONG now = GetTickCount64();
        const bool mayHeal = lastSelfHeal_ == 0 || now - lastSelfHeal_ > 3 * 60 * 1000;
        // Со страховкой ждём дольше: сначала она сама попробует запасные.
        if (mayHeal && controller_.stats().failures() >= (autoSelect || guarded ? 4 : 2)) {
            lastSelfHeal_ = now;
            applog::line("связь через сервер пропала, перезапускаем ядро один раз");
            controller_.connect();
            return;
        }
        // одиночный сервер: молчим, пока не попробовали перезапуск
        if (mayHeal && !autoSelect) return;
    }
    if (down != lastUnreachable_) {
        lastUnreachable_ = down;
        const bool group = cached_.selectedId == kAutoServerId;
        applog::line(down ? "проверка связи: через сервер ничего не проходит" : "проверка связи: связь вернулась");
        if (down) {
            tray_.notify(L"Vinyl", group ? L"Сервер перестал отвечать. Переключаемся на другой из группы"
                                         : L"Сервер не пропускает трафик. Откройте Vinyl, чтобы сменить его");
        } else {
            tray_.notify(L"Vinyl", L"Связь через сервер восстановлена");
        }
    }
    if (down != lastUnreachable_ || latency != lastLatency_) {
        lastLatency_ = latency;
        updateTrayTip();
        if (tab_ == Tab::Home) InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

// --- действия ---

void MainWindow::setTab(Tab tab) {
    closeCommand();
    if (mini_) setMini(false);
    if (tab_ == tab) return;
    closeEditor(false);
    preflightVisible_ = false;
    tab_ = tab;
    std::erase_if(ui_.zones, [](const Zone& zone) {
        const int id = zone.id;
        return !(id >= ActNavBase && id < ActNavBase + kTabCount) &&
               id != ActCloseWindow && id != ActMaximize && id != ActMinimize && id != ActCommand;
    });
    ui_.hot = ActNone;
    ui_.pressed = ActNone;
    if (tab == Tab::Routes) refreshApps();
    if (tab == Tab::Connections) refreshConnections();
    if (tab == Tab::Tools && toolPage_ == ToolPage::Wifi) updateWifi(false);
    if (tab == Tab::Settings) PostMessageW(hwnd_, WM_VINYL_LOG, 0, 0);
    updateTimer();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::refreshApps() {
    if (appsLoading_) return;
    appsLoading_ = true;
    appsWorker_ = std::thread([this] {
        auto apps = processes::running();
        {
            std::lock_guard<std::mutex> lock(appsMutex_);
            loadedApps_ = std::move(apps);
        }
        PostMessageW(hwnd_, WM_VINYL_APPS, 0, 0);
    });
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::onClick(int id) {
    if (support_.visible() && id != ActMinimize && id != ActMaximize && id != ActCloseWindow) {
        support_.click(id, hwnd_);
        if (!support_.visible()) {
            focus_ = ActSupport;
            ui_.hot = ActNone;
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    if (command_.visible()) {
        if (id >= ActCommandResult && id < ActCommandResult + CommandPalette::kVisible) {
            executeCommand(id - ActCommandResult);
            return;
        }
        if (id == ActCommandBackdrop || id == ActCommand) { closeCommand(); return; }
        if (id != ActCloseWindow && id != ActMinimize && id != ActMaximize) return;
        closeCommand();
    }
    if (id == ActDialogPrimary) { closeDialog(true); return; }
    if (id == ActDialogSecondary) { closeDialog(false); return; }
    if (id == ActDialogBackdrop) return;
    // Сообщение и кнопки окна лежат поверх диалога и работают как обычно,
    // всё остальное под затемнением.
    if (dialogOpen_ && id != ActUndo && id != ActToast && id != ActClipboardAdd && id != ActMinimize &&
        id != ActMaximize && id != ActCloseWindow) return;
    // Строки списков. Индексы указывают в снимок cached_, по которому кадр и рисовался.
    const AppState& state = cached_;
    const size_t index = (size_t)actionIndex(id);
    if (features_.stream) {
        const int base = actionBase(id);
        if ((base >= kActRange && base != ActServerBase && base != ActServerFav) ||
            id == ActCheckIp || id == ActAddOpen || id == ActPaste || id == ActAddField ||
            id == ActRefreshAll || id == ActExportState || id == ActImportState ||
            id == ActCopyReport || id == ActLogCopy) return;
    }
    if (id >= ActSettingsSection && id < ActSettingsSection + SettingsView::sectionCount && tab_ == Tab::Settings) {
        if (!features_.stream) {
            closeEditor(false);
            setScroll(settingsView_.sectionOffset(id - ActSettingsSection));
            scroll_[static_cast<int>(Tab::Settings)] = scrollTarget_[static_cast<int>(Tab::Settings)];
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return;
    }
    if (id >= ActWifiRemove && id < ActWifiRemove + static_cast<int>(features_.wifi.size())) {
        auto next = features_;
        next.wifi.erase(next.wifi.begin() + (id - ActWifiRemove));
        if (saveFeatures(next) && features_.wifi.empty()) {
            KillTimer(hwnd_, kWifiTimer);
            wifiArrival_.reset();
        }
        ui_.reset();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    switch (actionBase(id)) {
    case ActServerFav:
        if (index < state.servers.size()) model_.toggleFavorite(state.servers[index].id);
        return;
    case ActDomainBase: {
        const auto& sites = state.routing.sites();
        if (index >= sites.size()) return;
        const std::string domain = sites[index];
        if (model_.removeDomain(domain)) {
            notice(L"Сайт " + text::wide(domain) + L" убран из списка", ActUndo, L"Вернуть", 7000);
        }
        return;
    }
    case ActAppBase:
        if (index < apps_.size()) model_.toggleApp(apps_[index].exe);
        return;
    case ActSubDelete: {
        if (index >= state.subscriptions.size()) return;
        const std::string name = model_.deleteSubscription(state.subscriptions[index].id);
        // Подписку человек часто получал в боте и второй раз не найдёт: удаление
        // без возможности вернуть было самым дорогим промахом мышью во всей программе.
        if (!name.empty()) notice(L"Подписка «" + text::wide(name) + L"» удалена", ActUndo, L"Вернуть", 9000);
        return;
    }
    case ActSubRefresh:
        if (index < state.subscriptions.size()) model_.refresh(state.subscriptions[index].id);
        return;
    case ActSubMenu:
        subscriptionMenu(index);
        return;
    case ActSubSupport:
        if (index < state.subscriptions.size()) openLink(state.subscriptions[index].supportUrl);
        return;
    case ActSubInfoButton:
        if (index < state.subscriptions.size()) openLink(state.subscriptions[index].infoButtonLink);
        return;
    case ActProfileBase:
        if (index < state.routing.profiles.size()) {
            const std::string& name = state.routing.profiles[index].name;
            model_.setActiveProfile(state.routing.activeProfile == name ? std::string() : name);
        }
        return;
    case ActProfileDelete:
        if (index < state.routing.profiles.size()) model_.deleteProfile(state.routing.profiles[index].name);
        return;
    case ActSubRenew:
        // Своей ссылки на продление нет — ведём на страницу подписки у провайдера.
        if (index < state.subscriptions.size()) {
            const Subscription& sub = state.subscriptions[index];
            openLink(sub.renewUrl.empty() ? sub.webPageUrl : sub.renewUrl);
        }
        return;
    case ActSubRename:
        return;   // щелчок по самому полю обрабатывает WM_LBUTTONDOWN
    case ActServerMenu:
        serverMenu(index);
        return;
    case ActConnectionBase: {
        if (index >= cachedConnections_.size()) return;
        // снимок строки: пока меню открыто, список соединений обновляется каждую секунду
        const LiveConnection item = cachedConnections_[index];
        const bool known = item.route != ConnectionRoute::Unknown;
        const bool viaVpn = item.route == ConnectionRoute::Vpn;
        const std::string site = SingBoxConfig::siteOf(item.host);
        std::vector<MenuItem> items;
        if (known) {
            items.push_back({
                site.empty() ? L"У адреса нет имени сайта" : L"Пускать " + text::wide(site) +
                    (viaVpn ? L" напрямую" : L" через VPN"),
                !site.empty()
            });
            items.push_back({
                item.process.empty() ? L"Программа неизвестна" : L"Пускать " + text::wide(item.process) +
                    (viaVpn ? L" мимо VPN" : L" через VPN"),
                !item.process.empty()
            });
        } else {
            items.push_back({ L"Маршрут не определён", false });
        }
        items.push_back({ L"" });
        items.push_back({ L"Скопировать адрес" });
        std::string result;
        const UINT action = popupMenu(hwnd_, items);
        if (action == items.size()) {
            result = clip::put(hwnd_, text::wide(item.host)) ? "Адрес скопирован" : "Не получилось скопировать";
        } else if (known) {
            if (action == 1 && !site.empty()) result = model_.routeSite(item.host, !viaVpn);
            if (action == 2 && !item.process.empty()) result = model_.routeApp(item.process, !viaVpn);
        }
        if (!result.empty()) say(result);
        refreshCache();
        return;
    }
    case ActServerDelete: {
        if (index >= state.servers.size()) return;
        const std::string name = model_.deleteServer(state.servers[index].id);
        if (!name.empty()) notice(L"Сервер «" + text::wide(name) + L"» удалён", ActUndo, L"Вернуть", 7000);
        return;
    }
    case ActServerBase: {
        if (index >= state.servers.size()) return;
        const Server& server = state.servers[index];
        if (!server.unsupported.empty()) say(server.unsupported);
        else chooseServer(server.id);
        return;
    }
    default:
        break;
    }

    if (id >= ActNavBase && id < ActNavBase + kTabCount) {
        setTab((Tab)(id - ActNavBase));
        return;
    }
    if (id >= ActSiteModeBase && id < ActSiteModeBase + 2) {
        model_.setSiteMode(id == ActSiteModeBase ? SiteMode::Bypass : SiteMode::Only);
        return;
    }
    if (id >= ActSortBase && id < ActSortBase + 4) {
        model_.setSort((ServerSort)(id - ActSortBase));
        return;
    }
    if (id >= ActThemeBase && id < ActThemeBase + theme::paletteCount()) {
        const std::string key = theme::palette(id - ActThemeBase).key;
        if (key == cached_.settings.theme) return;
        model_.setTheme(key);
        refreshCache();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    if (id >= ActModeBase && id < ActModeBase + 3) {
        model_.setAppMode((AppMode)(id - ActModeBase));
        return;
    }
    if (id >= ActDnsBase && id < ActDnsBase + 3) {
        closeEditor(false);
        model_.setDns((RemoteDns)(id - ActDnsBase));
        return;
    }

    switch (id) {
    case ActCommand: toggleCommand(); break;
    case ActToolsWifi: openTool(ToolPage::Wifi); break;
    case ActToolsStream: openTool(ToolPage::Stream); break;
    case ActStreamToggle: toggleStream(); break;
    case ActWifiRefresh: updateWifi(false); break;
    case ActWifiAdd:
        wifiAddSsid_ = network_.ssid;
        if (!wifiAddSsid_.empty()) updateWifi(false);
        break;
    case ActMinimize: ShowWindow(hwnd_, SW_MINIMIZE); break;
    case ActMaximize:
        if (mini_) setMini(false);
        else ShowWindow(hwnd_, IsZoomed(hwnd_) ? SW_RESTORE : SW_MAXIMIZE);
        break;
    case ActMiniMode: setMini(!mini_); break;
    case ActMiniPin:
        if (mini_) {
            miniPinned_ = !miniPinned_;
            SetWindowPos(hwnd_, miniPinned_ ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                         SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE);
            writeInt(L"miniPinned", miniPinned_ ? 1 : 0);
            say(miniPinned_ ? "Мини-плеер закреплён поверх окон" : "Мини-плеер откреплён");
        }
        break;
    case ActMiniServer: pickMiniServer(); break;
    case ActRunOnce: showRunOnce(); break;
    case ActCloseWindow: SendMessageW(hwnd_, WM_CLOSE, 0, 0); break;
    case ActConnect:
        if (runPhase_ == RunPhase::Finishing && !controller_.snapshot().busy) finishRunOnce(true, {});
        controller_.toggle();
        showPreflight();
        break;
    case ActDiagnostics: showDiagnostics(); break;
    case ActDiagQuick: startDiagnostics(false); break;
    case ActDiagMonitor: startDiagnostics(true); break;
    case ActDiagCancel: diagnosticsScan_.cancel(); break;
    case ActDiagComputer:
    case ActDiagNetwork:
    case ActDiagVpn: diagnosticsView_.select(id); break;
    case ActCopyReport: copyReport(); break;
    case ActDiagCopy:
        say(clip::put(hwnd_, DiagnosticsView::copyText(diagnosticReport_, controller_.snapshot(),
                                                       vpnResultStale(), diagnosticEvents_))
            ? "Отчёт скопирован" : "Не удалось скопировать отчёт");
        break;
    case ActPreflightClose:
        preflightVisible_ = false;
        ui_.zones.clear();
        break;
    case ActDnsBase + 3:
        // Новый адрес применяется только после проверки: пустая форма не должна
        // заменять работающий DNS при случайном нажатии на вкладку «Свой».
        openEditor(EditTarget::CustomDns, ActCustomDnsField,
                   dnsDraft_.empty() ? text::wide(cached_.settings.customDnsUrl) : dnsDraft_);
        break;
    case ActCustomDnsField:
        openEditor(EditTarget::CustomDns, ActCustomDnsField,
                   dnsDraft_.empty() ? text::wide(cached_.settings.customDnsUrl) : dnsDraft_);
        break;
    case ActCustomDnsSave: closeEditor(true); break;
    case ActNetworkInterface: pickNetworkInterface(); break;
    case ActRelayServer: pickRelayServer(); break;
    case ActReconnect:
    case ActApplySettings: controller_.connect(); showPreflight(); break;
    case ActHealthAction:
        // Одиночный сервер молчит: группа автовыбора сама найдёт живой и будет следить дальше.
        chooseServer(kAutoServerId);
        break;
    case ActUndo: {
        {
            std::lock_guard<std::mutex> lock(toastMutex_);
            toast_.clear();
            toastAction_ = ActNone;
        }
        if (model_.undoDelete()) {
            refreshCache();
            say("Вернули на место");
        }
        break;
    }
    case ActToast: {
        std::lock_guard<std::mutex> lock(toastMutex_);
        toast_.clear();
        toastAction_ = ActNone;
        break;
    }
    case ActUndoRestore: {
        {
            std::lock_guard<std::mutex> lock(toastMutex_);
            toast_.clear();
            toastAction_ = ActNone;
        }
        if (model_.undoRestore()) {
            refreshCache();
            serversView_.invalidate();
            say("Вернули настройки как были");
        }
        break;
    }
    case ActClipboardAdd: {
        {
            std::lock_guard<std::mutex> lock(toastMutex_);
            toast_.clear();
            toastAction_ = ActNone;
        }
        const std::string body = std::exchange(clipboardOffer_, std::string());
        if (!body.empty()) {
            setTab(Tab::Servers);
            model_.addFromText(body);
        }
        break;
    }
    case ActPaste: pasteFromClipboard(); break;
    case ActPingAll: model_.pingAll(); break;
    case ActRefreshAll: model_.refreshAll(); break;
    case ActAutoSelect: chooseServer(kAutoServerId); break;
    case ActServerCard: setTab(Tab::Servers); break;
    case ActBypassBanks: model_.setBypassBanks(!model_.state().routing.bypassBanks); break;
    case ActDirectRu: model_.setDirectRuSites(!model_.state().routing.directRuSites); break;
    case ActYamiko: model_.setYamikoViaVpn(!model_.state().routing.yamikoViaVpn); break;
    case ActIpv6: model_.setIpv6(!model_.state().settings.ipv6); break;
    case ActKillSwitch: model_.setKillSwitch(!model_.state().settings.killSwitch); break;
    case ActFailover: {
        const bool allowed = !model_.state().settings.failover;
        const auto& stats = controller_.stats();
        stats.setFailoverAllowed(allowed);
        if (!allowed && controller_.snapshot().vpn == VpnState::Running && stats.onBackup()) {
            const std::string active = stats.activeMember();
            if (!active.empty()) model_.select(active);
        }
        model_.setFailover(allowed);
        break;
    }
    case ActThemeMotion:
        model_.setThemeMotion(!model_.state().settings.themeMotion);
        refreshCache();
        updateTimer();
        break;
    case ActTransportBase: model_.setTransport(Transport::Tunnel); break;
    case ActTransportBase + 1: model_.setTransport(Transport::Proxy); break;
    case ActCheckIp: model_.checkWhereAmI(); break;
    case ActLogSourceBase:
    case ActLogSourceBase + 1: {
        const LogSource wanted = id == ActLogSourceBase ? LogSource::Core : LogSource::App;
        if (wanted == logSource_) break;
        logSource_ = wanted;
        logLines_.clear();
        logScroll_ = 0.f;
        reloadLog();
        InvalidateRect(hwnd_, nullptr, FALSE);
        break;
    }
    case ActUseProxyMode:
        // человек согласился на режим без прав прямо с карточки ошибки
        model_.setTransport(Transport::Proxy);
        model_.setNeedReconnect(false);
        refreshCache();
        controller_.connect();
        showPreflight();
        break;
    case ActUpdate:
    case ActInstallUpdate: offerUpdate(); break;
    case ActCheckUpdate:
        say("Проверяем обновления…");
        model_.checkUpdate(true);
        break;
    case ActAutoConnect: model_.setAutoConnect(!model_.state().settings.autoConnect); break;
    case ActAutostart: {
        bool on = !autostart::enabled();
        if (!autostart::set(on)) {
            say("Не удалось изменить автозапуск");
            break;
        }
        cachedAutostart_ = autostart::enabled();
        say(on ? "Vinyl будет запускаться вместе с Windows" : "Автозапуск выключен");
        break;
    }
    case ActDomainAdd: closeEditor(true); break;
    case ActAddSubmit: closeEditor(true); break;
    case ActLogRefresh: reloadLog(); break;
    case ActLogCopy: copyLog(); break;
    case ActLogFolder: ShellExecuteW(hwnd_, L"open", paths::dataDir().c_str(), nullptr, nullptr, SW_SHOWNORMAL); break;
    case ActGithub: ShellExecuteW(hwnd_, L"open", L"https://github.com/claustrophobDev", nullptr, nullptr, SW_SHOWNORMAL); break;
    case ActSupport:
        closeEditor(false);
        support_.open();
        ui_.hot = ActNone;
        focus_ = ActSupportAssetBase;
        InvalidateRect(hwnd_, nullptr, FALSE);
        break;
    case ActAddOpen:
        closeEditor(false);
        editTarget_ = EditTarget::Add;
        InvalidateRect(hwnd_, nullptr, FALSE);
        UpdateWindow(hwnd_);
        openEditor(EditTarget::Add, ActAddField, addDraft_.c_str());
        break;
    case ActAddField: openEditor(EditTarget::Add, ActAddField, addDraft_.c_str()); break;
    case ActDomainField: openEditor(EditTarget::Domain, ActDomainField, domainDraft_.c_str()); break;
    case ActAppSearch: openEditor(EditTarget::AppSearch, ActAppSearch, appSearch_.c_str()); break;
    case ActServerSearch: openEditor(EditTarget::ServerSearch, ActServerSearch, serverSearch_.c_str()); break;
    case ActAppsRefresh: refreshApps(); break;
    case ActAppPick: pickApp(); break;
    case ActExportState: exportState(); break;
    case ActImportState: importState(); break;
    default: break;
    }
}

// Файл настроек нужен для переноса на другую машину и просто как страховка:
// серверы и подписки живут только рядом с программой, и переустановка их уносит.
void MainWindow::exportState() {
    SYSTEMTIME now = {};
    GetLocalTime(&now);
    wchar_t name[64] = {};
    swprintf_s(name, L"vinyl-%04d-%02d-%02d.json", now.wYear, now.wMonth, now.wDay);

    wchar_t file[MAX_PATH] = {};
    wcscpy_s(file, name);
    OPENFILENAMEW dialog = {};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = hwnd_;
    dialog.lpstrFilter = L"Настройки Vinyl\0*.json\0Все файлы\0*.*\0";
    dialog.lpstrFile = file;
    dialog.nMaxFile = MAX_PATH;
    dialog.lpstrTitle = L"Куда сохранить настройки";
    dialog.lpstrDefExt = L"json";
    dialog.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER;
    if (!GetSaveFileNameW(&dialog)) return;

    model_.exportTo(file);
}

void MainWindow::importState() {
    wchar_t file[MAX_PATH] = {};
    OPENFILENAMEW dialog = {};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = hwnd_;
    dialog.lpstrFilter = L"Настройки Vinyl\0*.json\0Все файлы\0*.*\0";
    dialog.lpstrFile = file;
    dialog.nMaxFile = MAX_PATH;
    dialog.lpstrTitle = L"Откуда восстановить настройки";
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER;
    if (!GetOpenFileNameW(&dialog)) return;

    // Сначала читаем и показываем, что в файле: раньше системный вопрос с «Нет» по
    // умолчанию молча отменял восстановление от одного Enter, а неподходящий файл
    // отвечал общим «не похоже» без причины.
    AppState loaded;
    std::string why;
    if (!AppModel::readBackup(file, loaded, why)) {
        say(why);
        return;
    }
    const size_t servers = loaded.servers.size();
    const size_t subs = loaded.subscriptions.size();
    std::wstring inside = std::to_wstring(servers) + L" " + fmt::serversWord(servers);
    if (subs) inside += L", подписок: " + std::to_wstring(subs);
    if (!loaded.routing.profiles.empty()) inside += L", профилей маршрутов: " + std::to_wstring(loaded.routing.profiles.size());
    ask({ L"Восстановить настройки?",
          L"В файле " + inside + L". Текущие серверы, подписки и правила заменятся этими. "
          L"Если передумаете — «Вернуть» в сообщении вернёт всё как было.",
          L"Восстановить", L"Отмена",
          [this, loaded]() {
              model_.restoreFrom(loaded);
              refreshCache();
              serversView_.invalidate();
              notice(L"Настройки восстановлены", ActUndoRestore, L"Вернуть", 10000);
          },
          nullptr });
}

// Игру или лаунчер в списке запущенных не поймать, если они сейчас закрыты,
// поэтому даем выбрать .exe прямо на диске. Ядру важно только имя файла.
void MainWindow::pickApp() {
    wchar_t file[MAX_PATH] = {};
    OPENFILENAMEW dialog = {};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = hwnd_;
    dialog.lpstrFilter = L"Программы\0*.exe\0Все файлы\0*.*\0";
    dialog.lpstrFile = file;
    dialog.nMaxFile = MAX_PATH;
    dialog.lpstrTitle = L"Выберите программу";
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER;
    if (!GetOpenFileNameW(&dialog)) return;

    std::wstring path = file;
    const size_t slash = path.find_last_of(L"\\/");
    std::string exe = text::lower(text::narrow(slash == std::wstring::npos ? path : path.substr(slash + 1)));
    if (exe.empty()) return;

    const std::vector<std::string>& chosen = cached_.routing.apps;
    if (std::find(chosen.begin(), chosen.end(), exe) != chosen.end()) {
        say("Эта программа уже в списке");
        return;
    }
    // показываем сразу, не дожидаясь обновления списка запущенных
    if (std::none_of(apps_.begin(), apps_.end(), [&exe](const processes::Item& item) { return item.exe == exe; })) {
        std::string label = exe;
        const size_t dot = label.rfind('.');
        if (dot != std::string::npos) label = label.substr(0, dot);
        if (!label.empty()) label[0] = (char)toupper((unsigned char)label[0]);
        // файл выбран с диска: путь известен, так что и значок, и настоящее название есть
        const std::wstring description = processes::describeFile(path);
        apps_.push_back({ exe, description.empty() ? text::wide(label) : description, path });
    }
    model_.toggleApp(exe);
    say("Добавлено: " + exe);
}

void MainWindow::offerClipboard() {
    if (features_.stream) return;
    if (dialogOpen_ || support_.visible() || editTarget_ != EditTarget::None) return;
    // Автоматические прогоны и снимки экрана не должны читать буфер человека за компьютером.
    static const bool disabled = GetEnvironmentVariableW(L"VINYL_NO_CLIPBOARD", nullptr, 0) > 0;
    if (disabled) return;
    // Один и тот же буфер предлагаем один раз: номер меняется только при новом копировании.
    const DWORD sequence = GetClipboardSequenceNumber();
    if (sequence == clipboardSeen_) return;
    clipboardSeen_ = sequence;
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT)) return;
    const std::wstring value = clip::get(hwnd_);
    if (value.empty() || value.size() > 64 * 1024) return;
    const std::string body = text::trim(text::narrow(value));
    const std::string first = text::trim(text::before(body, "\n", body));

    std::wstring offer;
    routing::Link route;
    if (routing::parseLink(first, route)) {
        if (route.action == routing::LinkAction::Off) return;
        for (const RoutingProfile& profile : cached_.routing.profiles) {
            if (profile.name == route.profile.name && profile.lastUpdated >= route.profile.lastUpdated) return;
        }
        offer = L"В буфере профиль маршрутов «" + text::wide(route.profile.name) + L"»";
    } else if (LinkParser::isProxyLink(first)) {
        Server server;
        if (!LinkParser::toServer(first, "", server)) return;
        Server known;
        if (model_.findServer(server.id, known)) return;   // такой уже есть
        offer = L"В буфере ключ сервера " + text::wide(server.name.empty() ? server.host : server.name);
    } else {
        // Обычные веб-ссылки копируют постоянно, поэтому подпиской считаем только
        // похожее на неё: одна строка, https и "sub" в адресе, как у всех известных панелей.
        const std::string lower = text::lower(first);
        if (first != body || first.find(' ') != std::string::npos) return;
        if (!text::startsWith(lower, "https://") && !text::startsWith(lower, "http://")) return;
        if (lower.find("sub") == std::string::npos) return;
        for (const Subscription& sub : cached_.subscriptions) {
            if (sub.url == first) return;
        }
        offer = L"В буфере ссылка на подписку";
    }
    clipboardOffer_ = body;
    notice(offer, ActClipboardAdd, L"Добавить", 10000);
}

void MainWindow::pasteFromClipboard() {
    const std::wstring value = clip::get(hwnd_);
    if (value.empty()) {
        say("В буфере обмена ничего нет");
        return;
    }
    model_.addFromText(text::narrow(value));
}

namespace {

std::vector<std::wstring> readLogTail(const std::wstring& path) {
    constexpr std::streamoff limit = 64 * 1024;
    std::ifstream in(path.c_str(), std::ios::binary | std::ios::ate);
    if (!in) return {};
    const auto size = static_cast<std::streamoff>(in.tellg());
    if (size <= 0) return {};
    const auto start = std::max<std::streamoff>(0, size - limit);
    in.seekg(start);
    std::string bytes(static_cast<size_t>(size - start), '\0');
    in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    bytes.resize(static_cast<size_t>(in.gcount()));
    std::istringstream tail(std::move(bytes));
    std::string line;
    if (start > 0) std::getline(tail, line);
    std::vector<std::string> all;
    while (std::getline(tail, line)) {
        // ядро красит вывод, без чистки в журнале видны управляющие последовательности
        std::string clean;
        clean.reserve(line.size());
        for (size_t i = 0; i < line.size(); i++) {
            if (line[i] == '\x1b') {
                while (i < line.size() && line[i] != 'm') i++;
                continue;
            }
            if (line[i] != '\r') clean.push_back(line[i]);
        }
        if (!clean.empty()) all.push_back(clean);
    }

    std::vector<std::wstring> result;
    const size_t count = std::min<size_t>(200, all.size());
    result.reserve(count);
    for (size_t i = 0; i < count; ++i) result.push_back(text::wide(all[all.size() - 1 - i]));
    return result;
}

} // namespace

void MainWindow::reloadLog() {
    if (logRead_.valid() || features_.stream) return;
    logReadAt_ = GetTickCount64();
    logReadingSource_ = logSource_;
    const auto path = logSource_ == LogSource::App ? paths::logFile() : paths::coreLogFile();
    try {
        logRead_ = std::async(std::launch::async, readLogTail, path);
    } catch (const std::system_error&) {
        return;
    }
    updateTimer();
}

bool MainWindow::finishLog() {
    using namespace std::chrono_literals;
    if (!logRead_.valid() || logRead_.wait_for(0ms) != std::future_status::ready) return false;
    std::vector<std::wstring> lines;
    try {
        lines = logRead_.get();
    } catch (const std::exception&) {
        return false;
    }
    if (logReadingSource_ != logSource_) {
        reloadLog();
        return false;
    }
    if (features_.stream || lines == logLines_) return false;
    logLines_ = std::move(lines);
    return true;
}

void MainWindow::copyLog() {
    std::wstring all;
    for (const std::wstring& line : logLines_) all += line + L"\r\n";
    if (all.empty()) {
        say("Журнал пустой");
        return;
    }
    say(clip::put(hwnd_, all) ? "Журнал скопирован" : "Не получилось скопировать журнал");
}

// --- поле ввода ---

void MainWindow::openEditor(EditTarget target, int action, const std::wstring& value) {
    editTarget_ = target;
    editAction_ = action;
    // подписку целиком вставляют из буфера, остальные поля - одна строка
    const bool multiline = target == EditTarget::Add;
    const size_t limit = multiline ? 100000u : target == EditTarget::CustomDns ? 2048u
                       : target == EditTarget::RenameSubscription ? 80u : 512u;
    input_.open(value, limit, !multiline);
    input_.wake(GetTickCount64());
    updateTimer();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::syncSearch() {
    // поиск применяется прямо по мере набора
    if (editTarget_ == EditTarget::AppSearch) appSearch_ = input_.value();
    else if (editTarget_ == EditTarget::ServerSearch) serverSearch_ = input_.value();
    else return;
    scroll_[(int)tab_] = scrollTarget_[(int)tab_] = 0.f;
}

void MainWindow::closeEditor(bool commit) {
    if (editTarget_ == EditTarget::None) return;
    const EditTarget target = editTarget_;
    const std::wstring value = input_.value();

    if (target == EditTarget::CustomDns && commit && !model_.setCustomDns(text::narrow(value))) return;
    if (target == EditTarget::RenameSubscription && commit) model_.renameSubscription(renameSubId_, text::narrow(value));

    // набранное не теряем даже при отмене: вернутся в поле, когда его откроют снова
    if (target == EditTarget::AppSearch) appSearch_ = value;
    if (target == EditTarget::ServerSearch) serverSearch_ = value;
    if (target == EditTarget::Add) addDraft_ = value;
    if (target == EditTarget::Domain) domainDraft_ = value;
    if (target == EditTarget::CustomDns) dnsDraft_ = commit ? std::wstring() : value;

    editTarget_ = EditTarget::None;
    editAction_ = ActNone;
    input_.close();
    updateTimer();

    if (commit) {
        const std::string utf8 = text::narrow(value);
        if (target == EditTarget::Add) {
            model_.addFromText(utf8);
            addDraft_.clear();
        } else if (target == EditTarget::Domain && !text::trim(utf8).empty()) {
            // в поле могли вставить целый список через запятую или пробел
            if (text::trim(utf8).find_first_of(" ,;\t\r\n") != std::string::npos) model_.addDomains(utf8);
            else model_.addDomain(utf8);
            domainDraft_.clear();
        }
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
}


// --- трей ---

void MainWindow::updateTrayTip() {
    const auto& connection = controller_.snapshot();
    const bool running = connection.vpn == VpnState::Running;
    const bool down = running && controller_.stats().unreachable();
    std::wstring tip = L"Vinyl — " + (down ? std::wstring(L"сервер не отвечает") : statusText(connection.vpn));
    if (running) {
        const std::wstring name = features_.stream ? L"Сервер VPN" :
            !cachedActive_.empty() ? cachedActive_ : text::wide(connection.server.name);
        if (!name.empty()) tip += L"\n" + name;
        const int latency = controller_.stats().latency();
        if (!down && latency > 0) tip += L" · " + std::to_wstring(latency) + L" мс";
    }
    tray_.setTip(tip);
    // Заголовок окна свой и рисуется сам, но системный текст читают панель задач,
    // Alt+Tab и экранный диктор: пусть и там будет видно состояние.
    const std::wstring title = tip.substr(0, tip.find(L'\n'));
    wchar_t current[128] = {};
    GetWindowTextW(hwnd_, current, 128);
    if (title != current) SetWindowTextW(hwnd_, title.c_str());
    tray::State state = tray::State::Off;
    if (connection.busy || connection.checking || connection.recovering ||
        connection.vpn == VpnState::Starting || connection.vpn == VpnState::Stopping) state = tray::State::Busy;
    else if (running) state = down ? tray::State::Warning : tray::State::On;
    else if (connection.vpn == VpnState::Error) state = tray::State::Warning;
    tray_.setState(state);
}

tray::Menu MainWindow::trayMenuModel() {
    Server server;
    const bool ready = model_.pickServer(server);
    const connection::Snapshot& connection = controller_.snapshot();
    if (features_.stream) {
        server.name = "Сервер VPN";
        server.host.clear();
    }
    tray::Menu menu = tray::makeMenu(features_.stream ? streamState_ : cached_, cachedPings_,
                                     connection.vpn == VpnState::Running || connection.vpn == VpnState::Starting,
                                     connection.busy, ready ? &server : nullptr);
    // Состояние первой строкой: ответ на вопрос "работает ли" без открытия окна.
    std::wstring status = statusText(connection.vpn);
    if (connection.vpn == VpnState::Running) {
        const std::wstring name = features_.stream ? L"Сервер VPN" :
            !cachedActive_.empty() ? cachedActive_ : text::wide(connection.server.name);
        if (!name.empty()) status += L" · " + name;
        if (controller_.stats().unreachable()) status += L" · сервер не отвечает";
        else if (controller_.stats().latency() > 0) status += L" · " + std::to_wstring(controller_.stats().latency()) + L" мс";
    }
    // амперсанд в имени сервера меню приняло бы за подчёркивание буквы
    for (size_t at = status.find(L'&'); at != std::wstring::npos; at = status.find(L'&', at + 2)) status.insert(at, 1, L'&');
    menu.status = status;
    return menu;
}

void MainWindow::onTrayCommand(const tray::Command& command) {
    if (destroying_) return;
    switch (command.action) {
    case tray::Action::Open:
        ShowWindow(hwnd_, IsIconic(hwnd_) ? SW_RESTORE : SW_SHOW);
        SetForegroundWindow(hwnd_);
        break;
    case tray::Action::Toggle:
        if (runPhase_ == RunPhase::Finishing && !controller_.snapshot().busy) finishRunOnce(true, {});
        controller_.toggle();
        break;
    case tray::Action::Mini:
        if (dialogOpen_ || preflightVisible_) break;
        ShowWindow(hwnd_, IsIconic(hwnd_) ? SW_RESTORE : SW_SHOW);
        setMini(true);
        SetForegroundWindow(hwnd_);
        break;
    case tray::Action::RunOnce: showRunOnce(); break;
    case tray::Action::Wifi:
        openTool(ToolPage::Wifi);
        ShowWindow(hwnd_, IsIconic(hwnd_) ? SW_RESTORE : SW_SHOW);
        SetForegroundWindow(hwnd_);
        break;
    case tray::Action::Stream: toggleStream(); break;
    case tray::Action::Servers:
        setTab(Tab::Servers);
        ShowWindow(hwnd_, SW_SHOW);
        SetForegroundWindow(hwnd_);
        break;
    case tray::Action::Exit: DestroyWindow(hwnd_); break;
    case tray::Action::SelectServer:
        // Выбор в трее применяется сразу, чтобы не искать второе подтверждение в окне.
        chooseServer(command.serverId);
        break;
    }
}
