#include "ui/views/HomeView.h"

#include "core/Text.h"
#include "ui/Format.h"
#include "ui/Theme.h"

#include <algorithm>

using w::alpha;

float HomeView::draw(ViewContext& c, D2D1_RECT_F area) {
    Painter& p = c.p;
    const bool active = c.vpn == VpnState::Running;
    const bool busy = c.vpn == VpnState::Starting || c.vpn == VpnState::Stopping;
    const bool error = c.vpn == VpnState::Error;
    const auto color = statusColor(c.vpn);

    w::screenHeader(c.ui, D2D1::RectF(area.left, area.top, area.right, area.top + p.dp(52.f)),
                    L"Главная", L"Ваше подключение под контролем");

    const float gap = p.dp(12.f);
    D2D1_RECT_F serverCard = D2D1::RectF(area.left, area.bottom - p.dp(86.f), area.right, area.bottom);
    const float tilesTop = serverCard.top - gap - p.dp(90.f);
    const float tileWidth = (area.right - area.left - gap) / 2.f;
    drawTile(c, D2D1::RectF(area.left, tilesTop, area.left + tileWidth, tilesTop + p.dp(90.f)),
             glyph::download, L"Загрузка", active ? fmt::speed(c.stats.downSpeed()) : L"—",
             active ? fmt::bytes(c.stats.downTotal()) : L"", theme::success);
    drawTile(c, D2D1::RectF(area.right - tileWidth, tilesTop, area.right, tilesTop + p.dp(90.f)),
             glyph::upload, L"Отдача", active ? fmt::speed(c.stats.upSpeed()) : L"—",
             active ? fmt::bytes(c.stats.upTotal()) : L"", theme::accentBright);

    float heroBottom = tilesTop - p.dp(16.f);
    if (c.needReconnect && active) {
        D2D1_RECT_F banner = D2D1::RectF(area.left, heroBottom - p.dp(48.f), area.right, heroBottom);
        p.round(banner, p.dp(14.f), theme::accentSoft());
        p.roundBorder(banner, p.dp(14.f), alpha(theme::accent, 0.25f));
        p.text(L"Настройки изменились", Font::BodyLarge,
               D2D1::RectF(banner.left + p.dp(18.f), banner.top, banner.right - p.dp(150.f), banner.bottom),
               theme::text, Align::Left, VAlign::Middle);
        p.text(L"Переподключить", Font::LabelLarge,
               D2D1::RectF(banner.right - p.dp(150.f), banner.top, banner.right - p.dp(18.f), banner.bottom),
               theme::accentBright, Align::Right, VAlign::Middle);
        c.ui.zone(banner, ActReconnect);
        heroBottom = banner.top - gap;
    }

    D2D1_RECT_F hero = D2D1::RectF(area.left, area.top + p.dp(62.f), area.right, heroBottom);
    w::card(c.ui, hero);
    p.pushClip(hero);
    const float width = hero.right - hero.left;
    const float height = hero.bottom - hero.top;
    const float radius = std::min(p.dp(166.f), std::min(width * 0.225f, (height - p.dp(48.f)) * 0.5f));
    D2D1_POINT_2F center = D2D1::Point2F(hero.left + width * 0.265f, (hero.top + hero.bottom) * 0.5f);
    drawDisc(c, center, radius);
    if (!busy) c.ui.zone(D2D1::RectF(center.x - radius, center.y - radius, center.x + radius, center.y + radius),
                         c.server ? ActConnect : ActServerCard);

    const float left = hero.left + width * 0.54f;
    const float right = hero.right - p.dp(26.f);
    const float top = hero.top + std::max(p.dp(20.f), (height - p.dp(230.f)) / 2.f);
    const std::wstring status = statusText(c.vpn);
    p.circle(D2D1::Point2F(left + p.dp(4.f), top + p.dp(10.f)), p.dp(4.f), color);
    p.text(status, Font::LabelMedium,
           D2D1::RectF(left + p.dp(18.f), top, right, top + p.dp(22.f)), color, Align::Left, VAlign::Middle);

    std::wstring title = active ? L"Вы в сети" : busy ? L"Ещё мгновение" : error ? L"Попробуем снова" :
                         c.server ? L"Готов к работе" : L"Начнём с сервера";
    p.text(title, Font::Headline, D2D1::RectF(left, top + p.dp(36.f), right, top + p.dp(76.f)),
           theme::text, Align::Left, VAlign::Middle);
    if (active) {
        p.text(fmt::duration(c.stats.uptime()), Font::Display,
               D2D1::RectF(left, top + p.dp(80.f), right, top + p.dp(140.f)),
               theme::text, Align::Left, VAlign::Middle);
    } else {
        std::wstring hint = busy ? L"Настраиваем соединение" : error ? c.vpnError :
                            c.server ? L"Подключитесь одним нажатием" : L"Добавьте подписку или ключ доступа";
        p.text(hint, Font::BodyMedium, D2D1::RectF(left, top + p.dp(84.f), right, top + p.dp(112.f)),
               error ? theme::danger : theme::textSecond, Align::Left, VAlign::Middle);
        p.text(c.server ? text::wide(c.server->name) : L"Все серверы будут в одном месте", Font::BodyMedium,
               D2D1::RectF(left, top + p.dp(113.f), right, top + p.dp(141.f)),
               theme::textMuted, Align::Left, VAlign::Middle);
    }
    D2D1_RECT_F button = D2D1::RectF(left, top + p.dp(158.f), right, top + p.dp(212.f));
    w::primaryButton(c.ui, button, busy ? L"Подождите…" : active ? L"Отключить" :
                     c.server ? L"Подключиться" : L"Добавить сервер", c.server ? glyph::power : glyph::add,
                     c.server ? ActConnect : ActServerCard, !busy);
    p.popClip();

    drawServerCard(c, serverCard);
    return 0.f;
}
void HomeView::drawDisc(ViewContext& c, D2D1_POINT_2F center, float radius) {
    Painter& p = c.p;
    bool error = c.vpn == VpnState::Error;
    float g = c.glow;
    radius *= 1.f + c.discHover * 0.018f - (c.ui.isPressed(ActConnect) ? 0.012f : 0.f);

    p.glow(center, radius * 1.5f, error ? theme::danger : theme::accent,
           error ? 0.28f : 0.12f + g * 0.5f + c.discHover * 0.10f);
    p.circleGradient(center, radius, D2D1::ColorF(0x1C1A26), D2D1::ColorF(0x050409));

    float grooveR = radius * 0.44f;
    int index = 0;
    while (grooveR < radius * 0.965f) {
        float a = (index % 4 == 0) ? 0.075f : 0.032f;
        p.ring(center, grooveR, D2D1::ColorF(0xFFFFFF, a), 0.8f);
        grooveR += radius * 0.025f;
        index++;
    }
    p.ring(center, radius - 0.75f, D2D1::ColorF(0xFFFFFF, 0.10f), 1.5f);

    // по этой дуге и видно что пластинка крутится
    D2D1_COLOR_F arcColor = error ? alpha(theme::danger, 0.5f)
                                  : alpha(theme::accentBright, 0.18f + 0.4f * g);
    p.arc(center, radius * 0.8f, c.angle - 65.f, 48.f, arcColor, 1.4f);
    p.arc(center, radius * 0.62f, c.angle + 150.f, 26.f,
          alpha(D2D1::ColorF(0xFFFFFF), 0.06f + 0.12f * g), 1.2f);

    float label = radius * 0.40f;
    p.circleGradient(center, label,
                     D2D1::ColorF(0.17f + 0.09f * g, 0.14f + 0.03f * g, 0.24f + 0.26f * g),
                     D2D1::ColorF(0.09f, 0.08f, 0.14f + 0.09f * g));
    D2D1_COLOR_F ringColor = error ? alpha(theme::danger, 0.6f)
                                   : D2D1::ColorF(theme::accentBright.r, theme::accentBright.g,
                                                  theme::accentBright.b, 0.10f + 0.55f * g);
    p.ring(center, label - 0.75f, ringColor, 1.0f);

    // дырку рисуем до надписи, иначе она перечеркивает буквы
    p.circle(center, radius * 0.055f, theme::background);
    p.ring(center, radius * 0.055f, D2D1::ColorF(0xFFFFFF, 0.12f), 1.0f);

    D2D1_COLOR_F markColor = D2D1::ColorF(theme::text.r, theme::text.g, theme::text.b, 0.45f + 0.45f * g);
    p.text(L"V I N Y L", Font::LabelSmall,
           D2D1::RectF(center.x - label, center.y - label * 0.74f, center.x + label, center.y - label * 0.18f),
           markColor, Align::Center, VAlign::Middle);
    p.line(D2D1::Point2F(center.x - label * 0.34f, center.y + label * 0.40f),
           D2D1::Point2F(center.x + label * 0.34f, center.y + label * 0.40f),
           D2D1::ColorF(0xFFFFFF, 0.06f + 0.10f * g), 1.0f);
}

void HomeView::drawTile(ViewContext& c, D2D1_RECT_F r, const wchar_t* icon, const std::wstring& label,
                        const std::wstring& value, const std::wstring& total, const D2D1_COLOR_F& tint) {
    Painter& p = c.p;
    w::card(c.ui, r);

    float cy = (r.top + r.bottom) / 2.f;
    p.circle(D2D1::Point2F(r.left + p.dp(32.f), cy), p.dp(16.f), alpha(tint, 0.12f));
    p.text(icon, Font::Icon,
           D2D1::RectF(r.left + p.dp(16.f), cy - p.dp(16.f), r.left + p.dp(48.f), cy + p.dp(16.f)),
           tint, Align::Center, VAlign::Middle);

    float left = r.left + p.dp(60.f);
    p.text(label, Font::LabelMedium,
           D2D1::RectF(left, r.top + p.dp(14.f), r.right - p.dp(12.f), r.top + p.dp(32.f)),
           theme::textMuted, Align::Left, VAlign::Middle);
    p.text(value, Font::TitleMedium,
           D2D1::RectF(left, r.top + p.dp(32.f), r.right - p.dp(12.f), r.top + p.dp(54.f)),
           theme::text, Align::Left, VAlign::Middle);
    if (!total.empty()) {
        p.text(L"всего " + total, Font::BodyMedium,
               D2D1::RectF(left, r.top + p.dp(52.f), r.right - p.dp(12.f), r.bottom - p.dp(8.f)),
               theme::textMuted, Align::Left, VAlign::Middle);
    }
}

void HomeView::drawServerCard(ViewContext& c, D2D1_RECT_F r) {
    Painter& p = c.p;
    w::cardButton(c.ui, r, ActServerCard);
    float cy = (r.top + r.bottom) / 2.f;

    if (c.server == nullptr) {
        p.circle(D2D1::Point2F(r.left + p.dp(38.f), cy), p.dp(22.f), theme::accentSoft());
        p.text(glyph::add, Font::Icon,
               D2D1::RectF(r.left + p.dp(16.f), cy - p.dp(22.f), r.left + p.dp(60.f), cy + p.dp(22.f)),
               theme::accentBright, Align::Center, VAlign::Middle);
        p.text(L"Добавьте сервер", Font::TitleMedium,
               D2D1::RectF(r.left + p.dp(72.f), r.top + p.dp(16.f), r.right, cy + p.dp(2.f)),
               theme::text, Align::Left, VAlign::Bottom);
        p.text(L"Подписка или ключ из буфера обмена", Font::BodyMedium,
               D2D1::RectF(r.left + p.dp(72.f), cy + p.dp(2.f), r.right, r.bottom),
               theme::textMuted, Align::Left, VAlign::Top);
        return;
    }

    const Server& server = *c.server;
    w::flagAvatar(c.ui, D2D1::Point2F(r.left + p.dp(38.f), cy), p.dp(18.f), server.flag, false);

    std::wstring subtitle = text::wide(std::string(protocolLabel(server.protocol)) + " · " + server.host);
    if (c.state.selectedId == kAutoServerId) subtitle = L"Автовыбор · " + subtitle;

    p.text(text::wide(server.name), Font::TitleMedium,
           D2D1::RectF(r.left + p.dp(72.f), r.top + p.dp(16.f), r.right - p.dp(120.f), cy + p.dp(2.f)),
           theme::text, Align::Left, VAlign::Bottom);
    p.text(subtitle, Font::BodyMedium,
           D2D1::RectF(r.left + p.dp(72.f), cy + p.dp(2.f), r.right - p.dp(120.f), r.bottom),
           theme::textMuted, Align::Left, VAlign::Top);

    auto it = c.pings.find(server.id);
    w::pingBadge(c.ui, D2D1::Point2F(r.right - p.dp(46.f), cy), it == c.pings.end() ? 0 : it->second);
    p.text(glyph::chevron, Font::Icon,
           D2D1::RectF(r.right - p.dp(36.f), r.top, r.right - p.dp(12.f), r.bottom),
           theme::textMuted, Align::Center, VAlign::Middle);
}
