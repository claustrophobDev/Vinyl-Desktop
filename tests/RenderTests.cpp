#include <windows.h>
#include <wincodec.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>

#include "core/Flags.h"
#include "core/Qr.h"
#include "sakura_art.h"

#include "ui/Painter.h"
#include "ui/Atmosphere.h"
#include "ui/CommandPalette.h"
#include "ui/DesktopShell.h"
#include "ui/Widgets.h"
#include "ui/views/ServersView.h"
#include "ui/views/ConnectionsView.h"
#include "ui/views/DiagnosticsView.h"
#include "ui/views/HomeView.h"
#include "ui/views/MiniView.h"
#include "ui/views/RoutesView.h"
#include "ui/views/SettingsView.h"
#include "ui/views/SupportView.h"
#include "ui/views/ToolsView.h"

namespace {
int failed = 0;
void check(bool ok, const char* message) {
    if (!ok) { ++failed; std::printf("FAIL: %s\n", message); }
}

bool writeBitmapPng(IWICImagingFactory* wic, IWICBitmap* bitmap, const std::filesystem::path& path) {
    UINT width = 0, height = 0;
    HRESULT hr = bitmap->GetSize(&width, &height);
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IWICFormatConverter> converter;
    if (SUCCEEDED(hr)) hr = wic->CreateStream(&stream);
    if (SUCCEEDED(hr)) hr = stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE);
    if (SUCCEEDED(hr)) hr = wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder);
    if (SUCCEEDED(hr)) hr = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
    if (SUCCEEDED(hr)) hr = encoder->CreateNewFrame(&frame, nullptr);
    if (SUCCEEDED(hr)) hr = frame->Initialize(nullptr);
    if (SUCCEEDED(hr)) hr = frame->SetSize(width, height);
    if (SUCCEEDED(hr)) hr = frame->SetResolution(96., 96.);
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    if (SUCCEEDED(hr)) hr = frame->SetPixelFormat(&format);
    if (SUCCEEDED(hr)) hr = wic->CreateFormatConverter(&converter);
    if (SUCCEEDED(hr)) hr = converter->Initialize(bitmap, format, WICBitmapDitherTypeNone,
                                                 nullptr, 0., WICBitmapPaletteTypeCustom);
    if (SUCCEEDED(hr)) hr = frame->WriteSource(converter.Get(), nullptr);
    if (SUCCEEDED(hr)) hr = frame->Commit();
    if (SUCCEEDED(hr)) hr = encoder->Commit();
    if (FAILED(hr)) std::printf("PNG export failed: 0x%08lx\n", static_cast<unsigned long>(hr));
    return SUCCEEDED(hr);
}
bool demoScreenshots(const std::filesystem::path& directory, bool states = false) {
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    if (error) return false;
    constexpr UINT width = 1200, height = 800;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmap> bitmap;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) ||
        FAILED(wic->CreateBitmap(width, height, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap))) return false;
    Painter p;
    if (!p.createBitmap(bitmap.Get(), 96)) return false;
    Ui ui;
    ui.p = &p;

    // Данные существуют только в памяти. Подписки, настройки, процессы и сеть
    // пользователя не читаем; никакое ядро ради демонстрации не запускаем.
    AppState app;
    Subscription subscription;
    subscription.id = "demo-subscription";
    subscription.name = "Демонстрационная подписка";
    subscription.url = "https://subscription.example.invalid/demo";
    subscription.downloadBytes = 12ll * 1024 * 1024 * 1024;
    subscription.totalBytes = 100ll * 1024 * 1024 * 1024;
    // объявление и поддержка — так их показывает панель, которая их отдаёт
    subscription.announce = "Добавили серверы в Финляндии. Профилактика в ночь на субботу, 03:00–04:00";
    subscription.supportUrl = "https://support.example.invalid";
    app.subscriptions.push_back(subscription);
    const char* names[] = { "Amsterdam", "Frankfurt", "Helsinki", "Tokyo" };
    const char* countries[] = { "NL", "DE", "FI", "JP" };
    std::map<std::string, int> pings;
    for (int i = 0; i < 4; ++i) {
        Server server;
        server.id = "demo-" + std::to_string(i);
        server.name = names[i];
        server.host = "server" + std::to_string(i) + ".example.invalid";
        server.port = 443;
        server.flag = Flags::flagOf(countries[i]);
        server.subscriptionId = subscription.id;
        // один сервер через Xray: в списке у него подпись транспорта
        if (i == 2) server.xray = "XHTTP";
        app.servers.push_back(server);
        pings[server.id] = 32 + i * 18;
    }
    app.selectedId = app.servers.front().id;
    app.favorites.insert(app.selectedId);
    app.routing.directDomains = { "example.org", "docs.example.org" };
    app.routing.directRuSites = true;
    std::set<std::string> refreshing;
    std::vector<processes::Item> apps;
    std::vector<std::wstring> logs = { L"12:00:00  Демонстрационные данные. Подключение не запускалось." };
    std::wstring empty;
    std::wstring where = L"192.0.2.10 · Нидерланды (пример)";
    TrafficStats stats;
    std::vector<LiveConnection> live;
    for (int i = 0; i < 5; ++i) {
        LiveConnection connection;
        connection.host = "demo" + std::to_string(i) + ".example.org";
        connection.process = i % 2 ? "telegram.exe" : "firefox.exe";
        connection.route = i == 0 ? ConnectionRoute::Unknown : i % 2 ? ConnectionRoute::Direct : ConnectionRoute::Vpn;
        connection.rule = i % 2 ? "rule_set" : "final";
        connection.download = (6ll - i) * 1024 * 1024;
        connection.upload = (6ll - i) * 256 * 1024;
        live.push_back(connection);
    }
    D2D1_RECT_F edit{};
    w::FieldEdit editState;
    ViewContext context{p, ui, app, pings, refreshing, apps, logs, empty, empty, empty, empty, where, empty, stats, live,
                        &app.servers.front(), &edit, VpnState::Running,
                        false, false, false, false, 0, false, false, false, ActNone, empty, editState,
                        0.f, 127.f, false};
    // задержка настоящего запроса через сервер, как её показывает главный экран
    context.latency = 84;
    HomeView home;
    for (unsigned second = 1; second <= 46; ++second) {
        const auto down = 1'140'000 + static_cast<long long>(215'000 * std::sin(second * .27) +
                                                          120'000 * std::cos(second * .63));
        const auto up = 210'000 + static_cast<long long>(55'000 * std::cos(second * .44));
        home.sampleTraffic(down, up, second);
    }
    ServersView servers;
    RoutesView routes;
    SettingsView settings;
    ConnectionsView traffic;
    const wchar_t* files[] = { L"home.png", L"servers.png", L"routes.png", L"settings.png", L"traffic.png" };
    const auto viewport = D2D1::RectF(28.f, 24.f, width - 28.f, height - 56.f);
    const Tab tabs[] = {Tab::Home, Tab::Servers, Tab::Routes, Tab::Settings, Tab::Connections};
    const auto workspace = desktop::workspace(p, p.size());
    for (int page = 0; page < 5; ++page) {
        ui.reset();
        p.begin(theme::background);
        desktop::drawSidebar(ui, p.size(), tabs[page], false, page != 0, true, theme::success);
        switch (page) {
        case 0: home.draw(context, workspace); break;
        case 1: servers.draw(context, workspace); break;
        case 2: routes.draw(context, workspace); break;
        case 3: settings.draw(context, workspace); break;
        case 4: traffic.draw(context, workspace); break;
        }
        desktop::drawTitle(ui, p.size(), false, false, false, false, L"Запуск с VPN");
        if (!p.end() || !writeBitmapPng(wic.Get(), bitmap.Get(), directory / files[page])) return false;
    }

    SupportView support;
    support.open();
    const wchar_t* supportFiles[] = { L"support.png", L"support-btc.png", L"support-gram.png" };
    for (int i = 0; i < SupportView::assetCount; ++i) {
        support.click(ActSupportAssetBase + i, nullptr);
        ui.reset();
        p.begin(theme::background);
        desktop::drawSidebar(ui, p.size(), Tab::Home, false, false, true, theme::success);
        home.draw(context, workspace);
        support.draw(ui, D2D1::RectF(0.f, desktop::titleHeight(p), width, height));
        desktop::drawTitle(ui, p.size(), false, false, false, false, L"Запуск с VPN");
        if (!p.end() || !writeBitmapPng(wic.Get(), bitmap.Get(), directory / supportFiles[i])) return false;
    }

    DiagnosticsView diagnostics;
    diagnostics::Report report;
    report.state = diagnostics::State::Finished;
    report.windows = L"Windows 11 Pro";
    report.architecture = L"x64";
    report.cpuPercent = 14;
    report.memoryPercent = 56;
    report.uptimeSeconds = 9732;
    report.adapter = L"Wi-Fi";
    report.defaultRoute = report.ipv4 = report.gatewayAvailable = true;
    report.dns = true;
    for (int latency : {88, -1, 102}) report.https.add(latency);
    for (int latency : {2, 4, 3}) report.gateway.add(latency);
    report.vpn = diagnostics::VpnProbe::Available;
    report.vpnMs = 117;
    connection::Snapshot connection;
    connection.vpn = VpnState::Running;
    const std::vector<DiagnosticEvent> events = {
        { L"12:04:51", L"Начата быстрая проверка" },
        { L"12:04:54", L"Пропущен ответ HTTPS" },
        { L"12:04:56", L"Сайт проверки ответил по HTTPS" },
    };
    ui.reset();
    p.begin(theme::background);
    desktop::drawSidebar(ui, p.size(), Tab::Diagnostics, false, true, true, theme::success);
    diagnostics.draw(ui, workspace, 0.f, report, connection, false, events);
    desktop::drawTitle(ui, p.size(), false, false, false, false, L"Запуск с VPN");
    if (!p.end() || !writeBitmapPng(wic.Get(), bitmap.Get(), directory / L"diagnostics.png")) return false;

    p.begin(theme::background);
    home.draw(context, viewport);
    connection.vpn = VpnState::Error;
    connection.error = L"Выбранный сетевой интерфейс недоступен";
    connection.checks.push_back({"interface_unavailable", env::Severity::Error, env::Action::None,
        connection.error, L"Подключите выбранный адаптер или откройте настройки и верните автоматический выбор."});
    diagnostics.drawPreflight(ui, D2D1::RectF(0, 0, width, height), connection, true);
    if (!p.end() || !writeBitmapPng(wic.Get(), bitmap.Get(), directory / L"preflight.png")) return false;
    ComPtr<IWICBitmap> mini;
    if (FAILED(wic->CreateBitmap(432, 242, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &mini))) return false;
    Painter miniPainter;
    if (!miniPainter.createBitmap(mini.Get(), 96)) return false;
    Ui miniUi;
    miniUi.p = &miniPainter;
    for (const auto* key : {"original", "sakura"}) {
        theme::apply(key);
        miniUi.reset();
        miniPainter.begin(theme::background);
        miniPainter.text(L"VINYL MINI", Font::LabelSmall, D2D1::RectF(16.f, 0.f, 416.f, 48.f),
                         theme::textMuted, Align::Left, VAlign::Middle);
        drawMini(miniUi, D2D1::RectF(16.f, 52.f, 416.f, 226.f),
                 {L"Подключено", L"Amsterdam", L"", theme::success, 84, 117.f, false, true});
        const wchar_t* file = theme::active().atmosphere == theme::Atmosphere::Sakura ? L"sakura-mini.png" : L"mini.png";
        if (!miniPainter.end() || !writeBitmapPng(wic.Get(), mini.Get(), directory / file)) return false;
    }
    theme::apply("original");
    ui.reset();
    p.begin(theme::background);
    FeatureSettings sampleTools;
    sampleTools.wifi = {"Studio", "Дом"};
    desktop::drawSidebar(ui, p.size(), Tab::Tools, false, true, true, theme::success);
    drawTools(ui, workspace, 0.f, ToolPage::Wifi, sampleTools, {"Office"});
    desktop::drawTitle(ui, p.size(), false, false, false, false, L"Запуск с VPN");
    if (!p.end() || !writeBitmapPng(wic.Get(), bitmap.Get(), directory / L"wifi.png")) return false;
    CommandPalette command;
    command.open();
    command.rebuild(app, false);
    p.begin(theme::background);
    home.draw(context, viewport);
    command.draw(ui, D2D1::RectF(0, 48, width, height));
    if (!p.end() || !writeBitmapPng(wic.Get(), bitmap.Get(), directory / L"command-search.png")) return false;
    if (!states) return true;

    // Главный экран во всех состояниях — для дизайна, в документацию не идёт.
    std::wstring failure = L"Не найден драйвер туннеля";
    std::wstring none;
    ViewContext look{p, ui, app, pings, refreshing, apps, logs, failure, none, none, none, where, none, stats, live,
                     &app.servers.front(), &edit, VpnState::Stopped,
                     false, false, false, false, 0, false, false, false, ActNone, none, editState,
                     0.f, 127.f, false};
    struct State { const wchar_t* file; VpnState vpn; bool unreachable; bool proxyHint; bool server; bool low; };
    const State list[] = {
        { L"home-idle.png", VpnState::Stopped, false, false, true, false },
        { L"home-connecting.png", VpnState::Starting, false, false, true, false },
        { L"home-silent.png", VpnState::Running, true, false, true, false },
        { L"home-error.png", VpnState::Error, false, true, true, false },
        { L"home-empty.png", VpnState::Stopped, false, false, false, false },
        { L"home-low.png", VpnState::Running, false, false, true, true },
    };
    for (const State& state : list) {
        look.vpn = state.vpn;
        look.unreachable = state.unreachable;
        look.proxyHint = state.proxyHint;
        look.server = state.server ? &app.servers.front() : nullptr;
        look.latency = state.vpn == VpnState::Running ? 84 : 0;
        ui.reset();
        p.begin(theme::background);
        const auto area = state.low ? D2D1::RectF(28.f, 24.f, 28.f + 640.f, 24.f + 470.f) : viewport;
        home.draw(look, area);
        if (!p.end() || !writeBitmapPng(wic.Get(), bitmap.Get(), directory / state.file)) return false;
    }

    // Подписка глазами провайдера: срок кончился, его инфоблок, подписи серверов.
    AppState provider = app;
    Subscription& sub = provider.subscriptions.front();
    sub.expireAt = 1000;
    sub.renewUrl = "https://subscription.example.invalid/renew";
    sub.infoText = "Скидка 50% на продление до конца недели";
    sub.infoColor = "green";
    sub.infoButtonText = "Купить";
    sub.infoButtonLink = "https://subscription.example.invalid/pay";
    provider.servers[0].description = "Без рекламы";
    provider.servers[1].description = "Для игр";
    ServersView providerView;
    ui.reset();
    p.begin(theme::background);
    {
        ViewContext local{p, ui, provider, pings, refreshing, apps, logs, empty, empty, empty, empty, where, empty, stats, live,
                          &provider.servers.front(), &edit, VpnState::Running,
                          false, false, false, false, 0, false, false, false, ActNone, empty, editState,
                          0.f, 127.f, false};
        providerView.draw(local, viewport);
    }
    if (!p.end() || !writeBitmapPng(wic.Get(), bitmap.Get(), directory / L"servers-provider.png")) return false;

    // Маршруты с профилями провайдера: один включён, у другого не скачалась база.
    AppState withProfiles = app;
    RoutingProfile own;
    own.name = "Только заблокированное";
    own.globalProxy = false;
    own.proxySites = { "geosite:youtube", "geosite:telegram", "domain:x.com" };
    own.proxyIp = { "geoip:telegram" };
    RoutingProfile fromSub;
    fromSub.name = "РФ напрямую";
    fromSub.directSites = { "geosite:category-ru", "geosite:private" };
    fromSub.directIp = { "geoip:ru", "geoip:private" };
    fromSub.blockSites = { "geosite:category-ads-all" };
    fromSub.subscriptionId = withProfiles.subscriptions.front().id;
    withProfiles.routing.profiles = { fromSub, own };
    withProfiles.routing.activeProfile = fromSub.name;
    std::map<std::string, ProfileView> statuses{ { fromSub.name, ProfileView{ false, true, "", 0 } },
                                                 { own.name, ProfileView{ false, false, "Не скачалась база geosite.dat: сервер не ответил вовремя", 0 } } };
    RoutesView profileRoutes;
    ui.reset();
    p.begin(theme::background);
    {
        ViewContext local{p, ui, withProfiles, pings, refreshing, apps, logs, empty, empty, empty, empty, where, empty, stats, live,
                          &withProfiles.servers.front(), &edit, VpnState::Running,
                          false, false, false, false, 0, false, false, false, ActNone, empty, editState,
                          0.f, 127.f, false};
        local.profiles = &statuses;
        profileRoutes.draw(local, viewport);
    }
    if (!p.end() || !writeBitmapPng(wic.Get(), bitmap.Get(), directory / L"routes-profiles.png")) return false;

    // Темы с атмосферой: те же экраны на фоне сцены, как их видно в окне. Сцену
    // прокручиваем вперёд, чтобы снег лёг, а летучие мыши вылетели. Файлы — <тема>-<экран>.png.
    const wchar_t* pages[] = { L"home", L"servers", L"routes", L"settings", L"traffic" };
    bool exported = true;
    for (int t = 0; t < theme::paletteCount() && exported; ++t) {
        const theme::Palette& palette = theme::palette(t);
        if (palette.atmosphere == theme::Atmosphere::None) continue;
        theme::apply(palette.key);
        app.settings.theme = palette.key;
        auto scene = atmosphere::make(palette.atmosphere);
        for (int frame = 0; frame < 120; ++frame) scene->update(1.f / 30.f, p.size(), 1.f, .3f, true);
        context.time = scene->time();
        const std::wstring prefix(palette.key, palette.key + std::strlen(palette.key));
        for (int page = 0; page < 5 && exported; ++page) {
            ui.reset();
            p.begin(theme::background);
            p.roundGradient(D2D1::RectF(0.f, 0.f, float(width), float(height)), 0.f, theme::background, theme::heroBottom,
                            Grad::Vertical);
            scene->drawBack(p, p.size(), theme::success, 1.f, true);
            desktop::drawSidebar(ui, p.size(), tabs[page], false, page != 0, true, theme::success);
            // Настройки открыты на разделе оформления.
            context.scroll = page == 3 ? settings.sectionOffset(1) : 0.f;
            switch (page) {
            case 0: home.draw(context, workspace); break;
            case 1: servers.draw(context, workspace); break;
            case 2: routes.draw(context, workspace); break;
            case 3: settings.draw(context, workspace); break;
            case 4: traffic.draw(context, workspace); break;
            }
            scene->drawFront(p, p.size(), true);
            const float left = desktop::drawTitle(ui, p.size(), false, false, false, false, L"Запуск с VPN");
            scene->drawTitle(p, 150.f, left, 5.f, 1.f);
            exported = p.end() && writeBitmapPng(wic.Get(), bitmap.Get(), directory / (prefix + L"-" + pages[page] + L".png"));
        }
    }
    context.scroll = 0.f;
    context.time = 0.f;
    theme::apply("original");
    app.settings.theme = "original";
    return exported;
}
}

// Сколько стоит кадр: атмосфера каждой темы отдельно и вместе с главным экраном, в
// настоящем окне с той же аппаратной целью, что у программы. Для ручной проверки,
// в ctest не входит: цифры зависят от машины. Время — процессорное время потока на кадр
// (то, что видно в диспетчере задач) и полное время кадра вместе с ожиданием видеокарты.
int bench() {
    HWND window = CreateWindowExW(0, L"STATIC", L"Vinyl bench", WS_POPUP, 0, 0, 1280, 820,
                                  nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!window) return 1;
    Painter p;
    if (!p.create(window, 96)) return 1;
    Ui ui;
    ui.p = &p;
    AppState app;
    Server server;
    server.id = "bench";
    server.name = "Amsterdam";
    server.host = "server.example.invalid";
    server.port = 443;
    server.flag = Flags::flagOf("NL");
    app.servers.push_back(server);
    std::map<std::string, int> pings{ { server.id, 32 } };
    std::set<std::string> refreshing;
    std::vector<processes::Item> apps;
    std::vector<std::wstring> logs;
    std::wstring empty;
    TrafficStats stats;
    std::vector<LiveConnection> live;
    D2D1_RECT_F edit{};
    w::FieldEdit editState;
    ViewContext context{p, ui, app, pings, refreshing, apps, logs, empty, empty, empty, empty, empty, empty, stats, live,
                        &app.servers.front(), &edit, VpnState::Running,
                        false, false, false, false, 0, false, false, false, ActNone, empty, editState,
                        0.f, 127.f, false};
    HomeView home;
    const auto area = D2D1::RectF(248.f, 70.f, 1240.f, 790.f);
    auto threadTime = [] {
        FILETIME created, exited, kernel, user;
        GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user);
        const auto value = [](FILETIME t) { return (ULONGLONG(t.dwHighDateTime) << 32) | t.dwLowDateTime; };
        return double(value(kernel) + value(user)) / 10000.0;   // мс
    };
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    auto wallTime = [&] {
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        return double(now.QuadPart) * 1000.0 / double(frequency.QuadPart);
    };
    constexpr int kFrames = 240;
    const char* backends[] = { "нет", "видеокарта", "процессор (WARP)", "старая цель Direct2D" };
    std::printf("вывод: %s, спрайты пакетом: %s\n", backends[static_cast<int>(p.backend())],
                p.paced() ? "по развёрткам" : "по таймеру");
    std::printf("%-10s %-8s %10s %10s\n", "тема", "слой", "ЦП мс", "кадр мс");
    {   // пол: пустой кадр — столько стоит сам вывод, без рисования
        const double cpu0 = threadTime(), wall0 = wallTime();
        for (int frame = 0; frame < kFrames; ++frame) {
            p.waitFrame();
            p.begin(theme::background);
            if (!p.end()) return 1;
        }
        std::printf("%-10s %-8s %10.2f %10.2f\n", "-", "пусто", (threadTime() - cpu0) / kFrames, (wallTime() - wall0) / kFrames);
    }
    for (int t = 0; t < theme::paletteCount(); ++t) {
        const theme::Palette& palette = theme::palette(t);
        theme::apply(palette.key);
        app.settings.theme = palette.key;
        auto scene = atmosphere::make(palette.atmosphere);
        const D2D1_SIZE_F size = p.size();
        for (int frame = 0; frame < 900 && scene; ++frame) scene->update(1.f / 30.f, size, 1.f, .2f, true);
        for (int layer = 0; layer < 3; ++layer) {
            if (!scene && layer < 2) continue;
            const double cpu0 = threadTime(), wall0 = wallTime();
            for (int frame = 0; frame < kFrames; ++frame) {
                // как в окне: ждём место под кадр заранее, тогда Present не крутится в ожидании
                p.waitFrame();
                if (scene) scene->update(1.f / 30.f, size, 1.f, .2f, true);
                context.time = scene ? scene->time() : 0.f;
                ui.reset();
                p.begin(theme::background);
                if (scene && layer != 1) scene->drawBack(p, size, theme::success, 1.f, true);
                if (layer == 2) home.draw(context, area);
                if (scene && layer != 0) {
                    scene->drawFront(p, size, true);
                    scene->drawTitle(p, 420.f, 1100.f, 5.f, 1.f);
                }
                if (!p.end()) {
                    std::printf("кадр не нарисовался\n");
                    return 1;
                }
            }
            const char* names[] = { "фон", "перед", "всё" };
            std::printf("%-10s %-8s %10.2f %10.2f\n", palette.key, names[layer],
                        (threadTime() - cpu0) / kFrames, (wallTime() - wall0) / kFrames);
        }
    }
    theme::apply("original");
    DestroyWindow(window);
    return 0;
}

// QR так, как его рисует окно, в PNG: для проверки сторонним декодером.
bool exportQr(const std::filesystem::path& file, const std::string& payload) {
    const qr::Code code = qr::encode(payload);
    if (code.size == 0) return false;
    constexpr UINT side = 420;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmap> bitmap;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) ||
        FAILED(wic->CreateBitmap(side, side, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap))) return false;
    Painter p;
    if (!p.createBitmap(bitmap.Get(), 96)) return false;
    p.begin(theme::surface);
    p.round(D2D1::RectF(20, 20, side - 20.f, side - 20.f), 14.f, D2D1::ColorF(0xFFFFFF));
    p.qrCode(code.modules, code.size, D2D1::RectF(26, 26, side - 26.f, side - 26.f));
    return p.end() && writeBitmapPng(wic.Get(), bitmap.Get(), file);
}

int wmain(int argc, wchar_t** argv) {
    if (argc == 4 && wcscmp(argv[1], L"--qr") == 0) {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        const int length = WideCharToMultiByte(CP_UTF8, 0, argv[3], -1, nullptr, 0, nullptr, nullptr);
        std::string payload(static_cast<size_t>(std::max(0, length - 1)), '\0');
        if (length > 1) WideCharToMultiByte(CP_UTF8, 0, argv[3], -1, payload.data(), length, nullptr, nullptr);
        const bool ok = exportQr(argv[2], payload);
        CoUninitialize();
        std::printf("QR: %s\n", ok ? "exported" : "failed");
        return ok ? 0 : 1;
    }
    if (argc == 2 && wcscmp(argv[1], L"--bench") == 0) {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        const int result = bench();
        CoUninitialize();
        return result;
    }
    if (argc == 3 && wcscmp(argv[1], L"--states") == 0) {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        const bool exported = demoScreenshots(argv[2], true);
        CoUninitialize();
        std::printf("States: %s\n", exported ? "exported" : "failed");
        return exported ? 0 : 1;
    }
    if (argc != 1 && (argc != 3 || wcscmp(argv[1], L"--screenshots") != 0)) {
        std::printf("Usage: vinyl_render_tests [--screenshots <directory>] | --qr <file.png> <text>\n");
        return 2;
    }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (argc == 3) {
        const bool exported = demoScreenshots(argv[2]);
        CoUninitialize();
        std::printf("Demo screenshots: %s\n", exported ? "exported" : "export failed");
        return exported ? 0 : 1;
    }
    HWND window = CreateWindowExW(0, L"STATIC", L"Vinyl render test", WS_POPUP, 0, 0, 900, 640,
                                  nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!window) return 1;
    {
        Painter p;
        check(p.create(window, 96), "create render target");
        if (!p.ready()) return 1;
        p.begin(theme::background);
        check(p.artwork(IDR_SAKURA_NIGHT, D2D1::RectF(0, 0, 300, 100)), "Sakura garden decodes from the executable");
        check(p.artwork(IDR_SAKURA_LABEL, D2D1::RectF(0, 0, 64, 64)), "Sakura record label decodes from the executable");
        check(p.end(), "Sakura artwork renders");
        const std::wstring longField(4096, L'a');
        const float normal = p.measure(L"Vinyl", Font::BodyLarge, 400).width;
        check(p.textPosition(longField, Font::BodyLarge, 0.f) == 0 &&
              p.textPosition(longField, Font::BodyLarge, 99999.f) == longField.size(),
              "DirectWrite hit testing handles long keys");
        check(p.textPosition(L"Vinyl", Font::BodyLarge, normal * .52f) > 0 &&
              p.textPosition(L"Vinyl", Font::BodyLarge, normal * .52f) < 5, "text hit testing picks an interior caret");
        p.setDpi(144);
        check(p.size().width == 900.f && p.dp(10.f) == 15.f, "DPI scales layout exactly once");
        check(p.measure(L"Vinyl", Font::BodyLarge, 400).width > normal * 1.4f, "font cache invalidated on DPI change");
        p.setDpi(96);
        Ui ui;
        ui.p = &p;
        p.begin(theme::background);
        p.pushClip(D2D1::RectF(0, 100, 600, 400));
        p.offset(0, -80);
        ui.offsetY = -80;
        ui.zone(D2D1::RectF(10, 160, 200, 230), ActServerBase);
        ui.zone(D2D1::RectF(10, 50, 200, 80), ActSubDelete);
        check(ui.hitTest(20, 90) == ActNone, "clipped row cannot intercept header");
        check(ui.hitTest(20, 120) == ActServerBase, "visible row hit zone follows scroll");
        check(ui.zones.size() == 1, "invisible zones omitted");
        p.resetOffset();
        p.popClip();
        check(p.end(), "clipped frame completes");

        AppState app;
        for (int i = 0; i < 1200; ++i) {
            Server server;
            server.id = std::to_string(i);
            server.name = "Server " + std::to_string(i);
            server.host = "example.invalid";
            app.servers.push_back(server);
        }
        std::map<std::string, int> pings;
        std::set<std::string> refreshing;
        std::vector<processes::Item> apps;
        std::vector<std::wstring> logs;
        std::wstring empty, query;
        TrafficStats stats;
        std::vector<LiveConnection> live;
        D2D1_RECT_F edit{};
        w::FieldEdit editState;
        ViewContext context{p, ui, app, pings, refreshing, apps, logs, empty, empty, query, empty, empty, empty, stats, live, nullptr, &edit,
                            VpnState::Stopped, false, false, false, false, false, false, false, 0,
                            ActNone, empty, editState,
                            0.f, 0.f, false};
        ServersView view;
        auto draw = [&] {
            ui.reset();
            ui.offsetY = 0;
            p.begin(theme::background);
            view.draw(context, D2D1::RectF(20, 20, 880, 620));
            check(p.end(), "server frame completes");
        };
        draw();
        check(ui.zones.size() < 30, "1200 servers create only visible hit zones");
        query = L"Server 1100";
        draw();
        bool found = false;
        for (const auto& zone : ui.zones) if (zone.id == ActServerBase + 1100) found = true;
        check(found, "filtered row keeps original server index beyond 1000");
        check(ActServerBase + 1100 < ActServerDelete, "long subscription cannot collide with delete actions");
        query = L"not found";
        draw();
        for (const auto& zone : ui.zones) check(zone.id < ActServerBase, "empty search has no stale server zones");

        // Сортировка и избранное: список большой, порядок считается в prepare,
        // поэтому проверяем что перерисовка после смены режима не разъезжается.
        query.clear();
        app.favorites.insert(app.servers[900].id);
        for (const auto mode : { ServerSort::Ping, ServerSort::Name, ServerSort::Country, ServerSort::Default }) {
            app.settings.sort = mode;
            view.invalidate();
            draw();
            bool favoriteOnTop = false;
            for (const auto& zone : ui.zones) {
                if (zone.id == ActServerBase + 900) favoriteOnTop = true;
                check(zone.rect.left >= 20.f && zone.rect.right <= 880.f, "sorted rows stay inside the list");
            }
            check(favoriteOnTop, "favorite server is visible without scrolling in every sort mode");
        }
        app.favorites.clear();
        app.settings.sort = ServerSort::Default;
        view.invalidate();

        // Подписка с объявлением панели и причиной неудачного обновления: обе плашки
        // рисуются под заголовком и не вылезают за список.
        {
            AppState withSub = app;
            Subscription sub;
            sub.id = "render-sub";
            sub.name = "Подписка";
            sub.url = "https://example.invalid/sub";
            sub.updatedAt = 1;
            sub.announce = "Технические работы с 03:00 до 04:00, серверы в Германии будут недоступны";
            sub.supportUrl = "https://t.me/example_support";
            // срок уже вышел, провайдер дал ссылку продления и свой инфоблок с кнопкой
            sub.expireAt = 1000;
            sub.renewUrl = "https://example.invalid/renew";
            sub.infoText = "Скидка 50% на продление до конца недели — успейте, пока действует";
            sub.infoColor = "green";
            sub.infoButtonText = "Купить";
            sub.infoButtonLink = "https://example.invalid/pay";
            withSub.subscriptions.push_back(sub);
            for (auto& server : withSub.servers) server.subscriptionId = sub.id;
            std::map<std::string, std::string> errors{ { sub.id, "Панель отказала в доступе (403): подписка могла закончиться" } };
            ServersView subView;
            ViewContext local{p, ui, withSub, pings, refreshing, apps, logs, empty, empty, query, empty, empty, empty, stats, live,
                              nullptr, &edit, VpnState::Stopped, false, false, false, false, false, false, false, 0,
                              ActNone, empty, editState, 0.f, 0.f, false};
            local.refreshErrors = &errors;
            ui.reset();
            ui.offsetY = 0;
            p.begin(theme::background);
            subView.draw(local, D2D1::RectF(20, 20, 880, 620));
            check(p.end(), "subscription notices render");
            bool support = false, menu = false, renew = false, infoButton = false;
            for (const auto& zone : ui.zones) {
                support |= actionBase(zone.id) == ActSubSupport;
                menu |= actionBase(zone.id) == ActSubMenu;
                renew |= actionBase(zone.id) == ActSubRenew;
                infoButton |= actionBase(zone.id) == ActSubInfoButton;
                check(zone.rect.right <= 880.f, "subscription controls stay inside");
            }
            check(support && menu, "subscription header offers support and menu");
            check(renew, "expired subscription offers renewal");
            check(infoButton, "provider info block shows its button");
        }

        // Ширина и высота содержимого в минимальном окне 1000x720.
        // Проверяем реальные зоны действий во всех состояниях, без запуска VPN.
        const auto compact = D2D1::RectF(20, 20, 740, 630);
        HomeView home;
        for (const auto state : {VpnState::Stopped, VpnState::Starting, VpnState::Running,
                                 VpnState::Stopping, VpnState::Error}) {
            context.vpn = state;
            context.server = &app.servers.front();
            context.angle = 127.f;
            ui.reset();
            p.begin(theme::background);
            p.pushOpacity(.95f, compact);
            home.draw(context, compact);
            p.popOpacity();
            check(p.end(), "compact home renders with stacked opacity and rounded clipping");
            bool connect = false;
            for (const auto& zone : ui.zones) {
                check(zone.rect.left >= compact.left && zone.rect.right <= compact.right &&
                      zone.rect.top >= compact.top && zone.rect.bottom <= compact.bottom,
                      "home controls stay within compact viewport");
                if (zone.id == ActConnect) connect = true;
            }
            check(connect == (state != VpnState::Starting && state != VpnState::Stopping),
                  "connection action disabled during both transitions");
        }
        context.vpn = VpnState::Stopped;
        context.server = nullptr;
        ui.reset();
        p.begin(theme::background);
        home.draw(context, compact);
        check(p.end(), "empty home renders");
        for (const auto& zone : ui.zones) check(zone.id != ActConnect, "empty home cannot attempt connection");

        // Проверка в фоне блокирует повторный старт; объяснения доступны и при предупреждении,
        // и при ошибке. При DPI 200% используем тот же логический размер окна.
        for (UINT dpi : {96u, 144u, 192u}) {
            p.setDpi(dpi);
            const auto viewport = D2D1::RectF(p.dp(20.f), p.dp(20.f), p.dp(740.f), p.dp(630.f));
            SetWindowPos(window, nullptr, 0, 0, (int)p.dp(900.f), (int)p.dp(640.f), SWP_NOMOVE | SWP_NOZORDER);
            p.resize((UINT)p.dp(900.f), (UINT)p.dp(640.f));
            context.server = &app.servers.front();
            context.connectionCheckCount = 6;
            for (bool proxy : {false, true}) {
                context.vpn = VpnState::Error;
                context.proxyHint = proxy;
                empty = L"Не найден драйвер туннеля";
                ui.reset();
                p.begin(theme::background);
                home.draw(context, viewport);
                check(p.end(), "preflight failure renders at each DPI");
                bool diagnostics = false, proxyAction = false;
                for (const auto& zone : ui.zones) {
                    check(zone.rect.left >= viewport.left && zone.rect.right <= viewport.right &&
                          zone.rect.top >= viewport.top && zone.rect.bottom <= viewport.bottom,
                          "diagnostic actions stay within viewport at each DPI");
                    diagnostics |= zone.id == ActDiagnostics;
                    proxyAction |= zone.id == ActUseProxyMode;
                }
                check(diagnostics, "failure exposes full diagnostic explanation");
                check(proxyAction == proxy, "proxy fallback only appears when offered");
            }
            empty.clear();
            context.proxyHint = false;
            context.vpn = VpnState::Running;
            context.checkingConnection = true;
            ui.reset();
            p.begin(theme::background);
            home.draw(context, viewport);
            check(p.end(), "preflight preserves an existing connection while checking");
            for (const auto& zone : ui.zones)
                check(zone.id != ActConnect, "preflight cannot start a second connection");
            context.checkingConnection = false;

            DiagnosticsView diagnostics;
            diagnostics::Report report;
            report.state = diagnostics::State::Finished;
            connection::Snapshot snapshot;
            snapshot.checking = true;
            ui.reset();
            p.begin(theme::background);
            diagnostics.draw(ui, viewport, 0.f, report, snapshot, false, {});
            const auto inView = [&](int action) {
                return std::any_of(ui.zones.begin(), ui.zones.end(), [action](const Zone& zone) {
                    return zone.id == action;
                });
            };
            check(inView(ActDiagQuick) && inView(ActDiagMonitor) && inView(ActDiagCopy), "diagnostic actions fit");
            const auto windowArea = D2D1::RectF(0.f, p.dp(48.f), p.dp(900.f), p.dp(640.f));
            diagnostics.drawPreflight(ui, windowArea, snapshot, true);
            check(ui.zones.size() == 1 && inView(ActPreflightClose), "checking prevents clicks behind preflight");
            snapshot.checking = false;
            snapshot.error = L"Не найден драйвер туннеля";
            snapshot.checks.push_back({"wintun_missing", env::Severity::Error, env::Action::UseProxy,
                snapshot.error, L"Распакуйте полный архив Vinyl заново или используйте режим прокси."});
            diagnostics.drawPreflight(ui, windowArea, snapshot, true);
            check(inView(ActPreflightClose) && inView(ActDiagnostics), "blocked preflight links to its details");
            for (const auto& zone : ui.zones) {
                check(zone.rect.left >= windowArea.left && zone.rect.right <= windowArea.right &&
                      zone.rect.top >= windowArea.top && zone.rect.bottom <= windowArea.bottom, "preflight buttons fit");
            }
            check(p.end(), "diagnostics and preflight render at each DPI");
            ui.reset();
            p.begin(theme::background);
            desktop::drawSidebar(ui, p.size(), Tab::Home, false, false, false, theme::warning);
            diagnostics.drawPreflight(ui, desktop::workspace(p, p.size()), snapshot, true);
            check(inView(tabAction(Tab::Servers)) && inView(ActPreflightClose), "preflight keeps sidebar available");
            check(p.end(), "preflight and sidebar render together");
            const auto miniArea = D2D1::RectF(p.dp(16.f), p.dp(52.f), p.dp(416.f), p.dp(226.f));
            ui.reset();
            p.begin(theme::background);
            drawMini(ui, miniArea, {L"Подключено", L"Длинное название сервера из подписки",
                                    L"Игра.exe", theme::success, 84, 0.f, false, true});
            check(inView(ActConnect) && inView(ActMiniServer) && inView(ActRunOnce), "mini player actions are visible");
            for (const auto& zone : ui.zones) {
                check(zone.rect.left >= miniArea.left && zone.rect.right <= miniArea.right &&
                      zone.rect.top >= miniArea.top && zone.rect.bottom <= miniArea.bottom, "mini actions stay in the window");
            }
            ui.reset();
            drawMini(ui, miniArea, {L"Проверка подключения", L"Автовыбор", L"Ждём VPN", theme::warning, 0, 0.f, true, false});
            check(!inView(ActConnect) && !inView(ActMiniServer) && inView(ActRunOnce), "busy mini keeps only the session action");
            check(p.end(), "mini player renders at each DPI");
            FeatureSettings prefs;
            prefs.stream = true;
            prefs.wifi = {"Sample network"};
            ui.reset();
            p.begin(theme::background);
            drawTools(ui, viewport, 0.f, ToolPage::Wifi, prefs, {"Sample network"});
            check(inView(ActWifiRemove) && !inView(ActWifiAdd), "saved Wi-Fi network can be removed without adding it twice");
            CommandPalette search;
            search.open();
            search.input().insert(L"САКУРА");
            search.rebuild(app, false);
            const auto* result = search.result(0);
            check(result && result->action == ActThemeBase + theme::indexOf("sakura"), "Cyrillic search finds Sakura");
            search.draw(ui, windowArea);
            check(inView(ActCommandField) && inView(ActCommandResult), "search input and result are visible");
            check(!inView(ActWifiRemove), "search blocks clicks on the view underneath");
            check(p.end(), "settings tools and search render at each DPI");
        }
        context.connectionCheckCount = 0;

        // Ядро живо, но через сервер ничего не идёт. Одиночному серверу нужен выход
        // в один клик, автовыбору — нет: он переключится сам.
        for (bool autoSelect : {false, true}) {
            context.vpn = VpnState::Running;
            context.unreachable = true;
            context.autoSelect = autoSelect;
            ui.reset();
            p.begin(theme::background);
            home.draw(context, D2D1::RectF(p.dp(20.f), p.dp(20.f), p.dp(740.f), p.dp(630.f)));
            check(p.end(), "unreachable server renders");
            bool action = false;
            for (const auto& zone : ui.zones) action |= zone.id == ActHealthAction;
            check(action == !autoSelect, "dead single server offers automatic selection");
        }
        context.unreachable = false;
        context.autoSelect = false;

        // Низкое окно: 580 точек минус заголовок и поля. Кнопка подключения не обрезается.
        {
            const auto low = D2D1::RectF(p.dp(20.f), p.dp(20.f), p.dp(640.f), p.dp(20.f + 470.f));
            context.vpn = VpnState::Stopped;
            context.server = &app.servers.front();
            ui.reset();
            p.begin(theme::background);
            home.draw(context, low);
            check(p.end(), "low home renders");
            bool connect = false;
            for (const auto& zone : ui.zones) {
                if (zone.id == ActConnect && zone.rect.bottom <= low.bottom) connect = true;
                check(zone.rect.bottom <= low.bottom, "low home controls stay inside");
            }
            check(connect, "connect button visible in a low window");
        }
        context.canStopRecovery = true;
        context.server = nullptr;
        context.vpn = VpnState::Starting;
        ui.reset();
        p.begin(theme::background);
        home.draw(context, D2D1::RectF(p.dp(20.f), p.dp(20.f), p.dp(740.f), p.dp(630.f)));
        check(p.end(), "guard waiting for reconnect can render a stop action");
        bool canStop = false;
        for (const auto& zone : ui.zones) canStop |= zone.id == ActConnect;
        check(canStop, "user can release protective tunnel between reconnect attempts");
        context.canStopRecovery = false;
        context.vpn = VpnState::Stopped;
        context.server = nullptr;
        p.setDpi(96);
        SetWindowPos(window, nullptr, 0, 0, 900, 640, SWP_NOMOVE | SWP_NOZORDER);
        p.resize(900, 640);

        RoutesView routes;
        SettingsView settings;
        for (float scroll : {0.f, 300.f, 600.f}) {
            context.scroll = scroll;
            for (int page = 0; page < 2; ++page) {
                ui.reset();
                p.begin(theme::background);
                if (page == 0) routes.draw(context, compact);
                else settings.draw(context, compact);
                check(p.end(), "compact settings and routes render at multiple scroll positions");
                for (const auto& zone : ui.zones) {
                    check(zone.rect.top >= compact.top + p.dp(62.f) && zone.rect.bottom <= compact.bottom,
                          "scrolled controls do not cover fixed page header");
                }
            }
        }
        // Профили маршрутов провайдера: свой и из подписки, один включён и ещё качается.
        // Пока профиль включён, свои списки сайтов не показываются — решает профиль.
        {
            AppState withProfiles = app;
            RoutingProfile own;
            own.name = "Свой профиль";
            own.proxySites = { "geosite:youtube" };
            RoutingProfile fromSub = own;
            fromSub.name = "Профиль провайдера";
            fromSub.globalProxy = false;
            fromSub.subscriptionId = withProfiles.subscriptions.empty() ? "x" : withProfiles.subscriptions.front().id;
            withProfiles.routing.profiles = { own, fromSub };
            withProfiles.routing.activeProfile = fromSub.name;
            std::map<std::string, ProfileView> statuses{ { fromSub.name, ProfileView{ true, false, "", 0 } },
                                                         { own.name, ProfileView{ false, false, "Не скачалась база geosite.dat", 0 } } };
            ViewContext local{p, ui, withProfiles, pings, refreshing, apps, logs, empty, empty, query, empty, empty, empty, stats, live,
                              nullptr, &edit, VpnState::Stopped, false, false, false, false, false, false, false, 0,
                              ActNone, empty, editState, 0.f, 0.f, false};
            local.profiles = &statuses;
            ui.reset();
            p.begin(theme::background);
            routes.draw(local, D2D1::RectF(20, 20, 880, 1600));
            check(p.end(), "routing profiles render");
            bool toggles = false, remove = false, siteModes = false;
            for (const auto& zone : ui.zones) {
                toggles |= actionBase(zone.id) == ActProfileBase;
                remove |= actionBase(zone.id) == ActProfileDelete;
                siteModes |= zone.id == ActSiteModeBase || zone.id == ActSiteModeBase + 1;
                check(zone.rect.right <= 880.f, "profile controls stay inside");
            }
            check(toggles, "profiles can be switched");
            check(remove, "own profile can be deleted");
            check(!siteModes, "own site rules hidden while a profile decides");
        }
        // Экран трафика: пустое состояние и длинный список живых соединений
        app.settings.dns = RemoteDns::Custom;
        app.settings.customDnsUrl = "https://resolver.example:8443/profile-with-a-long-name/dns-query";
        context.editAction = ActCustomDnsField;
        for (float scroll : {300.f, 430.f, 600.f}) {
            context.scroll = scroll;
            ui.reset();
            p.begin(theme::background);
            settings.draw(context, compact);
            check(p.end(), "custom DoH editor renders at different scroll positions");
            for (const auto& zone : ui.zones) {
                check(zone.rect.top >= compact.top + p.dp(62.f) && zone.rect.bottom <= compact.bottom,
                      "custom DNS controls do not escape settings clipping");
            }
        }
        app.settings.dns = RemoteDns::Cloudflare;
        context.editAction = ActNone;

        ConnectionsView traffic;
        context.scroll = 0.f;
        context.vpn = VpnState::Stopped;
        ui.reset();
        p.begin(theme::background);
        traffic.draw(context, compact);
        check(p.end(), "traffic screen renders without connection");

        for (int i = 0; i < 60; ++i) {
            LiveConnection item;
            item.host = "site" + std::to_string(i) + ".example";
            item.process = "chrome.exe";
            item.route = i % 3 == 0 ? ConnectionRoute::Unknown : i % 2 ? ConnectionRoute::Vpn : ConnectionRoute::Direct;
            item.rule = i % 2 ? "final" : "rule_set";
            item.download = (long long)i * 4096;
            item.upload = (long long)i * 512;
            live.push_back(item);
        }
        context.vpn = VpnState::Running;
        for (float scroll : {0.f, 400.f, 1200.f}) {
            context.scroll = scroll;
            ui.reset();
            p.begin(theme::background);
            const float height = traffic.draw(context, compact);
            check(p.end(), "traffic list renders at multiple scroll positions");
            check(height > compact.bottom - compact.top, "long connection list scrolls");
        }
        context.vpn = VpnState::Stopped;
        context.scroll = 0.f;
        live.clear();

        // Журнал переключается между ядром и программой: обе раскладки должны рисоваться
        // и на пустом списке, и на длинном.
        SettingsView logCard;
        for (int source : { 0, 1 }) {
            context.logSource = source;
            for (int filled = 0; filled < 2; ++filled) {
                if (filled) {
                    for (int i = 0; i < 40; ++i) {
                        logs.push_back(L"12:00:0" + std::to_wstring(i % 10) + L"  строка журнала");
                    }
                }
                ui.reset();
                p.begin(theme::background);
                logCard.draw(context, compact);
                check(p.end(), "log card renders for both sources");
                logs.clear();
            }
        }
        context.logSource = 0;

        // Кнопки. Раньше ширины стояли числами в разметке, а скругление было
        // постоянным: на низкой кнопке дуги съедали больше высоты, чем есть, и выходил
        // кривой овал, а надпись то резалась многоточием, то болталась в пустоте.
        {
            struct Label { const wchar_t* text; const wchar_t* icon; float height; };
            const Label labels[] = {
                { L"Сохранить в файл", glyph::download, 42.f },
                { L"Восстановить", glyph::upload, 42.f },
                { L"Копировать", glyph::copy, 40.f },
                { L"Обновить", glyph::refresh, 40.f },
                { L"Файлы", glyph::folder, 40.f },
                { L"Добавить", glyph::add, 48.f },
                { L"Добавить с диска", glyph::folder, 48.f },
                { L"Вставить из буфера", glyph::paste, 52.f },
                { L"Ввести вручную", glyph::add, 52.f },
                { L"Добавить сервер", glyph::check, 50.f },
                { L"Проверить соединение", glyph::globe, 42.f },
                { L"Без прав", glyph::shield, 44.f },
                { L"Разработчик · claustrophobDev", nullptr, 44.f },
            };
            for (const Label& label : labels) {
                const float height = p.dp(label.height);
                const float width = w::buttonWidth(p, label.text, label.icon, height);
                // надпись целиком, иконка и поля по краям — всё внутри
                const float text = p.measure(label.text, Font::LabelLarge, 100000.f).width;
                const float icon = label.icon != nullptr ? p.dp(30.f) : 0.f;
                check(width >= text + icon + p.dp(24.f), "кнопка шире своей надписи");
                // таблетка, а не овал: две дуги по краям не шире самой кнопки
                check(width >= height, "кнопка не уже своей высоты");
            }
        }

        // Каждая тема рисует каждый экран: кнопка, нарисованная токенами, не может
        // пропасть в одной из тем. Атмосфера темы рисуется целиком, со всеми слоями,
        // и в движении, и замершей.
        {
            const auto wide = D2D1::RectF(20, 20, 880, 620);
            context.vpn = VpnState::Running;
            context.server = &app.servers.front();
            for (int t = 0; t < theme::paletteCount(); ++t) {
                check(theme::apply(theme::palette(t).key), "theme applies by its key");
                // в окне тема берётся из настроек, и экран настроек показывает её выбранной
                app.settings.theme = theme::palette(t).key;
                auto scene = atmosphere::make(theme::active().atmosphere);
                const bool animated = scene != nullptr;
                check(animated == (theme::active().atmosphere != theme::Atmosphere::None), "theme with atmosphere has a scene");
                // минута с лишним сцены: успевают пролететь мыши и проплыть привидение
                for (int frame = 0; frame < 2000 && scene; ++frame) scene->update(1.f / 30.f, p.size(), p.dp(1.f), .5f, true);
                check(!animated || scene->time() > 60.f, "atmosphere advances with time");
                context.time = scene ? scene->time() : 0.f;
                for (int page = 0; page < 6; ++page) {
                    const bool moving = page != 5;   // последний кадр — замершая атмосфера на главной
                    ui.reset();
                    p.begin(theme::background);
                    if (scene) scene->drawBack(p, p.size(), theme::success, 1.f, moving);
                    // раздел оформления в настройках лежит ниже первого экрана
                    context.scroll = page == 3 ? settings.sectionOffset(1) : 0.f;
                    switch (page) {
                    case 0: case 5: home.draw(context, wide); break;
                    case 1: view.draw(context, wide); break;
                    case 2: routes.draw(context, wide); break;
                    case 3: settings.draw(context, wide); break;
                    case 4: traffic.draw(context, wide); break;
                    }
                    if (scene) {
                        scene->drawFront(p, p.size(), moving);
                        scene->drawTitle(p, 300.f, 760.f, 5.f, 1.f);
                    }
                    check(p.end(), "every screen renders in every theme");
                    if (page != 3) continue;
                    int tiles = 0;
                    bool motion = false;
                    for (const auto& zone : ui.zones) {
                        if (zone.id >= ActThemeBase && zone.id < ActThemeBase + theme::paletteCount()) ++tiles;
                        motion |= zone.id == ActThemeMotion;
                        check(zone.rect.right <= wide.right, "appearance controls stay inside");
                    }
                    check(tiles == theme::paletteCount(), "settings offer every theme");
                    check(motion == animated, "motion switch only for animated themes");
                }
                if (!scene) continue;
                // окно тянут за край и меняют масштаб; без движения часы сцены стоят
                const float before = scene->time();
                scene->update(.1f, D2D1::SizeF(400.f, 300.f), 1.f, 0.f, false);
                check(scene->time() == before, "frozen atmosphere keeps its clock");
                scene->update(.1f, D2D1::SizeF(1600.f, 1000.f), 2.f, -1.f, true);
                check(scene->time() > before, "atmosphere resumes after resize");
                ui.reset();
                p.begin(theme::background);
                scene->drawBack(p, D2D1::SizeF(1600.f, 1000.f), theme::danger, 0.f, true);
                scene->drawFront(p, D2D1::SizeF(1600.f, 1000.f), true);
                check(p.end(), "atmosphere renders after resize");
            }
            context.time = 0.f;
            theme::apply("original");
            app.settings.theme = "original";
            context.scroll = 0.f;
            context.vpn = VpnState::Stopped;
            context.server = nullptr;
        }

        {
            SupportView support;
            support.open();
            for (int t = 0; t < theme::paletteCount(); ++t) {
                theme::apply(theme::palette(t).key);
                for (int asset = 0; asset < SupportView::assetCount; ++asset) {
                    support.click(ActSupportAssetBase + asset, nullptr);
                    ui.reset();
                    p.begin(theme::background);
                    const auto area = D2D1::RectF(0.f, 48.f, 760.f, 580.f);
                    support.draw(ui, area);
                    check(p.end(), "support renders each wallet in both themes");
                    int actions = 0;
                    for (const Zone& zone : ui.zones) {
                        if (!SupportView::isAction(zone.id)) continue;
                        ++actions;
                        const float x = (zone.rect.left + zone.rect.right) * .5f;
                        const float y = (zone.rect.top + zone.rect.bottom) * .5f;
                        check(ui.hitTest(x, y) == zone.id, "support controls take precedence over backdrop");
                    }
                    check(actions == SupportView::assetCount + 2, "all support controls are reachable");
                }
            }
            theme::apply("original");
            support.click(ActSupportClose, nullptr);
            check(!support.visible(), "support can be closed");
        }

        ui.hot = ActAutoConnect;
        check(ui.animate(1.f / 60.f, true), "hover requests animation frames");
        check(ui.hoverAmount(ActAutoConnect) > 0.f && ui.hoverAmount(ActAutoConnect) < 1.f,
              "hover interpolates instead of jumping");
        for (int i = 0; i < 100; ++i) ui.animate(1.f / 60.f, true);
        check(!ui.needsFrame, "settled UI stops requesting animation frames");
        ui.hot = ActNone;
        ui.animate(1.f / 60.f, false);
        check(ui.hoverAmount(ActAutoConnect) == 0.f && !ui.needsFrame, "reduced motion settles immediately");
        p.discard();
        check(p.create(window, 96), "render target can recover after discard");
    }
    DestroyWindow(window);
    CoUninitialize();
    std::printf("Render tests: %d failed\n", failed);
    return failed ? 1 : 0;
}
