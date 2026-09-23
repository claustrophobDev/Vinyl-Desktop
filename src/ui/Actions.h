#pragma once

// что можно нажать. списки идут диапазонами: id = база + номер строки
enum Action {
    ActNone = -1,
    ActMinimize = 1,
    ActMaximize,
    ActCloseWindow,
    ActConnect,
    ActNavBase,          // +0..4 вкладки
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

    ActServerBase = 0x1000000,
    ActServerDelete = 0x2000000,
    ActSubRefresh = 0x3000000,
    ActSubDelete = 0x4000000,
    ActAppBase = 0x5000000,
    ActDomainBase = 0x6000000,
    // проверяется первым в обработчике, поэтому и номер самый большой
    ActServerFav = 0x7000000,
};

static_assert(ActBypassBanks > ActModeBase + 2);
static_assert(ActIpv6 > ActDnsBase + 3);
static_assert(ActPaste > ActNavBase + 4);
static_assert(ActServerBase > ActTransportBase + 1);
static_assert(ActUseProxyMode > ActSortBase + 3);
static_assert(ActLogSourceBase > ActCheckIp);
static_assert(ActSiteModeBase > ActLogSourceBase + 1);
