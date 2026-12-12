#pragma once

// что можно нажать. списки идут диапазонами: id = база + номер строки
enum Action {
    ActNone = -1,
    ActMinimize = 1,
    ActMaximize,
    ActCloseWindow,
    ActConnect,
    ActNavBase,          // +0..6 вкладки
    ActPaste = 20,
    ActPingAll,
    ActRefreshAll,
    ActAddField,
    ActAddSubmit,
    ActAutoSelect,
    ActServerCard,
    ActReconnect,
    ActServerSearch,
    ActAddOpen,
    ActModeBase = 40,    // +0..2 режимы приложений
    ActBypassBanks = 44,
    ActDirectRu,
    ActDomainField,
    ActDomainAdd,
    ActAppSearch,
    ActAppsRefresh,
    ActAppPick,          // выбрать .exe через проводник
    ActDnsBase = 60,     // +0..3
    ActIpv6 = 64,
    ActAutoConnect,
    ActAutostart,
    ActLogRefresh,
    ActLogCopy,
    ActLogFolder,
    ActGithub,
    ActKillSwitch,
    ActUpdate,
    ActFailover,
    ActTransportBase = 80,   // +0..1 туннель или системный прокси
    ActSortBase = 84,        // +0..3 как сортировать список серверов
    ActUseProxyMode = 88,    // с карточки ошибки: включить режим без прав и подключиться
    ActCheckIp,              // спросить у сети, с какого адреса нас видно
    ActLogSourceBase = 90,   // +0..1 чей журнал показываем: ядра или свой
    ActSiteModeBase = 92,    // +0..1 список сайтов: мимо VPN или только через VPN
    ActExportState = 94,     // сохранить настройки в файл
    ActImportState,          // и восстановить из файла
    ActDiagnostics,
    ActCustomDnsField,
    ActCustomDnsSave,
    ActNetworkInterface,
    ActUndo = 100,           // вернуть удалённое из всплывающего сообщения
    ActToast,                // само сообщение: щелчок по нему закрывает
    ActDialogPrimary,        // диалог поверх окна
    ActDialogSecondary,
    ActDialogBackdrop,       // затемнение под диалогом, чтобы клики не уходили в экран
    ActApplySettings,        // плашка "применить" на любом экране
    ActCheckUpdate,
    ActInstallUpdate,
    ActCopyReport,           // отчёт для поддержки из диагностики
    ActHealthAction,         // "сервер не отвечает": сменить или переподключить
    ActTrafficSearch,
    ActLogScroll,            // колесо над журналом крутит журнал, а не страницу
    ActClipboardAdd,         // "в буфере ссылка — добавить?"
    ActYamiko,               // yamiko.ru всегда через VPN
    ActThemeMotion,          // анимация «Сакуры»
    ActUndoRestore,          // «Вернуть» после восстановления настроек из файла
    ActThemeBase = 120,      // индекс палитры в настройках
    ActDiagQuick = 200,
    ActDiagMonitor,
    ActDiagCancel,
    ActDiagCopy,
    ActDiagComputer,
    ActDiagNetwork,
    ActDiagVpn,
    ActPreflightClose,
    ActMiniMode = 220,
    ActMiniPin,
    ActMiniServer,
    ActRunOnce,
    ActCommand = 240,
    ActCommandField,
    ActCommandBackdrop,
    ActToolsWifi,
    ActToolsStream,
    ActStreamToggle,
    ActWifiRefresh,
    ActWifiAdd,
    ActRelayServer,
    ActCommandResult = 270,
    ActWifiRemove = 290,
    ActSettingsSection = 340, // шесть разделов настроек
    ActSupport = 360,
    ActSupportClose,
    ActSupportBackdrop,
    ActSupportPanel,
    ActSupportCopy,
    ActSupportAssetBase,

    // Списки: id = база + номер строки. Диапазоны одинаковой ширины, разбираются по
    // старшему байту, поэтому порядок проверок в обработчике не важен.
    ActServerBase = 0x1000000,
    ActServerDelete = 0x2000000,
    ActSubRefresh = 0x3000000,
    ActSubDelete = 0x4000000,
    ActAppBase = 0x5000000,
    ActDomainBase = 0x6000000,
    ActServerFav = 0x7000000,
    ActSubMenu = 0x8000000,       // меню подписки: переименовать, ссылка, поддержка
    ActConnectionBase = 0x9000000, // строка на экране "Трафик"
    ActServerMenu = 0xA000000,     // правая кнопка по серверу
    ActSubSupport = 0xB000000,     // кнопка поддержки у подписки
    ActSubRename = 0xC000000,      // поле нового названия подписки
    ActSubInfoButton = 0xD000000,  // кнопка в инфоблоке провайдера
    ActSubRenew = 0xE000000,       // "Продлить" у кончающейся подписки
    ActProfileBase = 0xF000000,    // переключатель профиля маршрутов
    ActProfileDelete = 0x10000000, // удалить профиль, добавленный руками
};

// Ширина одного списочного диапазона и разбор id на базу и номер строки.
inline constexpr int kActRange = 0x1000000;
inline int actionBase(int id) { return id >= kActRange ? id & ~(kActRange - 1) : id; }
inline int actionIndex(int id) { return id >= kActRange ? id & (kActRange - 1) : 0; }

static_assert(ActBypassBanks > ActModeBase + 2);
static_assert(ActIpv6 > ActDnsBase + 3);
static_assert(ActPaste > ActNavBase + 6);
static_assert(ActServerBase > ActTransportBase + 1);
static_assert(ActUseProxyMode > ActSortBase + 3);
static_assert(ActLogSourceBase > ActCheckIp);
static_assert(ActSiteModeBase > ActLogSourceBase + 1);
