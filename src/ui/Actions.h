#pragma once

// что можно нажать. списки идут диапазонами: id = база + номер строки
enum Action {
    ActNone = -1,
    ActMinimize = 1,
    ActMaximize,
    ActCloseWindow,
    ActConnect,
    ActNavBase,          // +0..3 вкладки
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
    ActDnsBase = 60,     // +0..2
    ActIpv6 = 64,
    ActAutoConnect,
    ActAutostart,
    ActLogRefresh,
    ActLogCopy,
    ActLogFolder,
    ActGithub,

    ActServerBase = 0x1000000,
    ActServerDelete = 0x2000000,
    ActSubRefresh = 0x3000000,
    ActSubDelete = 0x4000000,
    ActAppBase = 0x5000000,
    ActDomainBase = 0x6000000,
};

static_assert(ActBypassBanks > ActModeBase + 2);
static_assert(ActIpv6 > ActDnsBase + 2);
static_assert(ActPaste > ActNavBase + 3);
