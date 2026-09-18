#include "ui/MainWindow.h"
#include "ui/Theme.h"

#include "app/Autostart.h"
#include "app/Log.h"
#include "app/Paths.h"
#include "core/Text.h"
#include "ui/Format.h"

#include <windowsx.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>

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
static const UINT WM_TASKBAR_CREATED = RegisterWindowMessageW(L"TaskbarCreated");
static const UINT kTrayId = 1;
static const UINT kTickTimer = 1;
static const int kEditId = 4100;

struct NavItem { const wchar_t* title; const wchar_t* icon; };
static const NavItem kNav[4] = {
    { L"Главная",   glyph::play },
    { L"Серверы",   glyph::list },
    { L"Маршруты",  glyph::routes },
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
                            CW_USEDEFAULT, CW_USEDEFAULT, 1120, 760,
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

    // одно поле ввода на все экраны, просто переставляем его куда надо
    edit_ = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL | ES_LEFT,
                            0, 0, 10, 10, hwnd_, (HMENU)(INT_PTR)kEditId, inst, nullptr);
    if (edit_) {
        SetWindowSubclass(edit_, &MainWindow::editProc, 1, (DWORD_PTR)this);
    }

    model_.load();
    refreshCache();
    HWND target = hwnd_;
    model_.onChanged([target] { PostMessageW(target, WM_VINYL_MODEL, 0, 0); });
    model_.onMessage([this, target](const std::string& message) {
        say(message);
        PostMessageW(target, WM_VINYL_MODEL, 0, 0);
    });
    core_.onState([target](VpnState, const std::string&) { PostMessageW(target, WM_VINYL_STATE, 0, 0); });

    applog::line("загружено серверов: " + std::to_string(model_.state().servers.size()));

    updateMotion();
    addTray();

    AppState state = model_.state();
    if (autoConnect && state.settings.autoConnect && !state.servers.empty()) toggleVpn();
    return true;
}

void MainWindow::show(int cmdShow) {
    ShowWindow(hwnd_, cmdShow);
    UpdateWindow(hwnd_);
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
    // это лазит в реестр, каждый кадр туда ходить незачем
    cachedAutostart_ = autostart::enabled();
}

ViewContext MainWindow::makeContext() {
    return ViewContext{
        painter_, ui_,
        cached_, cachedPings_, cachedRefreshing_, apps_, logLines_, vpnError_, appSearch_, serverSearch_, stats_,
        (vpn_ == VpnState::Running || vpn_ == VpnState::Stopping) && !connectedServer_.id.empty() ?
            &connectedServer_ : hasCachedServer_ ? &cachedServer_ : nullptr,
        &editRect_,
        vpn_,
        cachedPinging_,
        model_.needReconnect(),
        cachedAutostart_,
        editTarget_ == EditTarget::Add,
        editTarget_ == EditTarget::Domain,
        scroll(), angle_, glow_, discHover_, appsLoading_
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

// ловим enter и escape, обычный edit их не отдает
LRESULT CALLBACK MainWindow::editProc(HWND h, UINT msg, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR data) {
    MainWindow* self = reinterpret_cast<MainWindow*>(data);
    if (msg == WM_CHAR && (w == VK_RETURN || w == VK_ESCAPE)) return 0;
    if (msg == WM_KEYDOWN && self != nullptr) {
        if (w == VK_RETURN) {
            self->closeEditor(true);
            return 0;
        }
        if (w == VK_ESCAPE) {
            self->closeEditor(false);
            return 0;
        }
    }
    return DefSubclassProc(h, msg, w, l);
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
            if (id == ActMinimize || id == ActCloseWindow) return HTCLIENT;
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
        mm->ptMinTrackSize.x = (LONG)painter_.dp(940);
        mm->ptMinTrackSize.y = (LONG)painter_.dp(660);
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
        if (w != kTickTimer) return 0;
        const ULONGLONG now = GetTickCount64();
        bool needRedraw = false;
        if (tab_ == Tab::Home && vpn_ == VpnState::Running && now - lastStatsFrame_ >= 1000) {
            lastStatsFrame_ = now;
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
        if (!tracking_) {
            TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hwnd_, 0 };
            TrackMouseEvent(&tme);
            tracking_ = true;
        }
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
        tracking_ = false;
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
        setScroll(scrollTarget_[(int)tab_] - delta * painter_.dp(0.6f));
        updateTimer();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    }

    case WM_LBUTTONDOWN: {
        int id = ui_.hitTest((float)GET_X_LPARAM(l), (float)GET_Y_LPARAM(l));
        ui_.pressed = id;
        SetCapture(hwnd_);
        if (editTarget_ != EditTarget::None && id != ActAddField && id != ActDomainField &&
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

    case WM_KEYDOWN:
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

    case WM_CTLCOLOREDIT: {
        HDC dc = (HDC)w;
        SetTextColor(dc, RGB(244, 242, 250));
        SetBkColor(dc, RGB(7, 6, 11));
        static HBRUSH back = CreateSolidBrush(RGB(7, 6, 11));
        return (LRESULT)back;
    }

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
        if (LOWORD(w) == kEditId && HIWORD(w) == EN_CHANGE) {
            if (editTarget_ == EditTarget::AppSearch) appSearch_ = editorText();
            else if (editTarget_ == EditTarget::ServerSearch) serverSearch_ = editorText();
            else return 0;
            scroll_[(int)tab_] = scrollTarget_[(int)tab_] = 0.f;
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        }
        switch (LOWORD(w)) {
        case 100: ShowWindow(hwnd_, IsIconic(hwnd_) ? SW_RESTORE : SW_SHOW); SetForegroundWindow(hwnd_); break;
        case 101: toggleVpn(); break;
        case 102: setTab(Tab::Servers); ShowWindow(hwnd_, SW_SHOW); SetForegroundWindow(hwnd_); break;
        case 103: DestroyWindow(hwnd_); break;
        }
        return 0;
    }

    case WM_CLOSE:
        ShowWindow(hwnd_, SW_HIDE);  // закрытие прячет в трей, выход через меню трея
        return 0;

    case WM_DESTROY:
        destroying_ = true;
        // сначала фоновые задачи: они дергают окно, и доработать после его смерти им нельзя
        if (vpnWorker_.joinable()) vpnWorker_.join();
        if (appsWorker_.joinable()) appsWorker_.join();
        model_.stop();
        stats_.stop();
        core_.stop();
        KillTimer(hwnd_, kTickTimer);
        removeTray();
        painter_.discard();
        if (editFont_) { DeleteObject(editFont_); editFont_ = nullptr; }
        PostQuitMessage(0);
        return 0;
    }

    return DefWindowProcW(hwnd_, msg, w, l);
}

// --- отрисовка ---

D2D1_RECT_F MainWindow::contentArea(D2D1_SIZE_F size) const {
    return D2D1::RectF(sidebarW() + painter_.dp(28.f), titleBarH() + painter_.dp(14.f),
                       size.width - painter_.dp(28.f), size.height - painter_.dp(18.f));
}

void MainWindow::setScroll(float value) {
    D2D1_RECT_F area = contentArea(painter_.size());
    float view = area.bottom - area.top - painter_.dp(tab_ == Tab::Servers ? 122.f : 62.f);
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
    bool moving = false;

    if (animations_ && tab_ == Tab::Home && (running || starting)) {
        angle_ = std::fmod(angle_ + dt * (starting ? 250.f : 69.f), 360.f);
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
    approach(scroll_[(int)tab_], scrollTarget_[(int)tab_], 22.f, 0.25f);
    approach(tabFade_, 1.f, 16.f, 0.004f);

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
        if (tab_ == Tab::Home && vpn_ == VpnState::Running) interval = 1000;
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

    // мягкое свечение по углам, как на телефоне
    painter_.glow(D2D1::Point2F(size.width * 0.45f, 0), size.width * 0.55f, theme::accentDeep, 0.13f);
    painter_.glow(D2D1::Point2F(size.width, size.height), size.width * 0.5f, theme::accent, 0.07f);

    drawSidebar(size);

    D2D1_RECT_F area = contentArea(size);
    // при смене вкладки содержимое всплывает снизу и проявляется, иначе оно подменяется рывком
    const bool switching = tabFade_ < 0.999f;
    if (switching) {
        const float lift = (1.f - tabFade_) * painter_.dp(18.f);
        area.top += lift;
        area.bottom += lift;
        painter_.pushOpacity(tabFade_);
    }
    ViewContext context = makeContext();
    switch (tab_) {
    case Tab::Home:     contentHeight_ = homeView_.draw(context, area); break;
    case Tab::Servers:  contentHeight_ = serversView_.draw(context, area); break;
    case Tab::Routes:   contentHeight_ = routesView_.draw(context, area); break;
    case Tab::Settings: contentHeight_ = settingsView_.draw(context, area); break;
    }
    if (switching) painter_.popOpacity();

    const float oldScroll = scroll();
    setScroll(scrollTarget_[(int)tab_]);
    // Удаление последней строки не должно оставлять экран за концом списка.
    float viewport = area.bottom - area.top - painter_.dp(tab_ == Tab::Servers ? 122.f : 62.f);
    scroll_[(int)tab_] = std::clamp(scroll(), 0.f, std::max(0.f, contentHeight_ - viewport));
    if (scroll() != oldScroll) InvalidateRect(hwnd_, nullptr, FALSE);
    layoutEditor();

    drawChrome(size);
    drawToast(size);

    if (!painter_.end()) {
        painter_.discard();
        painter_.create(hwnd_, dpi_);
        InvalidateRect(hwnd_, nullptr, FALSE);
    } else if (moving && IsWindowVisible(hwnd_)) {
        // Пока что-то движется, сразу просим следующий кадр. EndDraw ждет развертку,
        // так что цикл сам держит частоту монитора и не крутится вхолостую.
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
    updateTimer();
}

void MainWindow::drawChrome(D2D1_SIZE_F size) {
    float bar = titleBarH();
    float w = painter_.dp(46.f);

    for (int i = 0; i < 2; i++) {
        bool isClose = (i == 0);
        float right = size.width - (isClose ? 0.f : w);
        D2D1_RECT_F r = D2D1::RectF(right - w, 0, right, bar);
        int id = isClose ? ActCloseWindow : ActMinimize;

        if (ui_.hot == id) {
            painter_.rect(r, isClose ? D2D1::ColorF(0xE81123, 0.9f) : theme::hover());
        }
        painter_.text(isClose ? glyph::close : glyph::minimize, Font::Icon, r,
                      theme::text, Align::Center, VAlign::Middle);
        ui_.zone(r, id);
    }
}

void MainWindow::drawSidebar(D2D1_SIZE_F size) {
    float width = sidebarW();
    painter_.rect(D2D1::RectF(0, 0, width, size.height), D2D1::ColorF(0x0B0A11));
    painter_.line(D2D1::Point2F(width, 0), D2D1::Point2F(width, size.height), theme::stroke());

    // логотип
    float markSize = painter_.dp(17.f);
    D2D1_POINT_2F mark = D2D1::Point2F(painter_.dp(28.f), painter_.dp(24.f));
    painter_.circleGradient(mark, markSize, theme::accentBright, theme::accentDeep);
    painter_.circle(mark, markSize * 0.28f, D2D1::ColorF(0x0B0A11));
    painter_.text(L"V I N Y L", Font::TitleMedium,
                  D2D1::RectF(painter_.dp(54.f), 0, width, painter_.dp(48.f)),
                  theme::text, Align::Left, VAlign::Middle);

    // пункты меню
    float top = painter_.dp(72.f);
    D2D1_RECT_F selection = D2D1::RectF(painter_.dp(12.f), top + navPosition_ * painter_.dp(48.f),
        width - painter_.dp(12.f), top + navPosition_ * painter_.dp(48.f) + painter_.dp(42.f));
    painter_.round(selection, painter_.dp(13.f), theme::accentSoft());
    painter_.roundBorder(selection, painter_.dp(13.f), w::alpha(theme::accent, 0.23f));
    for (int i = 0; i < 4; i++) {
        D2D1_RECT_F r = D2D1::RectF(painter_.dp(12.f), top + i * painter_.dp(48.f),
                                    width - painter_.dp(12.f), top + i * painter_.dp(48.f) + painter_.dp(42.f));
        int id = ActNavBase + i;
        bool selected = (int)tab_ == i;

        if (!selected && ui_.hot == id) {
            painter_.round(r, painter_.dp(14.f), theme::hover());
        }
        painter_.text(kNav[i].icon, Font::Icon,
                      D2D1::RectF(r.left + painter_.dp(14.f), r.top, r.left + painter_.dp(42.f), r.bottom),
                      selected ? theme::accentBright : theme::textMuted, Align::Left, VAlign::Middle);
        painter_.text(kNav[i].title, Font::TitleMedium,
                      D2D1::RectF(r.left + painter_.dp(46.f), r.top, r.right, r.bottom),
                      selected ? theme::text : theme::textSecond, Align::Left, VAlign::Middle);
        ui_.zone(r, id);
    }

    // состояние внизу
    D2D1_COLOR_F dot = theme::textMuted;
    if (vpn_ == VpnState::Running) dot = theme::success;
    else if (vpn_ == VpnState::Starting) dot = theme::warning;
    else if (vpn_ == VpnState::Error) dot = theme::danger;

    float bottom = size.height - painter_.dp(58.f);
    painter_.circle(D2D1::Point2F(painter_.dp(26.f), bottom + painter_.dp(9.f)), painter_.dp(4.f), dot);
    painter_.text(statusText(vpn_), Font::LabelMedium,
                  D2D1::RectF(painter_.dp(38.f), bottom, width, bottom + painter_.dp(18.f)),
                  dot, Align::Left, VAlign::Middle);
    painter_.text(L"claustrophobDev", Font::LabelMedium,
                  D2D1::RectF(painter_.dp(26.f), size.height - painter_.dp(32.f), width, size.height - painter_.dp(12.f)),
                  theme::textMuted, Align::Left, VAlign::Middle);
}

void MainWindow::drawToast(D2D1_SIZE_F size) {
    if (toastFade_ <= 0.004f || toastShown_.empty()) return;
    const float fade = std::clamp(toastFade_, 0.f, 1.f);

    float width = std::min(painter_.measure(toastShown_, Font::BodyLarge, size.width).width + painter_.dp(40.f),
                           size.width - sidebarW() - painter_.dp(32.f));
    float height = painter_.dp(44.f);
    // держим сообщение сверху по центру: внизу на главной лежит карточка сервера и они налезают
    float cx = sidebarW() + (size.width - sidebarW()) / 2.f;
    // пока проявляется, сообщение съезжает сверху
    float top = titleBarH() + painter_.dp(12.f) - (1.f - fade) * painter_.dp(14.f);
    D2D1_RECT_F r = D2D1::RectF(cx - width / 2, top, cx + width / 2, top + height);

    auto faded = [fade](D2D1_COLOR_F color) {
        return D2D1::ColorF(color.r, color.g, color.b, color.a * fade);
    };
    painter_.round(r, height / 2, faded(theme::surfaceHigh));
    painter_.roundBorder(r, height / 2, faded(theme::strokeStrong()));
    painter_.text(toastShown_, Font::BodyLarge, r, faded(theme::text), Align::Center, VAlign::Middle);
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
    if (connect) {
        connectedServer_ = server;
        model_.setNeedReconnect(false);
    }
    vpnBusy_ = true;
    vpn_ = connect ? VpnState::Starting : VpnState::Stopping;
    vpnError_.clear();
    updateTrayTip();
    updateTimer();
    InvalidateRect(hwnd_, nullptr, FALSE);
    vpnWorker_ = std::thread([this, connect, server, routing = state.routing, settings = state.settings] {
        stats_.stop();
        core_.stop();
        if (connect) core_.start(server, routing, settings);
        PostMessageW(hwnd_, WM_VINYL_VPN_DONE, 0, 0);
    });
}

void MainWindow::applyVpnState() {
    VpnState before = vpn_;
    VpnState state = core_.state();
    if (vpnBusy_ && (state == VpnState::Stopped || state == VpnState::Stopping)) return;
    vpn_ = state;
    vpnError_ = text::wide(core_.message());

    if (vpn_ == VpnState::Running && before != VpnState::Running) {
        stats_.start();
    }
    if (vpn_ != VpnState::Running && !vpnBusy_) stats_.stop();

    updateTrayTip();
    updateTimer();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

// --- действия ---

void MainWindow::setTab(Tab tab) {
    if (tab_ == tab) return;
    closeEditor(false);
    tab_ = tab;
    tabFade_ = 0.f;
    ui_.zones.clear();
    ui_.hot = ActNone;
    ui_.pressed = ActNone;
    if (tab == Tab::Routes) refreshApps();
    if (tab == Tab::Settings) reloadLog();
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

    if (id >= ActNavBase && id < ActNavBase + 4) {
        setTab((Tab)(id - ActNavBase));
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
    default: break;
    }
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
    std::ifstream in(paths::coreLogFile().c_str(), std::ios::binary | std::ios::ate);
    if (!in) return;

    // Для экрана нужны последние строки, а не весь многомегабайтный журнал.
    const std::streamoff size = in.tellg();
    const std::streamoff start = std::max<std::streamoff>(0, size - 64 * 1024);
    in.seekg(start);
    std::string line;
    if (start > 0) std::getline(in, line);

    std::vector<std::string> all;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) all.push_back(line);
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

void MainWindow::openEditor(EditTarget target, int action, const wchar_t* value) {
    if (!edit_) return;
    auto zone = std::find_if(ui_.zones.begin(), ui_.zones.end(),
                             [action](const Zone& item) { return item.id == action; });
    if (zone == ui_.zones.end()) return;
    editTarget_ = target;
    editRect_ = zone->rect;

    if (editFont_) DeleteObject(editFont_);
    editFont_ = CreateFontW((int)-painter_.dp(15.f), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                            CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    SendMessageW(edit_, WM_SETFONT, (WPARAM)editFont_, TRUE);
    SendMessageW(edit_, EM_SETLIMITTEXT, target == EditTarget::Add ? 1024 * 1024 : 512, 0);
    SetWindowTextW(edit_, value);

    layoutEditor();
    ShowWindow(edit_, SW_SHOW);
    SetFocus(edit_);
    SendMessageW(edit_, EM_SETSEL, 0, -1);
}

void MainWindow::layoutEditor() {
    if (!edit_ || editTarget_ == EditTarget::None) return;
    int action = editTarget_ == EditTarget::Add ? ActAddField : editTarget_ == EditTarget::Domain ? ActDomainField :
                 editTarget_ == EditTarget::AppSearch ? ActAppSearch : ActServerSearch;
    auto zone = std::find_if(ui_.zones.begin(), ui_.zones.end(),
                             [action](const Zone& item) { return item.id == action; });
    if (zone == ui_.zones.end()) { ShowWindow(edit_, SW_HIDE); return; }
    editRect_ = zone->rect;
    int pad = (int)painter_.dp(14.f);
    int height = (int)painter_.dp(22.f);
    int top = (int)((editRect_.top + editRect_.bottom) / 2.f) - height / 2;
    RECT current;
    GetWindowRect(edit_, &current);
    MapWindowPoints(nullptr, hwnd_, reinterpret_cast<POINT*>(&current), 2);
    const int left = (int)editRect_.left + pad;
    const int width = (int)(editRect_.right - editRect_.left) - pad * 2;
    if (current.left != left || current.top != top || current.right - current.left != width || current.bottom - current.top != height) {
        MoveWindow(edit_, left, top, width, height, TRUE);
    }
    if (!IsWindowVisible(edit_)) ShowWindow(edit_, SW_SHOW);
}

std::wstring MainWindow::editorText() const {
    if (!edit_) return std::wstring();
    int length = GetWindowTextLengthW(edit_);
    if (length <= 0) return std::wstring();
    std::wstring value((size_t)length + 1, L'\0');
    GetWindowTextW(edit_, value.data(), length + 1);
    value.resize((size_t)length);
    return value;
}

void MainWindow::closeEditor(bool commit) {
    if (editTarget_ == EditTarget::None) return;
    EditTarget target = editTarget_;
    std::wstring value = editorText();

    if (target == EditTarget::AppSearch) appSearch_ = value;
    if (target == EditTarget::ServerSearch) serverSearch_ = value;
    if (target == EditTarget::Add) addDraft_ = value;
    if (target == EditTarget::Domain) domainDraft_ = value;

    editTarget_ = EditTarget::None;
    ShowWindow(edit_, SW_HIDE);
    SetFocus(hwnd_);

    if (!commit) {
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    std::string utf8 = text::narrow(value);
    if (target == EditTarget::Add) {
        model_.addFromText(utf8);
    } else if (target == EditTarget::Domain && !text::trim(utf8).empty()) {
        model_.addDomain(utf8);
        domainDraft_.clear();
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
    if (ready) {
        std::wstring name = L"Сервер: " + text::wide(server.name);
        AppendMenuW(menu, MF_STRING, 102, name.c_str());
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, 103, L"Выход");

    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd_);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd_, nullptr);
    DestroyMenu(menu);
}
