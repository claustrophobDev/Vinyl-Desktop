#include "ui/MainWindow.h"
#include "ui/Theme.h"

#include "app/Autostart.h"
#include "app/Elevation.h"
#include "app/Log.h"
#include "app/Paths.h"
#include "app/Install.h"
#include "core/LinkParser.h"
#include "core/Text.h"
#include "ui/Format.h"

#include <windowsx.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <commdlg.h>

#include <fstream>
#include <algorithm>
#include <cmath>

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
static const UINT WM_VINYL_VPN_DONE = WM_APP + 4;
static const UINT WM_VINYL_APPS = WM_APP + 5;
static const UINT WM_VINYL_TOAST = WM_APP + 6;
static const UINT WM_VINYL_LOG = WM_APP + 7;
static const UINT WM_TASKBAR_CREATED = RegisterWindowMessageW(L"TaskbarCreated");
static const UINT kTrayId = 1;
static const UINT kTickTimer = 1;
static const UINT kReconnectTimer = 2;
static const UINT kSubTimer = 3;
// раз в полчаса смотрим, не протухли ли подписки
static const UINT kSubInterval = 30 * 60 * 1000;
// сколько серверов отдаем ядру на автовыборе: больше — лишние замеры каждые три минуты
static const size_t kAutoGroupSize = 16;

struct NavItem { const wchar_t* title; const wchar_t* icon; };
static const NavItem kNav[kTabCount] = {
    { L"Соединение", glyph::play },
    { L"Серверы",   glyph::list },
    { L"Маршруты",  glyph::routes },
    { L"Трафик",    glyph::bolt },
    { L"Настройки", glyph::settings },
};

bool MainWindow::create(HINSTANCE inst, bool autoConnect) {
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

    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd_, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    DWORD corner = DWMWCP_ROUND;
    DwmSetWindowAttribute(hwnd_, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));

    if (!painter_.create(hwnd_, dpi_)) return false;
    ui_.p = &painter_;


    model_.load();
    refreshCache();
    cachedAutostart_ = autostart::enabled();
    HWND target = hwnd_;
    model_.onChanged([target] { PostMessageW(target, WM_VINYL_MODEL, 0, 0); });
    model_.onMessage([this, target](const std::string& message) {
        say(message);
        PostMessageW(target, WM_VINYL_MODEL, 0, 0);
    });
    tunnel_.onState([target](VpnState, const std::string&) { PostMessageW(target, WM_VINYL_STATE, 0, 0); });

    applog::line("загружено серверов: " + std::to_string(model_.state().servers.size()));

    updateMotion();
    addTray();

    AppState state = model_.state();
    if (autoConnect && state.settings.autoConnect && !state.servers.empty()) toggleVpn();

    // Список серверов у панели живет своей жизнью, а пинги за ночь устаревают.
    // Подтягиваем и то и другое сами, иначе автовыбор берет первый попавшийся сервер.
    model_.refreshStale();
    model_.pingAll();
    model_.checkUpdate();
    SetTimer(hwnd_, kSubTimer, kSubInterval, nullptr);
    return true;
}

void MainWindow::show(int cmdShow) {
    ShowWindow(hwnd_, cmdShow);
    UpdateWindow(hwnd_);
}

void MainWindow::refreshActiveServer() {
    // Ядро отдает тег участника, а тег у нас — это id сервера. Переводим в имя,
    // чтобы человек видел, куда его сейчас ведет автовыбор.
    const std::string id = stats_.activeMember();
    if (id.empty() || id == LinkParser::kProxyTag) {
        cachedActive_.clear();
        return;
    }
    Server found;
    cachedActive_ = model_.findServer(id, found) ? text::wide(found.name) : std::wstring();
}

void MainWindow::startConnect() {
    if (vpnBusy_ || vpn_ == VpnState::Running || vpn_ == VpnState::Starting) return;
    toggleVpn();
}

void MainWindow::updateDpi() {
    dpi_ = GetDpiForWindow(hwnd_);
    if (dpi_ == 0) dpi_ = 96;
    painter_.setDpi(dpi_);
}

void MainWindow::refreshCache() {
    cached_ = model_.state();
    serversView_.invalidate();
    cachedPings_ = model_.pings();
    cachedRefreshing_ = model_.refreshing();
    cachedPinging_ = model_.pinging();
    hasCachedServer_ = model_.pickServer(cachedServer_);
    cachedUpdate_ = text::wide(model_.updateVersion());
    cachedWhere_ = text::wide(model_.whereAmI());
    cachedCheckingWhere_ = model_.checkingWhere();
    // автозапуск тут не трогаем: это запрос к планировщику задач по com, а refreshCache
    // зовется на каждое изменение модели — во время пинга это десятки раз в секунду
}

ViewContext MainWindow::makeContext() {
    return ViewContext{
        painter_, ui_,
        cached_, cachedPings_, cachedRefreshing_, apps_, logLines_, vpnError_, appSearch_, serverSearch_,
        cachedUpdate_, cachedWhere_, cachedActive_, stats_, cachedConnections_,
        (vpn_ == VpnState::Running || vpn_ == VpnState::Stopping) && !connectedServer_.id.empty() ?
            &connectedServer_ : hasCachedServer_ ? &cachedServer_ : nullptr,
        &editRect_,
        vpn_,
        cachedPinging_,
        model_.needReconnect(),
        proxyHint_,
        cachedCheckingWhere_,
        (int)logSource_,
        cachedAutostart_,
        editTarget_ == EditTarget::Add,
        editTarget_ == EditTarget::Domain,
        editAction_, editValue_, editState_,
        scroll(), angle_, glow_, discHover_, appsLoading_, pointerX_, pointerY_
    };
}

void MainWindow::say(const std::string& message) {
    if (message.empty()) return;
    std::lock_guard<std::mutex> lock(toastMutex_);
    toast_ = text::wide(message);
    toastUntil_ = GetTickCount64() + 3500;
    PostMessageW(hwnd_, WM_VINYL_TOAST, 0, 0);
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
    if (self) return self->onMessage(msg, w, l);
    return DefWindowProcW(h, msg, w, l);
}

LRESULT MainWindow::onMessage(UINT msg, WPARAM w, LPARAM l) {
    if (msg == WM_TASKBAR_CREATED) {
        trayAdded_ = false;
        addTray();
        updateTrayTip();
        return 0;
    }
    switch (msg) {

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

        if (!IsZoomed(hwnd_)) {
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
            if (id == ActMinimize || id == ActMaximize || id == ActCloseWindow) return HTCLIENT;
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
        auto mm = reinterpret_cast<MINMAXINFO*>(l);
        mm->ptMinTrackSize.x = (LONG)painter_.dp(1000);
        mm->ptMinTrackSize.y = (LONG)painter_.dp(720);
        return 0;
    }

    case WM_SIZE: {
        if (w != SIZE_MINIMIZED) painter_.resize(LOWORD(l), HIWORD(l));
        closeEditor(false);
        updateTimer();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    }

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

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(hwnd_, &ps);
        render();
        EndPaint(hwnd_, &ps);
        return 0;
    }

    // Таймер больше не двигает анимации: он только будит окно на редкие вещи вроде
    // счетчиков скорости и всплывающего сообщения. Кадры гонит render().
    case WM_TIMER: {
        if (w == kSubTimer) {
            model_.refreshStale();
            return 0;
        }
        if (w == kReconnectTimer) {
            KillTimer(hwnd_, kReconnectTimer);
            if (!wantConnected_ || destroying_) return 0;
            // ядро сейчас занято (например, поднимает защиту) — подождем и попробуем снова
            if (vpnBusy_) scheduleReconnect(1000);
            else runVpn(true);
            return 0;
        }
        if (w != kTickTimer) return 0;
        const ULONGLONG now = GetTickCount64();
        bool needRedraw = false;
        if (editTarget_ != EditTarget::None) {
            const bool on = ((now - caretSince_) / 530) % 2 == 0;
            if (on != editState_.caretOn) {
                editState_.caretOn = on;
                needRedraw = true;
            }
        }
        if ((tab_ == Tab::Home || tab_ == Tab::Connections) && vpn_ == VpnState::Running &&
            now - lastStatsFrame_ >= 1000) {
            lastStatsFrame_ = now;
            if (tab_ == Tab::Connections) cachedConnections_ = stats_.connections();
            refreshActiveServer();
            needRedraw = true;
        }
        {
            std::lock_guard<std::mutex> lock(toastMutex_);
            if (!toast_.empty() && now >= toastUntil_) {
                toast_.clear();
                needRedraw = true;
            }
        }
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

    case WM_VINYL_STATE: {
        applyVpnState();
        return 0;
    }

    case WM_VINYL_MODEL: {
        refreshCache();
        ui_.zones.clear();
        updateTimer();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    }

    case WM_VINYL_TOAST:
        updateTimer();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;

    case WM_VINYL_VPN_DONE:
        if (vpnWorker_.joinable()) vpnWorker_.join();
        vpnBusy_ = false;
        applyVpnState();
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
            SetCursor(LoadCursorW(nullptr, ui_.hot >= 0 ? IDC_HAND : IDC_ARROW));
            return TRUE;
        }
        break;

    case WM_MOUSEMOVE: {
        if (tab_ == Tab::Home) {
            const auto area = contentArea(painter_.size());
            targetPointerX_ = std::clamp((float(GET_X_LPARAM(l)) - (area.left + area.right) * .5f) /
                                        std::max(painter_.dp(1.f), (area.right - area.left) * .5f), -1.f, 1.f);
            targetPointerY_ = std::clamp((float(GET_Y_LPARAM(l)) - (area.top + area.bottom) * .5f) /
                                        std::max(painter_.dp(1.f), (area.bottom - area.top) * .5f), -1.f, 1.f);
            InvalidateRect(hwnd_, nullptr, FALSE);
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
            SetCursor(LoadCursorW(nullptr, id >= 0 ? IDC_HAND : IDC_ARROW));
            updateTimer();
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return 0;
    }

    case WM_MOUSELEAVE: {
        targetPointerX_ = targetPointerY_ = 0.f;
        tracking_ = false;
        wheelCursor_.x = -1;
        ui_.hot = ActNone;
        ui_.pressed = ActNone;
        updateTimer();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    }

    case WM_MOUSEWHEEL: {
        if (tab_ == Tab::Home) return 0;
        int delta = GET_WHEEL_DELTA_WPARAM(w);
        if (editTarget_ == EditTarget::Domain) closeEditor(false);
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
            ShowWindow(hwnd_, IsZoomed(hwnd_) ? SW_RESTORE : SW_MAXIMIZE);
            return 0;
        }
        break;

    case WM_LBUTTONDOWN: {
        int id = ui_.hitTest((float)GET_X_LPARAM(l), (float)GET_Y_LPARAM(l));
        ui_.pressed = id;
        SetCapture(hwnd_);
        if (editTarget_ != EditTarget::None && id == editAction_) {
            // ткнули в то же поле - ставим каретку туда, куда попали
            editState_.caret = w::caretAt(painter_, editRect_, editValue_, editState_.scrollX,
                                          (float)GET_X_LPARAM(l));
            editState_.selFrom = editState_.selTo = editState_.caret;
            caretSince_ = GetTickCount64();
            editState_.caretOn = true;
        } else if (editTarget_ != EditTarget::None && id != ActAddField && id != ActDomainField &&
                   id != ActAppSearch && id != ActServerSearch && id != ActDomainAdd && id != ActAddSubmit) {
            closeEditor(false);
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

    case WM_CHAR: {
        if (editTarget_ == EditTarget::None) return 0;
        // управляющие символы обрабатываются в WM_KEYDOWN
        if (w >= 32 && w != 127) {
            insertText(std::wstring(1, (wchar_t)w));
            caretSince_ = GetTickCount64();
            editState_.caretOn = true;
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return 0;
    }

    case WM_KEYDOWN:
        if (handleEditKey(w)) { InvalidateRect(hwnd_, nullptr, FALSE); return 0; }
        if (w == VK_SPACE && tab_ == Tab::Home) { toggleVpn(); return 0; }
        if (w == VK_F5 && tab_ == Tab::Servers) { model_.refreshAll(); return 0; }
        if (w == VK_F5 && tab_ == Tab::Routes) { refreshApps(); return 0; }
        if (tab_ != Tab::Home && (w == VK_NEXT || w == VK_PRIOR || w == VK_HOME || w == VK_END)) {
            float page = contentArea(painter_.size()).bottom - contentArea(painter_.size()).top - painter_.dp(62.f);
            setScroll(w == VK_HOME ? 0.f : w == VK_END ? contentHeight_ :
                      scrollTarget_[(int)tab_] + (w == VK_NEXT ? page : -page));
            updateTimer();
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        }
        break;

    case WM_VINYL_TRAY: {
        if (LOWORD(l) == WM_LBUTTONUP || LOWORD(l) == WM_LBUTTONDBLCLK) {
            ShowWindow(hwnd_, IsIconic(hwnd_) ? SW_RESTORE : SW_SHOW);
            SetForegroundWindow(hwnd_);
        } else if (LOWORD(l) == WM_RBUTTONUP) {
            trayMenu();
        }
        return 0;
    }

    case WM_COMMAND: {
        switch (LOWORD(w)) {
        case 100: ShowWindow(hwnd_, IsIconic(hwnd_) ? SW_RESTORE : SW_SHOW); SetForegroundWindow(hwnd_); break;
        case 101: toggleVpn(); break;
        case 102: setTab(Tab::Servers); ShowWindow(hwnd_, SW_SHOW); SetForegroundWindow(hwnd_); break;
        case 103: DestroyWindow(hwnd_); break;
        default: {
            const size_t index = (size_t)(LOWORD(w) - 200);
            if (LOWORD(w) < 200 || index >= trayServers_.size()) break;
            model_.select(trayServers_[index]);
            refreshCache();
            // Если туннель уже работает, применяем сразу: иначе человек сменит сервер
            // в трее и не поймет, почему ничего не изменилось.
            if (vpn_ == VpnState::Running && !vpnBusy_) runVpn(true);
            break;
        }
        }
        return 0;
    }

    case WM_CLOSE:
        ShowWindow(hwnd_, SW_HIDE);  // закрытие прячет в трей, выход через меню трея
        return 0;

    case WM_QUERYENDSESSION:
        return TRUE;

    case WM_ENDSESSION:
        // Винда закрывает сеанс и просто прибьет нас следом. Ядро надо погасить самим:
        // после TerminateProcess в системе остается живой сетевой адаптер, и при
        // следующем входе туннель уже не поднимется.
        if (w) {
            cancelReconnect();
            if (vpnWorker_.joinable()) vpnWorker_.join();
            vpnBusy_ = false;
            stats_.stop();
            tunnel_.stop();
        }
        return 0;

    case WM_POWERBROADCAST:
        // После сна туннель обычно формально жив, но трафик через него уже не идет:
        // маршруты и интерфейсы в системе успели смениться. Проще поднять заново.
        if (w == PBT_APMRESUMEAUTOMATIC || w == PBT_APMRESUMESUSPEND) {
            if (wantConnected_ && !destroying_) {
                applog::line("вернулись из сна, переподключаемся");
                reconnectTry_ = 0;
                scheduleReconnect(3000);
            }
        }
        return TRUE;

    case WM_DESTROY:
        destroying_ = true;
        wantConnected_ = false;
        cancelReconnect();
        // сначала фоновые задачи: они дергают окно, и доработать после его смерти им нельзя
        if (vpnWorker_.joinable()) vpnWorker_.join();
        if (appsWorker_.joinable()) appsWorker_.join();
        model_.stop();
        stats_.stop();
        tunnel_.stop();
        // ядро снимает системный прокси само, но если его прибили — подчистим
        Tunnel::clearStaleSystemProxy();
        KillTimer(hwnd_, kTickTimer);
        KillTimer(hwnd_, kSubTimer);
        removeTray();
        painter_.discard();
        PostQuitMessage(0);
        return 0;
    }

    return DefWindowProcW(hwnd_, msg, w, l);
}

// --- отрисовка ---

D2D1_RECT_F MainWindow::contentArea(D2D1_SIZE_F size) const {
    return D2D1::RectF(sidebarW() + painter_.dp(32.f), titleBarH() + painter_.dp(34.f),
                       size.width - painter_.dp(32.f), size.height - painter_.dp(28.f));
}

void MainWindow::setScroll(float value) {
    D2D1_RECT_F area = contentArea(painter_.size());
    float view = area.bottom - area.top - painter_.dp(tab_ == Tab::Servers ? 170.f : 62.f);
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

    const bool running = vpn_ == VpnState::Running;
    const bool starting = vpn_ == VpnState::Starting;
    bool moving = ui_.animate(dt, animations_);

    if (animations_ && tab_ == Tab::Home && (running || starting)) {
        angle_ = std::fmod(angle_ + dt * (starting ? 90.f : 24.f), 360.f);
        moving = true;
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
    approach(glow_, running ? 1.f : starting ? 0.6f : 0.f, 6.f, 0.002f);
    approach(navPosition_, float(tab_), 18.f, 0.001f);
    approach(discHover_, ui_.hot == ActConnect ? 1.f : 0.f, 16.f, 0.002f);
    approach(pointerX_, animations_ ? targetPointerX_ : 0.f, 8.f, .001f);
    approach(pointerY_, animations_ ? targetPointerY_ : 0.f, 8.f, .001f);
    // помедленнее, чем было: иначе щелчок колеса успевает доехать до следующего и прокрутка идет ступеньками
    approach(scroll_[(int)tab_], scrollTarget_[(int)tab_], 17.f, 0.15f);
    approach(tabFade_, 1.f, 12.f, 0.004f);

    bool hasToast = false;
    {
        std::lock_guard<std::mutex> lock(toastMutex_);
        hasToast = !toast_.empty();
        if (hasToast) toastShown_ = toast_;
    }
    approach(toastFade_, hasToast ? 1.f : 0.f, 14.f, 0.004f);
    return moving;
}

void MainWindow::updateTimer() {
    // Таймер остался только для редких дел. Анимацию гонит цикл кадров в render(),
    // потому что WM_TIMER выше 64 кадров не умеет и его вытесняет колесико мыши.
    UINT interval = 0;
    if (!destroying_ && IsWindowVisible(hwnd_) && !IsIconic(hwnd_)) {
        if ((tab_ == Tab::Home || tab_ == Tab::Connections) && vpn_ == VpnState::Running) interval = 1000;
        if (editTarget_ != EditTarget::None) interval = 100;   // мигание каретки
        std::lock_guard<std::mutex> lock(toastMutex_);
        if (!toast_.empty()) interval = 100;
    }
    if (interval == timerInterval_) return;
    KillTimer(hwnd_, kTickTimer);
    timerInterval_ = interval;
    if (interval) SetTimer(hwnd_, kTickTimer, interval, nullptr);
}

void MainWindow::render() {
    if (IsIconic(hwnd_)) return;
    if (!painter_.ready() && !painter_.create(hwnd_, dpi_)) return;



    const bool moving = animate();

    ui_.reset();
    ui_.offsetY = 0.f;
    painter_.begin(theme::background);
    D2D1_SIZE_F size = painter_.size();

    // Фон не заливка одним цветом: к низу он чуть светлее, а по углам разлито свечение.
    // Из-за этого окно выглядит объемным, а не листом бумаги.
    painter_.roundGradient(D2D1::RectF(0, 0, size.width, size.height), 0.f,
                           theme::background, theme::heroBottom, Grad::Vertical);
    painter_.glow(D2D1::Point2F(size.width * 0.42f, -size.height * 0.12f), size.width * 0.62f,
                  theme::accentCool, 0.07f);
    painter_.glow(D2D1::Point2F(size.width * 1.02f, size.height * 1.05f), size.width * 0.55f,
                  theme::accentWarm, 0.035f);

    drawSidebar(size);

    D2D1_RECT_F area = contentArea(size);
    // при смене вкладки содержимое всплывает снизу и проявляется, иначе оно подменяется рывком
    const bool switching = tabFade_ < 0.999f;
    if (switching) {
        const float lift = (1.f - tabFade_) * painter_.dp(14.f);
        area.top += lift;
        area.bottom += lift;
        // слой держим ровно по области содержимого, весь экран копировать незачем
        painter_.pushOpacity(tabFade_, D2D1::RectF(area.left, 0.f, size.width, size.height));
    }
    ViewContext context = makeContext();
    switch (tab_) {
    case Tab::Home:     contentHeight_ = homeView_.draw(context, area); break;
    case Tab::Servers:  contentHeight_ = serversView_.draw(context, area); break;
    case Tab::Routes:   contentHeight_ = routesView_.draw(context, area); break;
    case Tab::Connections: contentHeight_ = connectionsView_.draw(context, area); break;
    case Tab::Settings: contentHeight_ = settingsView_.draw(context, area); break;
    }
    if (switching) painter_.popOpacity();

    // длинная строка не влезает в поле, поэтому держим каретку в видимой части
    if (editTarget_ != EditTarget::None) {
        auto zone = std::find_if(ui_.zones.begin(), ui_.zones.end(),
                                 [this](const Zone& item) { return item.id == editAction_; });
        if (zone != ui_.zones.end()) {
            editRect_ = zone->rect;
            const float room = (editRect_.right - painter_.dp(10.f)) - (editRect_.left + painter_.dp(14.f));
            const float caretX = painter_.measure(editValue_.substr(0, editState_.caret),
                                                  Font::BodyLarge, 100000.f).width;
            const float total = painter_.measure(editValue_, Font::BodyLarge, 100000.f).width;
            float shift = editState_.scrollX;
            if (caretX - shift > room - painter_.dp(6.f)) shift = caretX - room + painter_.dp(6.f);
            if (caretX - shift < 0.f) shift = caretX;
            shift = std::clamp(shift, 0.f, std::max(0.f, total - room + painter_.dp(6.f)));
            if (shift != editState_.scrollX) {
                editState_.scrollX = shift;
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
        }
    }

    const float oldScroll = scroll();
    setScroll(scrollTarget_[(int)tab_]);
    // Удаление последней строки не должно оставлять экран за концом списка.
    float viewport = area.bottom - area.top - painter_.dp(tab_ == Tab::Servers ? 170.f : 62.f);
    scroll_[(int)tab_] = std::clamp(scroll(), 0.f, std::max(0.f, contentHeight_ - viewport));
    if (scroll() != oldScroll) InvalidateRect(hwnd_, nullptr, FALSE);

    // после прокрутки под курсором уже другая строка, иначе подсветка висит на старой
    if (wheelCursor_.x >= 0) {
        int id = ui_.hitTest((float)wheelCursor_.x, (float)wheelCursor_.y);
        if (id != ui_.hot) {
            ui_.hot = id;
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
    }

    drawChrome(size);
    drawToast(size);

    if (!painter_.end()) {
        painter_.discard();
        painter_.create(hwnd_, dpi_);
        InvalidateRect(hwnd_, nullptr, FALSE);
    } else if ((moving || ui_.needsFrame) && IsWindowVisible(hwnd_)) {
        // Пока что-то движется, сразу просим следующий кадр. EndDraw ждет развертку,
        // так что цикл сам держит частоту монитора и не крутится вхолостую.
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
    updateTimer();
}

void MainWindow::drawChrome(D2D1_SIZE_F size) {
    Painter& p = painter_;
    const float bar = titleBarH();
    p.text(L"VINYL  /  DESKTOP", Font::LabelSmall,
           D2D1::RectF(sidebarW() + p.dp(32.f), 0, size.width - p.dp(170.f), bar),
           w::alpha(theme::textMuted, .7f), Align::Left, VAlign::Middle);
    const float w = p.dp(46.f);
    const bool zoomed = IsZoomed(hwnd_) != FALSE;

    struct Button { int id; const wchar_t* icon; };
    const Button items[3] = {
        { ActCloseWindow, glyph::close },
        { ActMaximize,    zoomed ? glyph::restore : glyph::maximize },
        { ActMinimize,    glyph::minimize },
    };

    for (int i = 0; i < 3; i++) {
        const float right = size.width - i * w;
        D2D1_RECT_F r = D2D1::RectF(right - w, 0, right, bar);
        const bool close = items[i].id == ActCloseWindow;

        if (ui_.hot == items[i].id) {
            // подсветку держим скругленной и с отступом, квадрат до самого угла окна выглядит грубо
            D2D1_RECT_F pad = w::inset(r, p.dp(5.f), p.dp(7.f));
            if (close) {
                p.roundGradient(pad, p.dp(9.f), D2D1::ColorF(0xFF4A63), D2D1::ColorF(0xD31432), Grad::Vertical);
            } else {
                p.round(pad, p.dp(9.f), theme::strokeStrong());
            }
        }
        p.text(items[i].icon, Font::Icon, r,
               ui_.hot == items[i].id ? D2D1::ColorF(0xFFFFFF) : theme::textSecond,
               Align::Center, VAlign::Middle);
        ui_.zone(r, items[i].id);
    }
}

void MainWindow::drawSidebar(D2D1_SIZE_F size) {
    Painter& p = painter_;
    const float width = sidebarW();
    p.rect(D2D1::RectF(0, 0, width, size.height), theme::sidebar);
    p.line(D2D1::Point2F(width, 0), D2D1::Point2F(width, size.height), theme::stroke());
    const auto mark = D2D1::Point2F(p.dp(43.f), p.dp(64.f));
    p.circleGradient(mark, p.dp(19.f), theme::accentBright, theme::primary);
    p.circle(mark, p.dp(14.f), theme::sidebar);
    p.ring(mark, p.dp(10.5f), w::alpha(theme::accent, .65f), p.dp(.8f));
    p.circle(mark, p.dp(3.3f), theme::accent);
    p.text(L"vinyl", Font::Headline, D2D1::RectF(p.dp(73.f), p.dp(39.f), width - p.dp(20.f), p.dp(80.f)),
           theme::text, Align::Left, VAlign::Middle);
    p.text(L"PRIVATE NETWORK", Font::LabelSmall,
           D2D1::RectF(p.dp(26.f), p.dp(100.f), width - p.dp(16.f), p.dp(120.f)), theme::textMuted);

    const float top = p.dp(150.f), step = p.dp(54.f), rowH = p.dp(44.f);
    const float left = p.dp(16.f), right = width - p.dp(16.f);
    const auto selection = D2D1::RectF(left, top + navPosition_ * step, right, top + navPosition_ * step + rowH);
    p.roundGradient(selection, p.dp(12.f), theme::surfaceHigh, theme::surfaceTop, Grad::Diagonal);
    p.roundBorder(selection, p.dp(12.f), w::alpha(theme::accentBright, .12f));
    for (int i = 0; i < kTabCount; ++i) {
        const auto r = D2D1::RectF(left, top + i * step, right, top + i * step + rowH);
        const int id = ActNavBase + i;
        const bool selected = int(tab_) == i;
        if (!selected) p.round(r, p.dp(12.f), w::alpha(theme::text, ui_.hoverAmount(id) * .045f));
        p.text(kNav[i].icon, Font::Icon, D2D1::RectF(r.left + p.dp(14.f), r.top, r.left + p.dp(36.f), r.bottom),
               selected ? theme::accent : theme::textMuted, Align::Center, VAlign::Middle);
        p.text(kNav[i].title, Font::BodyLarge, D2D1::RectF(r.left + p.dp(49.f), r.top, r.right - p.dp(15.f), r.bottom),
               selected ? theme::text : theme::textSecond, Align::Left, VAlign::Middle);
        if (selected) p.circle(D2D1::Point2F(r.right - p.dp(12.f), (r.top + r.bottom) * .5f), p.dp(2.5f), theme::accent);
        ui_.zone(r, id);
    }

    const auto status = D2D1::RectF(p.dp(24.f), size.height - p.dp(142.f), width - p.dp(24.f), size.height - p.dp(69.f));
    p.line(D2D1::Point2F(status.left, status.top - p.dp(16.f)), D2D1::Point2F(status.right, status.top - p.dp(16.f)), theme::stroke());
    const auto color = statusColor(vpn_);
    p.circle(D2D1::Point2F(status.left + p.dp(4.f), status.top + p.dp(14.f)), p.dp(3.f), color);
    p.text(vpn_ == VpnState::Error ? L"Ошибка соединения" : statusText(vpn_), Font::LabelMedium,
           D2D1::RectF(status.left + p.dp(16.f), status.top + p.dp(3.f), status.right, status.top + p.dp(25.f)),
           color, Align::Left, VAlign::Middle);
    p.text(vpn_ == VpnState::Running ? L"Туннель активен" : L"На вашей частоте.", Font::BodyMedium,
           D2D1::RectF(status.left, status.top + p.dp(33.f), status.right, status.top + p.dp(54.f)), theme::textMuted);
    p.text("DESKTOP  /  " + std::string(install::kVersion), Font::LabelSmall,
           D2D1::RectF(p.dp(24.f), size.height - p.dp(40.f), width - p.dp(20.f), size.height - p.dp(20.f)), theme::textMuted);
}
void MainWindow::drawToast(D2D1_SIZE_F size) {
    if (toastFade_ <= 0.004f || toastShown_.empty()) return;
    Painter& p = painter_;
    const float fade = std::clamp(toastFade_, 0.f, 1.f);

    const float iconRoom = p.dp(34.f);
    float width = std::min(p.measure(toastShown_, Font::BodyLarge, size.width).width + iconRoom + p.dp(38.f),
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
           D2D1::RectF(r.left + iconRoom + p.dp(10.f), r.top, r.right - p.dp(18.f), r.bottom),
           faded(theme::text), Align::Left, VAlign::Middle);
}

// --- впн ---

void MainWindow::toggleVpn() {
    if (vpnBusy_) return;
    runVpn(vpn_ != VpnState::Running && vpn_ != VpnState::Starting);
}

void MainWindow::runVpn(bool connect) {
    if (vpnBusy_) return;
    Server server;
    if (connect && !model_.pickServer(server)) {
        refreshCache();
        say("Сначала добавьте сервер");
        setTab(Tab::Servers);
        return;
    }
    AppState state = model_.state();
    // Туннель без прав администратора не поднять: свой сетевой адаптер создать не дадут.
    // Просим права здесь, а не при запуске, чтобы окно открывалось без лишнего UAC.
    if (connect && state.settings.transport == Transport::Tunnel && !elevation::isElevated()) {
        // Права уже просили и не получили (отказ в UAC, отключенный UAC, не админ):
        // второй раз спрашивать бессмысленно, лучше показать выход.
        if (!elevation::relaunched()) {
            say("Нужны права администратора, перезапускаю");
            if (elevation::relaunch(L"--connect")) {
                // новый экземпляр уже ждет, пока мы освободим место
                DestroyWindow(hwnd_);
                return;
            }
        }
        vpn_ = VpnState::Error;
        vpnError_ = L"Без прав администратора туннель не поднять";
        proxyHint_ = true;
        wantConnected_ = false;
        updateTrayTip();
        updateTimer();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    proxyHint_ = false;
    if (connect) {
        connectedServer_ = server;
        model_.setNeedReconnect(false);
    } else {
        // отключил человек — обрыв больше не повод что-то поднимать
        wantConnected_ = false;
        wasRunning_ = false;
        reconnectTry_ = 0;
    }

    cancelReconnect();
    if (connect) wantConnected_ = true;
    blocking_ = false;
    vpnBusy_ = true;
    vpn_ = connect ? VpnState::Starting : VpnState::Stopping;
    vpnError_.clear();
    updateTrayTip();
    updateTimer();
    InvalidateRect(hwnd_, nullptr, FALSE);
    // На автовыборе отдаем ядру целую группу: дальше оно само меряет задержку и держит
    // лучший сервер, а если тот отвалится — переключится без нашего участия.
    std::vector<Server> group;
    if (connect) group = model_.pickGroup(kAutoGroupSize);
    if (connect && group.empty()) group.push_back(server);

    vpnWorker_ = std::thread([this, connect, group, routing = state.routing, settings = state.settings] {
        stats_.stop();
        tunnel_.stop();
        if (connect) tunnel_.start(group, routing, settings);
        PostMessageW(hwnd_, WM_VINYL_VPN_DONE, 0, 0);
    });
}

void MainWindow::applyVpnState() {
    VpnState before = vpn_;
    VpnState state = tunnel_.state();
    if (vpnBusy_ && (state == VpnState::Stopped || state == VpnState::Stopping)) return;

    if (blocking_) {
        // Ядро работает, но это глухой туннель: наружу он никого не пускает.
        // Для человека это по-прежнему переподключение, так и показываем.
        vpn_ = state == VpnState::Error ? VpnState::Error : VpnState::Starting;
        vpnError_ = text::wide(tunnel_.message());
        updateTrayTip();
        updateTimer();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    vpn_ = state;
    vpnError_ = text::wide(tunnel_.message());

    if (vpn_ != VpnState::Running) cachedActive_.clear();
    if (vpn_ == VpnState::Running && before != VpnState::Running) {
        // Про восстановление говорим только если до этого рвалось: иначе это обычное
        // подключение, и сообщать не о чем.
        if (reconnectTry_ > 0) trayNotify(L"Vinyl", L"Связь восстановлена");
        stats_.start(tunnel_.apiPort());
        reconnectTry_ = 0;
        wasRunning_ = true;
        model_.rememberConnected(connectedServer_.id);
    }
    if (vpn_ != VpnState::Running && !vpnBusy_) stats_.stop();

    // Ядро могло уйти само: моргнула сеть, отвалился сервер, кончился ключ. Оставлять
    // человека без туннеля молча нельзя — пробуем поднять обратно, с паузой побольше
    // на каждой следующей попытке. Если туннель еще ни разу не поднялся, дело не в
    // обрыве, а в конфиге или правах: тут переподключение не поможет, показываем ошибку.
    if (vpn_ == VpnState::Error && wantConnected_ && wasRunning_ && !vpnBusy_ && !destroying_) {
        const unsigned delays[] = { 2000, 5000, 15000 };
        const int attempts = (int)(sizeof(delays) / sizeof(delays[0]));
        // С включенной защитой сдаваться некуда: трафик все равно заблокирован,
        // так что пробуем дальше, пока человек сам не нажмет отключение.
        const bool guard = cached_.settings.killSwitch;
        if (reconnectTry_ < attempts || guard) {
            const unsigned delay = delays[reconnectTry_ < attempts ? reconnectTry_ : attempts - 1];
            reconnectTry_++;
            applog::line("туннель оборвался, попытка " + std::to_string(reconnectTry_) +
                         " через " + std::to_string(delay / 1000) + " с");
            say(guard ? "Связь потеряна, трафик заблокирован" : "Соединение потеряно, переподключаемся");
            // только на первой попытке: дальше это был бы спам
            if (reconnectTry_ == 1) {
                trayNotify(L"Vinyl", guard ? L"Связь потеряна, трафик заблокирован"
                                           : L"Связь потеряна, переподключаемся");
            }
            scheduleReconnect(delay);
            if (guard) blockTraffic();
        } else {
            applog::line("переподключиться не вышло, ждем человека");
            wantConnected_ = false;
            wasRunning_ = false;
            reconnectTry_ = 0;
        }
    }

    updateTrayTip();
    updateTimer();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::scheduleReconnect(unsigned delayMs) {
    if (destroying_) return;
    SetTimer(hwnd_, kReconnectTimer, delayMs, nullptr);
}

void MainWindow::cancelReconnect() {
    KillTimer(hwnd_, kReconnectTimer);
}

void MainWindow::blockTraffic() {
    if (vpnBusy_ || destroying_ || blocking_) return;
    blocking_ = true;
    vpnBusy_ = true;
    vpn_ = VpnState::Starting;
    vpnError_.clear();
    updateTrayTip();
    updateTimer();
    InvalidateRect(hwnd_, nullptr, FALSE);
    vpnWorker_ = std::thread([this, settings = cached_.settings] {
        stats_.stop();
        tunnel_.stop();
        tunnel_.startBlocking(settings);
        PostMessageW(hwnd_, WM_VINYL_VPN_DONE, 0, 0);
    });
}

// --- действия ---

void MainWindow::setTab(Tab tab) {
    if (tab_ == tab) return;
    closeEditor(false);
    tab_ = tab;
    // не с нуля: на первых кадрах содержимое было бы совсем прозрачным и мигало пустотой
    tabFade_ = 0.12f;
    ui_.zones.clear();
    ui_.hot = ActNone;
    ui_.pressed = ActNone;
    if (tab == Tab::Routes) refreshApps();
    if (tab == Tab::Connections) cachedConnections_ = stats_.connections();
    // журнал читаем с диска не сразу: пусть сначала уйдет первый кадр перехода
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
    if (id >= ActServerFav) {
        const AppState& state = cached_;
        size_t index = (size_t)(id - ActServerFav);
        if (index < state.servers.size()) model_.toggleFavorite(state.servers[index].id);
        return;
    }
    if (id >= ActDomainBase) {
        const AppState& state = cached_;
        size_t index = (size_t)(id - ActDomainBase);
        if (index < state.routing.directDomains.size()) model_.removeDomain(state.routing.directDomains[index]);
        return;
    }
    if (id >= ActAppBase) {
        size_t index = (size_t)(id - ActAppBase);
        if (index < apps_.size()) model_.toggleApp(apps_[index].exe);
        return;
    }
    if (id >= ActSubDelete) {
        const AppState& state = cached_;
        size_t index = (size_t)(id - ActSubDelete);
        if (index < state.subscriptions.size()) model_.deleteSubscription(state.subscriptions[index].id);
        return;
    }
    if (id >= ActSubRefresh) {
        const AppState& state = cached_;
        size_t index = (size_t)(id - ActSubRefresh);
        if (index < state.subscriptions.size()) model_.refresh(state.subscriptions[index].id);
        return;
    }
    if (id >= ActServerDelete) {
        const AppState& state = cached_;
        size_t index = (size_t)(id - ActServerDelete);
        if (index < state.servers.size()) model_.deleteServer(state.servers[index].id);
        return;
    }
    if (id >= ActServerBase) {
        const AppState& state = cached_;
        size_t index = (size_t)(id - ActServerBase);
        if (index >= state.servers.size()) return;
        const Server& server = state.servers[index];
        if (!server.unsupported.empty()) say(server.unsupported);
        else model_.select(server.id);
        return;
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
    if (id >= ActModeBase && id < ActModeBase + 3) {
        model_.setAppMode((AppMode)(id - ActModeBase));
        return;
    }
    if (id >= ActDnsBase && id < ActDnsBase + 3) {
        model_.setDns((RemoteDns)(id - ActDnsBase));
        return;
    }

    switch (id) {
    case ActMinimize: ShowWindow(hwnd_, SW_MINIMIZE); break;
    case ActMaximize: ShowWindow(hwnd_, IsZoomed(hwnd_) ? SW_RESTORE : SW_MAXIMIZE); break;
    case ActCloseWindow: ShowWindow(hwnd_, SW_HIDE); break;
    case ActConnect: toggleVpn(); break;
    case ActReconnect: runVpn(true); break;
    case ActPaste: pasteFromClipboard(); break;
    case ActPingAll: model_.pingAll(); break;
    case ActRefreshAll: model_.refreshAll(); break;
    case ActAutoSelect: model_.select(kAutoServerId); break;
    case ActServerCard: setTab(Tab::Servers); break;
    case ActBypassBanks: model_.setBypassBanks(!model_.state().routing.bypassBanks); break;
    case ActDirectRu: model_.setDirectRuSites(!model_.state().routing.directRuSites); break;
    case ActIpv6: model_.setIpv6(!model_.state().settings.ipv6); break;
    case ActKillSwitch: model_.setKillSwitch(!model_.state().settings.killSwitch); break;
    case ActTransportBase: model_.setTransport(Transport::Tunnel); break;
    case ActTransportBase + 1: model_.setTransport(Transport::Proxy); break;
    case ActCheckIp: model_.checkWhereAmI(); break;
    case ActLogSourceBase:
    case ActLogSourceBase + 1: {
        const LogSource wanted = id == ActLogSourceBase ? LogSource::Core : LogSource::App;
        if (wanted == logSource_) break;
        logSource_ = wanted;
        reloadLog();
        InvalidateRect(hwnd_, nullptr, FALSE);
        break;
    }
    case ActUseProxyMode:
        // человек согласился на режим без прав прямо с карточки ошибки
        model_.setTransport(Transport::Proxy);
        model_.setNeedReconnect(false);
        proxyHint_ = false;
        refreshCache();
        runVpn(true);
        break;
    case ActUpdate: {
        const std::string url = model_.updateUrl();
        if (!url.empty()) ShellExecuteW(hwnd_, L"open", text::wide(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        break;
    }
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

    // Восстановление затирает текущий список серверов, поэтому спрашиваем.
    const int answer = MessageBoxW(hwnd_,
        L"Текущие серверы, подписки и правила будут заменены тем, что в файле.\n\nПродолжить?",
        L"Восстановление настроек", MB_ICONQUESTION | MB_YESNO | MB_DEFBUTTON2);
    if (answer != IDYES) return;

    if (model_.importFrom(file)) {
        refreshCache();
        serversView_.invalidate();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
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
        apps_.push_back({ exe, text::wide(label) });
    }
    model_.toggleApp(exe);
    say("Добавлено: " + exe);
}

void MainWindow::pasteFromClipboard() {
    if (!OpenClipboard(hwnd_)) {
        say("Не получилось открыть буфер обмена");
        return;
    }
    std::wstring value;
    HANDLE data = GetClipboardData(CF_UNICODETEXT);
    if (data != nullptr) {
        const wchar_t* locked = (const wchar_t*)GlobalLock(data);
        if (locked != nullptr) {
            value = locked;
            GlobalUnlock(data);
        }
    }
    CloseClipboard();

    if (value.empty()) {
        say("В буфере обмена ничего нет");
        return;
    }
    model_.addFromText(text::narrow(value));
}

void MainWindow::reloadLog() {
    logLines_.clear();
    // Журнала два: ядро пишет про соединения и обрывы, мы — про то, что решила сама
    // программа (какой порт заняли, почему выключили ipv6, что ушло в группу автовыбора).
    const std::wstring path = logSource_ == LogSource::App ? paths::logFile() : paths::coreLogFile();
    std::ifstream in(path.c_str(), std::ios::binary | std::ios::ate);
    if (!in) return;

    // Для экрана нужны последние строки, а не весь многомегабайтный журнал.
    const std::streamoff size = in.tellg();
    const std::streamoff start = std::max<std::streamoff>(0, size - 64 * 1024);
    in.seekg(start);
    std::string line;
    if (start > 0) std::getline(in, line);

    std::vector<std::string> all;
    while (std::getline(in, line)) {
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
    size_t from = all.size() > 200 ? all.size() - 200 : 0;
    for (size_t i = all.size(); i > from; i--) {
        logLines_.push_back(text::wide(all[i - 1]));   // новые сверху
    }
}

void MainWindow::copyLog() {
    std::wstring all;
    for (const std::wstring& line : logLines_) all += line + L"\r\n";
    if (all.empty()) {
        say("Журнал пустой");
        return;
    }
    if (!OpenClipboard(hwnd_)) return;
    size_t bytes = (all.size() + 1) * sizeof(wchar_t);
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
    bool copied = false;
    if (memory != nullptr) {
        void* target = GlobalLock(memory);
        if (target) {
            memcpy(target, all.c_str(), bytes);
            GlobalUnlock(memory);
            if (EmptyClipboard()) copied = SetClipboardData(CF_UNICODETEXT, memory) != nullptr;
        }
        if (!copied) GlobalFree(memory);
    }
    CloseClipboard();
    say(copied ? "Журнал скопирован" : "Не получилось скопировать журнал");
}

// --- поле ввода ---

void MainWindow::openEditor(EditTarget target, int action, const std::wstring& value) {
    editTarget_ = target;
    editAction_ = action;
    editValue_ = value;
    // как в обычном поле: открыли - весь текст выделен, первый же символ его заменит
    editState_.caret = editValue_.size();
    editState_.selFrom = 0;
    editState_.selTo = editValue_.size();
    editState_.scrollX = 0.f;
    editState_.caretOn = true;
    caretSince_ = GetTickCount64();
    updateTimer();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::syncSearch() {
    // поиск применяется прямо по мере набора
    if (editTarget_ == EditTarget::AppSearch) appSearch_ = editValue_;
    else if (editTarget_ == EditTarget::ServerSearch) serverSearch_ = editValue_;
    else return;
    scroll_[(int)tab_] = scrollTarget_[(int)tab_] = 0.f;
}

void MainWindow::deleteSelection() {
    if (editState_.selTo <= editState_.selFrom) return;
    editValue_.erase(editState_.selFrom, editState_.selTo - editState_.selFrom);
    editState_.caret = editState_.selFrom;
    editState_.selFrom = editState_.selTo = editState_.caret;
}

void MainWindow::insertText(const std::wstring& piece) {
    deleteSelection();
    const size_t limit = editTarget_ == EditTarget::Add ? 100000u : 512u;
    if (editValue_.size() + piece.size() > limit) return;
    editValue_.insert(editState_.caret, piece);
    editState_.caret += piece.size();
    editState_.selFrom = editState_.selTo = editState_.caret;
    syncSearch();
}

void MainWindow::moveCaret(int delta, bool select) {
    const size_t before = editState_.caret;
    if (delta < 0) editState_.caret = editState_.caret >= size_t(-delta) ? editState_.caret + delta : 0;
    else editState_.caret = std::min(editValue_.size(), editState_.caret + size_t(delta));

    if (!select) {
        editState_.selFrom = editState_.selTo = editState_.caret;
        return;
    }
    // тянем выделение от того края, который не двигается
    size_t anchor = before == editState_.selFrom ? editState_.selTo : editState_.selFrom;
    if (editState_.selTo <= editState_.selFrom) anchor = before;
    editState_.selFrom = std::min(anchor, editState_.caret);
    editState_.selTo = std::max(anchor, editState_.caret);
}

void MainWindow::copySelection(bool cut) {
    if (editState_.selTo <= editState_.selFrom) return;
    const std::wstring piece = editValue_.substr(editState_.selFrom, editState_.selTo - editState_.selFrom);
    if (OpenClipboard(hwnd_)) {
        const size_t bytes = (piece.size() + 1) * sizeof(wchar_t);
        HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
        bool copied = false;
        if (memory) {
            void* target = GlobalLock(memory);
            if (target) {
                memcpy(target, piece.c_str(), bytes);
                GlobalUnlock(memory);
                if (EmptyClipboard()) copied = SetClipboardData(CF_UNICODETEXT, memory) != nullptr;
            }
            if (!copied) GlobalFree(memory);
        }
        CloseClipboard();
    }
    if (cut) {
        deleteSelection();
        syncSearch();
    }
}

// true если клавишу обработали и дальше ее пускать не надо
bool MainWindow::handleEditKey(WPARAM key) {
    if (editTarget_ == EditTarget::None) return false;
    const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    caretSince_ = GetTickCount64();
    editState_.caretOn = true;

    switch (key) {
    case VK_RETURN: closeEditor(true); return true;
    case VK_ESCAPE: closeEditor(false); return true;
    case VK_LEFT: moveCaret(-1, shift); return true;
    case VK_RIGHT: moveCaret(1, shift); return true;
    case VK_HOME: moveCaret(-(int)editState_.caret, shift); return true;
    case VK_END: moveCaret((int)(editValue_.size() - editState_.caret), shift); return true;
    case VK_BACK:
        if (editState_.selTo > editState_.selFrom) deleteSelection();
        else if (editState_.caret > 0) {
            editValue_.erase(editState_.caret - 1, 1);
            editState_.caret--;
            editState_.selFrom = editState_.selTo = editState_.caret;
        }
        syncSearch();
        return true;
    case VK_DELETE:
        if (editState_.selTo > editState_.selFrom) deleteSelection();
        else if (editState_.caret < editValue_.size()) editValue_.erase(editState_.caret, 1);
        syncSearch();
        return true;
    case 'A':
        if (!ctrl) return false;
        editState_.selFrom = 0;
        editState_.selTo = editValue_.size();
        editState_.caret = editValue_.size();
        return true;
    case 'C':
        if (!ctrl) return false;
        copySelection(false);
        return true;
    case 'X':
        if (!ctrl) return false;
        copySelection(true);
        return true;
    case 'V': {
        if (!ctrl) return false;
        if (!OpenClipboard(hwnd_)) return true;
        std::wstring piece;
        if (HANDLE data = GetClipboardData(CF_UNICODETEXT)) {
            if (const wchar_t* locked = (const wchar_t*)GlobalLock(data)) {
                piece = locked;
                GlobalUnlock(data);
            }
        }
        CloseClipboard();
        // перевод строки в однострочном поле не нужен
        if (editTarget_ != EditTarget::Add) {
            for (wchar_t& c : piece) {
                if (c == L'\r' || c == L'\n' || c == L'\t') c = L' ';
            }
        }
        insertText(piece);
        return true;
    }
    default: return false;
    }
}

void MainWindow::closeEditor(bool commit) {
    if (editTarget_ == EditTarget::None) return;
    const EditTarget target = editTarget_;
    const std::wstring value = editValue_;

    if (target == EditTarget::AppSearch) appSearch_ = value;
    if (target == EditTarget::ServerSearch) serverSearch_ = value;
    if (target == EditTarget::Add) addDraft_ = value;
    if (target == EditTarget::Domain) domainDraft_ = value;

    editTarget_ = EditTarget::None;
    editAction_ = ActNone;
    editValue_.clear();
    editState_ = w::FieldEdit{};
    updateTimer();

    if (commit) {
        const std::string utf8 = text::narrow(value);
        if (target == EditTarget::Add) {
            model_.addFromText(utf8);
            addDraft_.clear();
        } else if (target == EditTarget::Domain && !text::trim(utf8).empty()) {
            model_.addDomain(utf8);
            domainDraft_.clear();
        }
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
}

// --- трей ---

void MainWindow::addTray() {
    if (trayAdded_) return;
    NOTIFYICONDATAW nid = {};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = kTrayId;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = WM_VINYL_TRAY;
    nid.hIcon = LoadIconW(inst_, MAKEINTRESOURCEW(1));
    wcscpy_s(nid.szTip, L"Vinyl — не подключено");
    trayAdded_ = Shell_NotifyIconW(NIM_ADD, &nid) == TRUE;
}

void MainWindow::updateTrayTip() {
    if (!trayAdded_) return;
    NOTIFYICONDATAW nid = {};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = kTrayId;
    nid.uFlags = NIF_TIP;
    std::wstring tip = L"Vinyl — " + statusText(vpn_);
    wcsncpy_s(nid.szTip, tip.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void MainWindow::trayNotify(const std::wstring& title, const std::wstring& text) {
    // Окно на экране — там уже виден и статус, и тост, второй раз дергать человека незачем.
    if (!trayAdded_ || destroying_) return;
    if (IsWindowVisible(hwnd_) && !IsIconic(hwnd_)) return;

    NOTIFYICONDATAW nid = {};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = kTrayId;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = NIIF_NONE;
    wcsncpy_s(nid.szInfoTitle, title.c_str(), _TRUNCATE);
    wcsncpy_s(nid.szInfo, text.c_str(), _TRUNCATE);
    // если уведомления у человека выключены, винда просто ничего не покажет
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void MainWindow::removeTray() {
    if (!trayAdded_) return;
    NOTIFYICONDATAW nid = {};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = kTrayId;
    Shell_NotifyIconW(NIM_DELETE, &nid);
    trayAdded_ = false;
}

void MainWindow::trayMenu() {
    bool on = vpn_ == VpnState::Running || vpn_ == VpnState::Starting;
    Server server;
    bool ready = model_.pickServer(server);

    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, 100, L"Открыть Vinyl");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | ((ready || on) && !vpnBusy_ ? 0 : MF_GRAYED), 101,
                vpnBusy_ ? L"Подождите…" : on ? L"Отключить" : L"Подключить");
    // Сервер можно сменить не открывая окно: это самое частое действие после
    // "подключить", а лезть за ним в список каждый раз утомительно.
    trayServers_.clear();
    HMENU servers = CreatePopupMenu();
    AppendMenuW(servers, MF_STRING | (cached_.selectedId == kAutoServerId ? MF_CHECKED : 0),
                200, L"Автовыбор");
    trayServers_.push_back(kAutoServerId);

    std::vector<size_t> indexes(cached_.servers.size());
    for (size_t i = 0; i < indexes.size(); ++i) indexes[i] = i;
    sortServers(cached_.servers, indexes, ServerSort::Ping, cachedPings_, cached_.favorites);
    for (size_t i : indexes) {
        if (trayServers_.size() > 8) break;
        const Server& item = cached_.servers[i];
        if (!item.unsupported.empty()) continue;
        std::wstring label = text::wide(item.flag.empty() ? item.name : item.flag + " " + item.name);
        auto ping = cachedPings_.find(item.id);
        if (ping != cachedPings_.end() && ping->second > 0) {
            label += L"   " + std::to_wstring(ping->second) + L" мс";
        }
        const UINT flags = MF_STRING | (cached_.selectedId == item.id ? MF_CHECKED : 0);
        AppendMenuW(servers, flags, 200 + (UINT)trayServers_.size(), label.c_str());
        trayServers_.push_back(item.id);
    }
    if (trayServers_.size() > 1) {
        AppendMenuW(servers, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(servers, MF_STRING, 102, L"Весь список…");
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(servers), L"Сервер");
    } else {
        DestroyMenu(servers);
        if (ready) {
            std::wstring name = L"Сервер: " + text::wide(server.name);
            AppendMenuW(menu, MF_STRING, 102, name.c_str());
        }
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, 103, L"Выход");

    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd_);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd_, nullptr);
    DestroyMenu(menu);
}
