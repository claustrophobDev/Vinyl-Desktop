#pragma once

#include <windows.h>

#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "app/AppModel.h"
#include "app/Env.h"
#include "app/Processes.h"
#include "ui/Actions.h"
#include "ui/Painter.h"
#include "ui/TextInput.h"
#include "ui/Tray.h"
#include "ui/Widgets.h"
#include "ui/views/ConnectionsView.h"
#include "ui/views/HomeView.h"
#include "ui/views/RoutesView.h"
#include "ui/views/ServersView.h"
#include "ui/views/SettingsView.h"
#include "vpn/SystemProxy.h"
#include "vpn/Tunnel.h"
#include "vpn/Stats.h"

enum class Tab { Home = 0, Servers = 1, Routes = 2, Connections = 3, Settings = 4 };
inline const int kTabCount = 5;

// чей журнал показываем в настройках
enum class LogSource { Core = 0, App = 1 };

// куда сейчас печатает пользователь
enum class EditTarget { None, Add, Domain, AppSearch, ServerSearch, CustomDns };

// Окно: рамка, боковое меню, трей, поле ввода и разбор кликов.
// Сами экраны рисуются отдельными классами из ui/views.
class MainWindow {
public:
    bool create(HINSTANCE inst, bool autoConnect = true);
    void show(int cmdShow);
    // нас перезапустили с правами специально ради подключения
    void startConnect();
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
    void runVpn(bool connect, bool checked = false);
    void finishPreflight();
    void showDiagnostics();
    void applyVpnState();
    // ядро упало само или машина вернулась из сна: поднимаем туннель обратно
    void scheduleReconnect(unsigned delayMs);
    void cancelReconnect();
    // переводит UI в восстановление при сохранённой WFP-сессии
    void blockTraffic();
    void refreshApps();
    // кого держит группа автовыбора: спрашиваем у ядра и переводим id в имя
    void refreshActiveServer();
    void pickApp();
    void pickNetworkInterface();
    // перенос настроек файлом: диалоги винды, сама работа в модели
    void exportState();
    void importState();
    // продвигает анимации на прошедшее время, true если нужен следующий кадр
    bool animate();
    void updateTimer();
    void updateMotion();
    void pasteFromClipboard();
    void copyLog();
    void reloadLog();
    void setTab(Tab tab);
    void say(const std::string& message);

    // Само поле живет в TextInput, окно только решает, куда девать набранное.
    void openEditor(EditTarget target, int action, const std::wstring& text);
    void closeEditor(bool commit);
    // поиск применяется по мере набора, поэтому текст уезжает в фильтр сразу
    void syncSearch();

    tray::Menu trayMenuModel();
    void onTrayCommand(const tray::Command& command);
    void updateTrayTip();

    // состояние берем из модели на изменение, а не каждый кадр
    void refreshCache();

    void updateDpi();
    D2D1_RECT_F contentArea(D2D1_SIZE_F size) const;
    float titleBarH() const { return painter_.dp(48.f); }
    float sidebarW() const { return painter_.dp(216.f); }
    float scroll() const { return scroll_[(int)tab_]; }
    void setScroll(float value);

    HWND hwnd_ = nullptr;
    HINSTANCE inst_ = nullptr;
    UINT dpi_ = 96;

    Painter painter_;
    Ui ui_;
    AppModel model_;
    Tunnel tunnel_;
    TrafficStats stats_;

    HomeView homeView_;
    ConnectionsView connectionsView_;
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
    std::wstring cachedUpdate_;
    std::wstring cachedWhere_;
    // имя сервера, который группа автовыбора держит прямо сейчас
    std::wstring cachedActive_;
    bool cachedCheckingWhere_ = false;
    std::vector<LiveConnection> cachedConnections_;

    Tab tab_ = Tab::Home;
    float scroll_[kTabCount] = {};
    float scrollTarget_[kTabCount] = {};
    float contentHeight_ = 0.f;
    float angle_ = 0.f;
    float glow_ = 0.f;
    float navPosition_ = 0.f;
    float discHover_ = 0.f;
    float pointerX_ = 0.f, pointerY_ = 0.f;
    float targetPointerX_ = 0.f, targetPointerY_ = 0.f;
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
    bool checkingConnection_ = false;
    Transport checkedTransport_ = Transport::Tunnel;
    std::string checkedInterface_;
    // Рабочий поток заполняет результат отдельно: UI читает его только после join.
    std::vector<env::Check> pendingChecks_;
    std::vector<env::Check> connectionChecks_;
    Server connectedServer_;
    // человек хочет быть подключенным: пока это так, обрыв — повод переподключиться
    bool wantConnected_ = false;
    // туннель уже работал в этом подключении: значит ошибка — это обрыв, а не кривой конфиг
    bool wasRunning_ = false;
    // в правах отказали: на карточке ошибки показываем выход через системный прокси
    bool proxyHint_ = false;
    // между попытками восстановления; фильтры принадлежат Tunnel, а не ядру
    bool blocking_ = false;
    int reconnectTry_ = 0;
    bool reconnectPending_ = false;

    VpnState vpn_ = VpnState::Stopped;
    std::wstring vpnError_;

    TextInput input_;
    EditTarget editTarget_ = EditTarget::None;
    int editAction_ = ActNone;
    D2D1_RECT_F editRect_ = {};
    std::wstring appSearch_;
    std::wstring serverSearch_;
    std::wstring addDraft_;
    std::wstring domainDraft_;
    std::wstring dnsDraft_;

    std::vector<processes::Item> apps_;
    std::thread appsWorker_;
    std::mutex appsMutex_;
    std::vector<processes::Item> loadedApps_;
    bool appsLoading_ = false;
    std::vector<std::wstring> logLines_;
    LogSource logSource_ = LogSource::Core;

    mutable std::mutex toastMutex_;
    std::wstring toast_;
    ULONGLONG toastUntil_ = 0;

    tray::Icon tray_;
    bool tracking_ = false;
    // где стоял курсор на последней прокрутке: после нее под ним уже другая строка
    POINT wheelCursor_ = { -1, -1 };
};
