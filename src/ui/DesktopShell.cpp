#include "ui/DesktopShell.h"

#include <algorithm>

#include "ui/Theme.h"
#include "ui/views/SupportView.h"

namespace desktop {
namespace {

using D2D1::Point2F;
using D2D1::RectF;

struct NavItem {
    const wchar_t* label;
    const wchar_t* icon;
};

const NavItem kNav[kTabCount] = {
    {L"Соединение", glyph::link},
    {L"Серверы", glyph::list},
    {L"Маршруты", glyph::routes},
    {L"Трафик", glyph::bolt},
    {L"Диагностика", glyph::diagnostics},
    {L"Инструменты", glyph::apps},
    {L"Настройки", glyph::settings},
};

void railItem(Ui& ui, D2D1_RECT_F bounds, const wchar_t* label, const wchar_t* icon, int id,
              bool compact, bool selected, const D2D1_COLOR_F& tint) {
    Painter& p = *ui.p;
    const bool hot = id != ActNone && ui.isHot(id);
    if (selected || hot) p.round(bounds, p.dp(8.f), selected ? theme::surfaceHigh : theme::surfaceTop);
    if (selected) {
        const auto marker = RectF(bounds.left, bounds.top + p.dp(8.f), bounds.left + p.dp(3.f), bounds.bottom - p.dp(8.f));
        p.round(marker, p.dp(1.5f), theme::accent);
    }
    const auto iconBox = compact ? bounds : RectF(bounds.left + p.dp(12.f), bounds.top, bounds.left + p.dp(34.f), bounds.bottom);
    p.text(icon, Font::Icon, iconBox, tint, Align::Center, VAlign::Middle);
    if (!compact) {
        p.text(label, Font::LabelLarge, RectF(bounds.left + p.dp(46.f), bounds.top, bounds.right - p.dp(7.f), bounds.bottom),
               hot || selected ? theme::text : theme::textSecond, Align::Left, VAlign::Middle);
    }
    ui.zone(bounds, id);
}

} // namespace

float sidebarWidth(const Painter& p, float windowWidth) {
    return p.dp(windowWidth < p.dp(940.f) ? 66.f : 198.f);
}

D2D1_RECT_F workspace(const Painter& p, D2D1_SIZE_F size) {
    const float margin = p.dp(size.width < p.dp(940.f) ? 19.f : 24.f);
    return RectF(sidebarWidth(p, size.width) + margin, titleHeight(p) + p.dp(24.f),
                 size.width - margin, size.height - p.dp(24.f));
}

float drawTitle(Ui& ui, D2D1_SIZE_F size, bool mini, bool pinned, bool maximized, bool stream,
                const wchar_t* runLabel) {
    Painter& p = *ui.p;
    const float height = titleHeight(p);
    p.rect(RectF(0, 0, size.width, height), theme::sidebar);
    p.line(Point2F(0, height - .5f), Point2F(size.width, height - .5f), theme::stroke());
    const auto axle = Point2F(p.dp(25.f), height * .5f);
    for (float radius : {p.dp(6.5f), p.dp(10.5f), p.dp(14.5f)}) {
        p.arc(axle, radius, -52.f, 104.f, theme::accent, p.dp(1.65f));
    }
    p.text(mini ? L"Vinyl Mini" : L"Vinyl", Font::TitleLarge,
           RectF(p.dp(49.f), 0, p.dp(148.f), height), theme::text, Align::Left, VAlign::Middle);
    if (stream) {
        p.text(L"Режим стрима", Font::LabelMedium, RectF(p.dp(147.f), 0, p.dp(278.f), height),
               theme::textMuted, Align::Left, VAlign::Middle);
    }

    const float buttonWidth = p.dp(44.f);
    const float dockRight = size.width - buttonWidth * 3.f - p.dp(10.f);
    float left = dockRight;
    if (mini) {
        w::circleButton(ui, Point2F(dockRight - p.dp(15.f), height * .5f), p.dp(14.f), glyph::pin, ActMiniPin,
                        pinned ? theme::accentBright : theme::textMuted, theme::surface);
    } else {
        const float searchWidth = p.dp(size.width >= p.dp(990.f) ? 240.f : 186.f);
        const auto search = RectF(dockRight - searchWidth, p.dp(7.f), dockRight, height - p.dp(7.f));
        p.round(search, p.dp(8.f), ui.isHot(ActCommand) ? theme::surfaceHover : theme::surface);
        p.roundBorder(search, p.dp(8.f), ui.isHot(ActCommand) ? theme::strokeStrong() : theme::stroke());
        p.text(glyph::search, Font::Icon, RectF(search.left + p.dp(9.f), search.top, search.left + p.dp(33.f), search.bottom),
               theme::textMuted, Align::Center, VAlign::Middle);
        p.text(L"Поиск", Font::BodyMedium, RectF(search.left + p.dp(40.f), search.top, search.right - p.dp(60.f), search.bottom),
               theme::textSecond, Align::Left, VAlign::Middle);
        const auto shortcut = RectF(search.right - p.dp(56.f), search.top + p.dp(5.f), search.right - p.dp(6.f), search.bottom - p.dp(5.f));
        p.round(shortcut, p.dp(5.f), theme::surfaceHigh);
        p.text(L"Ctrl+K", Font::LabelMedium, shortcut, theme::textMuted, Align::Center, VAlign::Middle);
        ui.zone(search, ActCommand);
        left = search.left;
        if (runLabel) {
            const float width = w::buttonWidth(p, runLabel, glyph::play, search.bottom - search.top);
            if (left - width > p.dp(160.f)) {
                const auto run = RectF(left - width - p.dp(8.f), search.top, left - p.dp(8.f), search.bottom);
                w::secondaryButton(ui, run, runLabel, glyph::play, ActRunOnce);
                left = run.left;
            }
        }
    }

    const struct { const wchar_t* icon; int id; } controls[] = {
        {glyph::close, ActCloseWindow},
        {mini || maximized ? glyph::restore : glyph::maximize, ActMaximize},
        {glyph::minimize, ActMinimize},
    };
    for (int i = 0; i < 3; ++i) {
        const float right = size.width - float(i) * buttonWidth;
        const auto bounds = RectF(right - buttonWidth, 0.f, right, height);
        if (ui.isHot(controls[i].id)) {
            p.round(w::inset(bounds, p.dp(4.f), p.dp(5.f)), p.dp(6.f),
                    i == 0 ? theme::closeBottom : theme::surfaceHigh);
        }
        p.text(controls[i].icon, Font::Icon, bounds, theme::textSecond, Align::Center, VAlign::Middle);
        ui.zone(bounds, controls[i].id);
    }
    return left;
}

void drawSidebar(Ui& ui, D2D1_SIZE_F size, Tab selected, bool updateAvailable, bool showPower,
                 bool powerEnabled, D2D1_COLOR_F connectionTint) {
    Painter& p = *ui.p;
    const float width = sidebarWidth(p, size.width);
    const bool compact = width < p.dp(100.f);
    const float top = titleHeight(p);
    p.rect(RectF(0, top, width, size.height), theme::sidebar);
    p.line(Point2F(width - .5f, top), Point2F(width - .5f, size.height), theme::stroke());

    const float inset = p.dp(8.f);
    const float step = std::clamp((size.height - top - p.dp(202.f)) / kTabCount, p.dp(28.f), p.dp(44.f));
    for (int i = 0; i < kTabCount; ++i) {
        const float y = top + p.dp(16.f) + float(i) * step;
        const auto row = RectF(inset, y, width - inset, y + step - p.dp(3.f));
        const bool active = i == static_cast<int>(selected);
        railItem(ui, row, kNav[i].label, kNav[i].icon, ActNavBase + i, compact, active,
                 active ? theme::accentBright : theme::textSecond);
        if (updateAvailable && i == static_cast<int>(Tab::Settings)) {
            p.circle(Point2F(row.right - p.dp(9.f), compact ? row.top + p.dp(8.f) : (row.top + row.bottom) * .5f),
                     p.dp(2.6f), theme::accent);
        }
    }
    const float footer = size.height - p.dp(57.f);
    const float supportTop = footer - p.dp(51.f);
    p.line(Point2F(p.dp(14.f), supportTop - p.dp(6.f)), Point2F(width - p.dp(14.f), supportTop - p.dp(6.f)), theme::stroke());
    if (showPower && size.height >= p.dp(445.f)) {
        railItem(ui, RectF(inset, supportTop - p.dp(46.f), width - inset, supportTop - p.dp(10.f)), L"Соединение VPN",
                 glyph::power, powerEnabled ? ActConnect : ActNone, compact, false, connectionTint);
    }
    SupportView::drawButton(ui, RectF(inset, supportTop, width - inset, footer - p.dp(8.f)), compact);
    railItem(ui, RectF(inset, footer, width - inset, size.height - p.dp(12.f)), L"Мини-режим",
             glyph::computer, ActMiniMode, compact, false, theme::textSecond);
}

} // namespace desktop
