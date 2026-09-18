#pragma once

#include <windows.h>

#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "app/AppModel.h"
#include "app/Processes.h"
#include "ui/Actions.h"
#include "ui/Painter.h"
#include "ui/Widgets.h"
#include "ui/views/HomeView.h"
#include "ui/views/RoutesView.h"
#include "ui/views/ServersView.h"
#include "ui/views/SettingsView.h"
#include "vpn/Core.h"
#include "vpn/Stats.h"

enum class Tab { Home = 0, Servers = 1, Routes = 2, Settings = 3 };

// куда сейчас печатает пользователь
enum class EditTarget { None, Add, Domain, AppSearch, ServerSearch };

// Окно: рамка, боковое меню, трей, поле ввода и разбор кликов.
// Сами экраны рисуются отдельными классами из ui/views.
class MainWindow {
public:
    bool create(HINSTANCE inst, bool autoConnect = true);
    void show(int cmdShow);
    HWND hwnd() const { return hwnd_; }

    static LRESULT CALLBACK wndProc(HWND h, UINT msg, WPARAM w, LPARAM l);

private:
    LRESULT onMessage(UINT msg, WPARAM w, LPARAM l);

    void render();
    void drawChrome(D2D1_SIZE_F size);
    void drawSidebar(D2D1_SIZE_F size);
    void drawToast(D2D1_SIZE_F size);
    ViewContext makeContext();

    void onClick(int id);
    void toggleVpn();
    void runVpn(bool connect);
    void applyVpnState();
    void refreshApps();
    void pickApp();
    // продвигает анимации на прошедшее время, true если нужен следующий кадр
    bool animate();
    void updateTimer();
    void updateMotion();
    void pasteFromClipboard();
    void copyLog();
    void reloadLog();
    void setTab(Tab tab);
    void say(const std::string& message);

    // поле ввода рисуем сами, системный EDIT мигал и лез прямоугольником поверх
    void openEditor(EditTarget target, int action, const std::wstring& text);
    void closeEditor(bool commit);
    bool handleEditKey(WPARAM key);
    void insertText(const std::wstring& piece);
    void deleteSelection();
    void moveCaret(int delta, bool select);
    void copySelection(bool cut);
    void syncSearch();

    void addTray();
    void removeTray();
    void trayMenu();
    void updateTrayTip();

    // состояние берем из модели на изменение, а не каждый кадр
    void refreshCache();

    void updateDpi();
    D2D1_RECT_F contentArea(D2D1_SIZE_F size) const;
    float titleBarH() const { return painter_.dp(46.f); }
    float sidebarW() const { return painter_.dp(212.f); }
    float scroll() const { return scroll_[(int)tab_]; }
    void setScroll(float value);

    HWND hwnd_ = nullptr;
    HINSTANCE inst_ = nullptr;
    UINT dpi_ = 96;

    Painter painter_;
    Ui ui_;
    AppModel model_;
    VpnCore core_;
    TrafficStats stats_;

    HomeView homeView_;
    ServersView serversView_;
    RoutesView routesView_;
    SettingsView settingsView_;

    AppState cached_;
    std::map<std::string, int> cachedPings_;
    std::set<std::string> cachedRefreshing_;
    Server cachedServer_;
    bool hasCachedServer_ = false;
    bool cachedPinging_ = false;
    bool cachedAutostart_ = false;

    Tab tab_ = Tab::Home;
    float scroll_[4] = { 0, 0, 0, 0 };
    float scrollTarget_[4] = { 0, 0, 0, 0 };
    float contentHeight_ = 0.f;
    float angle_ = 0.f;
    float glow_ = 0.f;
    float navPosition_ = 0.f;
    float discHover_ = 0.f;
    float tabFade_ = 1.f;     // 0 сразу после смены вкладки, разгорается до 1
    float toastFade_ = 0.f;
    std::wstring toastShown_; // держим текст пока сообщение уезжает
    // время кадра берем счетчиком высокого разрешения: у GetTickCount64 шаг 15 мс,
    // на 165 герцах этого шага хватает только на рывки
    long long qpcFreq_ = 0;
    long long lastFrame_ = 0;
    ULONGLONG lastStatsFrame_ = 0;
    UINT timerInterval_ = 0;
    bool animations_ = true;
    bool destroying_ = false;

    std::thread vpnWorker_;
    bool vpnBusy_ = false;
    Server connectedServer_;

    VpnState vpn_ = VpnState::Stopped;
    std::wstring vpnError_;

    EditTarget editTarget_ = EditTarget::None;
    int editAction_ = ActNone;
    std::wstring editValue_;
    w::FieldEdit editState_;
    ULONGLONG caretSince_ = 0;
    D2D1_RECT_F editRect_ = {};
    std::wstring appSearch_;
    std::wstring serverSearch_;
    std::wstring addDraft_;
    std::wstring domainDraft_;

    std::vector<processes::Item> apps_;
    std::thread appsWorker_;
    std::mutex appsMutex_;
    std::vector<processes::Item> loadedApps_;
    bool appsLoading_ = false;
    std::vector<std::wstring> logLines_;

    mutable std::mutex toastMutex_;
    std::wstring toast_;
    ULONGLONG toastUntil_ = 0;

    bool trayAdded_ = false;
    bool tracking_ = false;
    // где стоял курсор на последней прокрутке: после нее под ним уже другая строка
    POINT wheelCursor_ = { -1, -1 };
};
