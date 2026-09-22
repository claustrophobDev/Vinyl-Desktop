#include <windows.h>
#include <cmath>
#include <cstdio>

#include "ui/Painter.h"
#include "ui/Widgets.h"
#include "ui/views/ServersView.h"
#include "ui/views/ConnectionsView.h"
#include "ui/views/HomeView.h"
#include "ui/views/RoutesView.h"
#include "ui/views/SettingsView.h"

namespace {
int failed = 0;
void check(bool ok, const char* message) {
    if (!ok) { ++failed; std::printf("FAIL: %s\n", message); }
}
}

int main() {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    HWND window = CreateWindowExW(0, L"STATIC", L"Vinyl render test", WS_POPUP, 0, 0, 900, 640,
                                  nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!window) return 1;
    {
        Painter p;
        check(p.create(window, 96), "create render target");
        if (!p.ready()) return 1;
        const float normal = p.measure(L"Vinyl", Font::BodyLarge, 400).width;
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
                            0.f, 0.f, 0.f, 0.f, false};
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

        // Ширина и высота содержимого в минимальном окне 1000x720.
        // Проверяем реальные зоны действий во всех состояниях, без запуска VPN.
        const auto compact = D2D1::RectF(20, 20, 740, 630);
        HomeView home;
        for (const auto state : {VpnState::Stopped, VpnState::Starting, VpnState::Running,
                                 VpnState::Stopping, VpnState::Error}) {
            context.vpn = state;
            context.server = &app.servers.front();
            context.pointerX = 1.f;
            context.pointerY = -1.f;
            context.angle = 127.f;
            ui.reset();
            p.begin(theme::background);
            home.draw(context, compact);
            check(p.end(), "compact home state renders with transformed disc");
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
        // Экран трафика: пустое состояние и длинный список живых соединений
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
            item.outbound = i % 2 ? "proxy" : "direct";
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
