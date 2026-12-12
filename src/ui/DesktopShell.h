#pragma once

#include "ui/Actions.h"
#include "ui/Widgets.h"

enum class Tab { Home, Servers, Routes, Connections, Diagnostics, Tools, Settings };
inline constexpr int kTabCount = static_cast<int>(Tab::Settings) + 1;
inline constexpr int tabAction(Tab tab) { return ActNavBase + static_cast<int>(tab); }

namespace desktop {

inline float headerInset(const Painter& p, Tab tab) {
    return p.dp(tab == Tab::Servers ? 190.f : tab == Tab::Settings ? 110.f : 62.f);
}
inline float titleHeight(const Painter& p) { return p.dp(46.f); }
float sidebarWidth(const Painter& p, float windowWidth);
D2D1_RECT_F workspace(const Painter& p, D2D1_SIZE_F size);

float drawTitle(Ui& ui, D2D1_SIZE_F size, bool mini, bool pinned, bool maximized, bool stream,
                const wchar_t* runLabel);
void drawSidebar(Ui& ui, D2D1_SIZE_F size, Tab selected, bool updateAvailable, bool showPower,
                 bool powerEnabled, D2D1_COLOR_F connectionTint);

} // namespace desktop
