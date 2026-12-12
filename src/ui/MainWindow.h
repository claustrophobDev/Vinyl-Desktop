#pragma once

#include <windows.h>

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <atomic>
#include <future>
#include <thread>
#include <vector>

#include "app/AppModel.h"
#include "app/ConnectionController.h"
#include "app/Env.h"
#include "app/NetWatch.h"
#include "app/Processes.h"
#include "app/ProgramSession.h"
#include "app/Wifi.h"
#include "data/FeatureSettings.h"
#include "ui/Actions.h"
#include "ui/CommandPalette.h"
#include "ui/Pace.h"
#include "ui/Painter.h"
#include "ui/TextInput.h"
#include "ui/Theme.h"
#include "ui/Tray.h"
#include "ui/Atmosphere.h"
#include "ui/DesktopShell.h"
#include "ui/Widgets.h"
#include "ui/views/ConnectionsView.h"
#include "ui/views/DiagnosticsView.h"
#include "ui/views/HomeView.h"
#include "ui/views/RoutesView.h"
#include "ui/views/ServersView.h"
#include "ui/views/SettingsView.h"
#include "ui/views/SupportView.h"
#include "ui/views/ToolsView.h"
#include "vpn/SystemProxy.h"

// чей журнал показываем в настройках
enum class LogSource { Core = 0, App = 1 };

// куда сейчас печатает пользователь
enum class EditTarget { None, Add, Domain, AppSearch, ServerSearch, CustomDns, RenameSubscription };

// Окно: рамка, боковое меню, трей, поле ввода и разбор кликов.
// Сами экраны рисуются отдельными классами из ui/views.
class MainWindow {
public:
    bool create(HINSTANCE inst, bool autoConnect, bool wifiAutoconnect);
    void show(int cmdShow);
    // нас перезапустили с правами специально ради подключения
    void startConnect();
    void startRunOnce(std::wstring path);
    // Ссылка vinyl:// из браузера: первый запуск передаёт её сюда сам, второй —
    // через WM_COPYDATA. Добавляем только после подтверждения человеком.
    void handleLink(const std::wstring& link);
    // метка WM_COPYDATA, чтобы чужие сообщения не принять за ссылку
    static const ULONG_PTR kLinkMessage = 0x564E4C31;
    HWND hwnd() const { return hwnd_; }

    // Кадры анимации рисует главный цикл программы, а не WM_PAINT: окно ждёт развёртку
    // не на своём потоке, и мышь, перетаскивание и диалоги кадров не ждут.
    // Пока кадр не нужен — пусто; иначе главный цикл ждёт этот объект вместе с вводом
    // и, дождавшись, зовёт frameReady().
    HANDLE frameWaitable() const;
    void frameReady();

    static LRESULT CALLBACK wndProc(HWND h, UINT msg, WPARAM w, LPARAM l);

private:
    LRESULT onMessage(UINT msg, WPARAM w, LPARAM l);

    void paint();
    void render();
    void drawChrome(D2D1_SIZE_F size);
    void drawFull(D2D1_SIZE_F size);
    void drawMiniPlayer(D2D1_SIZE_F size);
    void drawSidebar(D2D1_SIZE_F size);
    void drawToast(D2D1_SIZE_F size);
    void drawDialog(D2D1_SIZE_F size);
    // Плашка "применить" на любом экране: раньше она была только на главной,
    // и с экрана маршрутов человек не видел, что правила ещё не действуют.
    void drawApplyPill(D2D1_RECT_F area);
    ViewContext makeContext();

    void onClick(int id);
    // Подключением занимается ConnectionController, окно только показывает его состояние.
    void onConnectionChanged(const connection::Snapshot& snapshot);
    void showDiagnostics();
    void copyReport();
    void startDiagnostics(bool extended);
    void updateDiagnostics();
    void recordDiagnosticEvent(const std::wstring& message);
    bool vpnResultStale() const;
    void showPreflight();
    void setMini(bool enabled);
    void pickMiniServer();
    void showRunOnce();
    void updateRunOnce();
    void finishRunOnce(bool keepVpn, const std::string& message);
    void openTool(ToolPage page);
    bool saveFeatures(const FeatureSettings& settings);
    void toggleStream();
    void updateWifi(bool autoconnect);
    void finishWifi();
    void toggleCommand();
    void closeCommand();
    void executeCommand(int index);
    void refreshConnections();
    void refreshApps();
    // кого держит группа автовыбора: спрашиваем у ядра и переводим id в имя
    void refreshActiveServer();
    void pickApp();
    void pickNetworkInterface();
    void pickRelayServer();
    // перенос настроек файлом: диалоги винды, сама работа в модели
    void exportState();
    void importState();
    // продвигает анимации на прошедшее время, true если нужен следующий кадр
    bool animate();
    void updateTimer();
    // крутится ли пластинка и видно ли окно, чтобы решить, как часто её рисовать
    bool discMoving() const;
    bool ambientWanted() const;
    // движется ли сейчас фон темы: снег, сияние, огни гирлянды
    bool sceneLive() const;
    pace::Window windowState() const;
    // частота монитора под окном, Гц
    double refreshHz();
    void updateMotion();
    void pasteFromClipboard();
    // Окно получило фокус, а в буфере ключ или подписка, которых у нас нет: предлагаем
    // добавить одной кнопкой. Буфер читаем только здесь и только на этой машине.
    void offerClipboard();
    DWORD clipboardSeen_ = 0;
    std::string clipboardOffer_;
    void copyLog();
    void reloadLog();
    bool finishLog();
    void postModelRefresh();
    void setTab(Tab tab);
    // из любого потока: короткое сообщение без действий
    void say(const std::string& message);
    // из оконного потока: сообщение с кнопкой, например "Вернуть" после удаления
    void notice(const std::wstring& text, int action, const std::wstring& actionLabel, unsigned ms);

    // Диалог внутри окна. Системный MessageBox выпадал из оформления и не
    // переносил длинные объяснения.
    struct Dialog {
        std::wstring title;
        std::wstring body;
        std::wstring primary;
        std::wstring secondary;
        std::function<void()> onPrimary;
        std::function<void()> onSecondary;
        // QR-код над текстом: ключ или подписка для телефона
        std::vector<uint8_t> qr;
        int qrSize = 0;
    };
    // показать ключ или подписку QR-кодом, чтобы перенести на телефон камерой
    void showQr(const std::wstring& title, const std::string& payload, const std::wstring& hint);
    void ask(Dialog dialog);
    void closeDialog(bool primary);

    void chooseServer(const std::string& id, bool confirmed = false);
    // Меню по правой кнопке и по "⋯": всё, что раньше нельзя было сделать вовсе —
    // переименовать подписку, скопировать ключ, проверить один сервер.
    void subscriptionMenu(size_t index);
    void serverMenu(size_t index);
    void openLink(const std::string& url);
    // положение окна живёт в data\window.ini, рядом с остальными настройками
    void restorePlacement();
    void savePlacement();

    // Само поле живет в TextInput, окно только решает, куда девать набранное.
    void openEditor(EditTarget target, int action, const std::wstring& text);
    void closeEditor(bool commit);
    // поиск применяется по мере набора, поэтому текст уезжает в фильтр сразу
    void syncSearch();

    tray::Menu trayMenuModel();
    void onTrayCommand(const tray::Command& command);
    void updateTrayTip();
    // Раз в пару секунд, пока подключены: проходит ли трафик через сервер.
    // Работает и со свёрнутым окном — иначе о мёртвом сервере узнали бы последними.
    void checkHealth();
    // Подписка кончается или трафика почти не осталось: говорим заранее, один раз за запуск.
    void warnSubscriptions();
    std::set<std::string> warned_;

    // Обновление: показать что нового и скачать, а когда готово — перезапуститься.
    void offerUpdate();
    void installUpdate();
    // новая версия замечена или скачана: сказать один раз
    void noticeUpdate();
    std::wstring notifiedUpdate_;
    bool askedStaged_ = false;
    int cachedUpdateProgress_ = -1;
    bool cachedUpdateReady_ = false;

    // состояние берем из модели на изменение, а не каждый кадр
    void refreshCache();
    void applyTheme();

    void updateDpi();
    D2D1_RECT_F contentArea(D2D1_SIZE_F size) const;
    float titleBarH() const { return desktop::titleHeight(painter_); }
    // В узком окне меню сворачивается до иконок: так экран остаётся читаемым
    // на ноутбуке 1920x1080 со 150% масштаба.
    float sidebarW() const { return desktop::sidebarWidth(painter_, painter_.size().width); }
    float scroll() const { return scroll_[(int)tab_]; }
    void setScroll(float value);

    HWND hwnd_ = nullptr;
    HINSTANCE inst_ = nullptr;
    UINT dpi_ = 96;

    Painter painter_;
    Ui ui_;
    AppModel model_;

    HomeView homeView_;
    ConnectionsView connectionsView_;
    DiagnosticsView diagnosticsView_;
    ServersView serversView_;
    RoutesView routesView_;
    SettingsView settingsView_;

    AppState cached_;
    std::map<std::string, int> cachedPings_;
    std::set<std::string> cachedRefreshing_;
    std::map<std::string, std::string> cachedRefreshErrors_;
    std::map<std::string, ProfileView> cachedProfiles_;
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
    AppState streamState_;
    Server streamServer_;
    FeatureSettings features_;
    ToolPage toolPage_ = ToolPage::Wifi;
    CommandPalette command_;
    wifi::Network network_;
    wifi::Arrival wifiArrival_;
    bool wifiAutoconnect_ = true;

    diagnostics::Report diagnosticReport_;
    std::vector<DiagnosticEvent> diagnosticEvents_;
    VpnState diagnosticVpnState_ = VpnState::Stopped;
    unsigned vpnRevision_ = 0;
    unsigned scannedVpnRevision_ = 0;
    ULONGLONG lastDropAt_ = 0;
    bool preflightVisible_ = false;

    Tab tab_ = Tab::Home;
    float scroll_[kTabCount] = {};
    float scrollTarget_[kTabCount] = {};
    float contentHeight_ = 0.f;
    float angle_ = 0.f;
    // тонарм проигрывателя и фоновый свет окна в цвете состояния, плавно
    // живой фон активной темы; у темы без атмосферы — пусто
    std::unique_ptr<atmosphere::Scene> atmosphere_;
    HMONITOR refreshMonitor_ = nullptr;
    double refreshHz_ = 0.0;
    // анимации нужен следующий кадр; его нарисует главный цикл, когда swap chain отпустит место
    bool frameWanted_ = false;
    std::atomic_bool modelRefreshPosted_{false};
    // сколько обработчиков окна сейчас на стеке: больше одного — мы внутри модального цикла
    int dispatchDepth_ = 0;
    // окно тащат или тянут за край; resized_ — с прошлого кадра сменился размер
    bool sizeMoving_ = false;
    bool resized_ = false;    D2D1_COLOR_F ambientTarget() const;
    float pointerX_ = 0.f;
    float targetPointerX_ = 0.f;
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

    TextInput input_;
    EditTarget editTarget_ = EditTarget::None;
    int editAction_ = ActNone;
    D2D1_RECT_F editRect_ = {};
    std::wstring appSearch_;
    std::wstring serverSearch_;
    std::wstring addDraft_;
    std::wstring domainDraft_;
    std::wstring dnsDraft_;
    std::string renameSubId_;

    std::vector<processes::Item> apps_;
    std::thread appsWorker_;
    std::mutex appsMutex_;
    std::vector<processes::Item> loadedApps_;
    bool appsLoading_ = false;
    std::vector<std::wstring> logLines_;
    LogSource logSource_ = LogSource::Core;
    LogSource logReadingSource_ = LogSource::Core;
    std::future<std::vector<std::wstring>> logRead_;
    std::future<wifi::Network> wifiRead_;
    bool wifiAutoCheck_ = false;
    bool wifiReadForAdd_ = false;
    std::string wifiAddSsid_;
    float logScroll_ = 0.f;
    ULONGLONG logReadAt_ = 0;

    mutable std::mutex toastMutex_;
    std::wstring toast_;
    ULONGLONG toastUntil_ = 0;
    int toastAction_ = ActNone;
    std::wstring toastActionLabel_;
    // что сейчас нарисовано: держим, пока сообщение уезжает
    int toastShownAction_ = ActNone;
    std::wstring toastShownLabel_;

    bool lastUnreachable_ = false;
    // были ли на запасном сервере при прошлой проверке (страховка)
    bool lastOnBackup_ = false;
    int lastLatency_ = 0;
    // Прежде чем объявить сервер мёртвым, один раз перезапускаем ядро сами:
    // после смены сети туннель бывает жив только формально.
    ULONGLONG lastSelfHeal_ = 0;
    NetWatch netWatch_;

    // Клавиатура: Tab ходит по тому, что нарисовано и нажимается, Enter и пробел жмут.
    // Рамка видна только после Tab — мышью работают без неё.
    void moveFocus(bool back);
    void drawFocus();
    int focus_ = ActNone;
    bool focusVisible_ = false;

    Dialog dialog_;
    SupportView support_;
    bool dialogOpen_ = false;
    float dialogFade_ = 0.f;
    bool startMaximized_ = false;
    bool mini_ = false;
    bool miniPinned_ = false;
    WINDOWPLACEMENT normalPlacement_ = {sizeof(WINDOWPLACEMENT)};
    RECT miniPlacement_{};

    enum class RunPhase { Idle, Waiting, Running, Finishing };
    RunPhase runPhase_ = RunPhase::Idle;
    std::wstring runPath_;
    std::wstring runName_;
    bool runOwnsVpn_ = false;
    ULONGLONG runDeadline_ = 0;
    std::optional<unsigned> runProbeRevision_;
    unsigned runProbeSequence_ = 0;
    ProgramSession program_;

    tray::Icon tray_;
    bool tracking_ = false;
    // где стоял курсор на последней прокрутке: после нее под ним уже другая строка
    POINT wheelCursor_ = { -1, -1 };

    // Диагностика дожидается своего потока до уничтожения статистики контроллера.
    ConnectionController controller_{ model_ };
    diagnostics::Scan diagnosticsScan_;
};
