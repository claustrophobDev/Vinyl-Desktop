#include <windows.h>
#include <cmath>
#include <cstdio>

#include "ui/Painter.h"
#include "ui/Widgets.h"
#include "ui/views/ServersView.h"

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
        D2D1_RECT_F edit{};
        w::FieldEdit editState;
        ViewContext context{p, ui, app, pings, refreshing, apps, logs, empty, empty, query, stats, nullptr, &edit,
                            VpnState::Stopped, false, false, false, false, false,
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
        p.discard();
        check(p.create(window, 96), "render target can recover after discard");
    }
    DestroyWindow(window);
    CoUninitialize();
    std::printf("Render tests: %d failed\n", failed);
    return failed ? 1 : 0;
}
