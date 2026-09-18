#include "ui/views/HomeView.h"

#include "core/Text.h"
#include "ui/Format.h"
#include "ui/Theme.h"

#include <algorithm>
#include <cmath>

using w::alpha;
using w::mix;

namespace {

// столбики скорости под цифрой: сразу видно, ровно идет трафик или рывками
void sparkline(Painter& p, D2D1_RECT_F r, const float* data, int count, const D2D1_COLOR_F& tint) {
    float peak = 0.f;
    for (int i = 0; i < count; i++) peak = std::max(peak, data[i]);
    // пока трафика не было, рисовать нечего: ряд одинаковых точек выглядит как сломанная линейка
    if (peak <= 0.f) return;

    const float gap = p.dp(2.f);
    const float barWidth = std::max(p.dp(1.5f), (r.right - r.left - gap * (count - 1)) / count);
    const float height = r.bottom - r.top;
    const float floorH = p.dp(2.f);

    for (int i = 0; i < count; i++) {
        const float x = r.left + i * (barWidth + gap);
        if (x + barWidth > r.right + 0.5f) break;
        // свежие столбики ярче, старые уходят в фон
        const float age = (float)i / (float)(count - 1);
        float value = peak > 0.f ? data[i] / peak : 0.f;
        float h = std::max(floorH, value * height);
        D2D1_RECT_F bar = D2D1::RectF(x, r.bottom - h, x + barWidth, r.bottom);
        p.round(bar, barWidth / 2.f, alpha(tint, 0.10f + 0.55f * age * (value > 0.02f ? 1.f : 0.25f)));
    }
}

// короткая плашка с точкой: состояние читается быстрее, чем строчка текста
void statusPill(Painter& p, D2D1_POINT_2F leftCenter, const std::wstring& label, const D2D1_COLOR_F& color) {
    const float width = p.measure(label, Font::LabelMedium, 400.f).width + p.dp(34.f);
    const float height = p.dp(28.f);
    D2D1_RECT_F r = D2D1::RectF(leftCenter.x, leftCenter.y - height / 2.f,
                                leftCenter.x + width, leftCenter.y + height / 2.f);
    p.roundGradient(r, height / 2.f, alpha(color, 0.20f), alpha(color, 0.08f), Grad::Vertical);
    p.roundBorder(r, height / 2.f, alpha(color, 0.26f));

    D2D1_POINT_2F dot = D2D1::Point2F(r.left + p.dp(13.f), leftCenter.y);
    p.glow(dot, p.dp(9.f), color, 0.8f);
    p.circle(dot, p.dp(3.5f), color);
    p.text(label, Font::LabelMedium,
           D2D1::RectF(r.left + p.dp(22.f), r.top, r.right - p.dp(6.f), r.bottom),
           color, Align::Left, VAlign::Middle);
}

} // namespace

void HomeView::sample(const ViewContext& c) {
    const ULONGLONG now = GetTickCount64();
    if (sampledAt_ != 0 && now - sampledAt_ < 250) return;
    sampledAt_ = now;

    const bool active = c.vpn == VpnState::Running;
    for (int i = 0; i + 1 < kHistory; i++) {
        down_[i] = down_[i + 1];
        up_[i] = up_[i + 1];
    }
    down_[kHistory - 1] = active ? (float)c.stats.downSpeed() : 0.f;
    up_[kHistory - 1] = active ? (float)c.stats.upSpeed() : 0.f;
}

float HomeView::draw(ViewContext& c, D2D1_RECT_F area) {
    Painter& p = c.p;
    sample(c);

    const bool active = c.vpn == VpnState::Running;
    const bool busy = c.vpn == VpnState::Starting || c.vpn == VpnState::Stopping;
    const bool error = c.vpn == VpnState::Error;
    const auto color = statusColor(c.vpn);

    w::screenHeader(c.ui, D2D1::RectF(area.left, area.top, area.right, area.top + p.dp(52.f)),
                    L"Главная", L"Ваше подключение под контролем");

    const float gap = p.dp(14.f);
    D2D1_RECT_F serverCard = D2D1::RectF(area.left, area.bottom - p.dp(88.f), area.right, area.bottom);
    const float tileHeight = p.dp(98.f);
    const float tilesTop = serverCard.top - gap - tileHeight;
    const float tileWidth = (area.right - area.left - gap) / 2.f;
    drawTile(c, D2D1::RectF(area.left, tilesTop, area.left + tileWidth, tilesTop + tileHeight),
             glyph::download, L"Загрузка", active ? fmt::speed(c.stats.downSpeed()) : L"—",
             active ? fmt::bytes(c.stats.downTotal()) : L"", theme::success, down_);
    drawTile(c, D2D1::RectF(area.right - tileWidth, tilesTop, area.right, tilesTop + tileHeight),
             glyph::upload, L"Отдача", active ? fmt::speed(c.stats.upSpeed()) : L"—",
             active ? fmt::bytes(c.stats.upTotal()) : L"", theme::accentBright, up_);

    float heroBottom = tilesTop - p.dp(16.f);
    if (c.needReconnect && active) {
        D2D1_RECT_F banner = D2D1::RectF(area.left, heroBottom - p.dp(52.f), area.right, heroBottom);
        const bool hot = c.ui.isHot(ActReconnect);
        const float radius = p.dp(15.f);
        p.roundGradient(banner, radius, alpha(theme::warning, hot ? 0.22f : 0.15f),
                        alpha(theme::warning, 0.05f), Grad::Vertical);
        p.roundBorderGradient(banner, radius, alpha(theme::warning, hot ? 0.55f : 0.35f),
                              alpha(theme::warning, 0.08f), 1.f, Grad::Vertical);
        const float bcy = (banner.top + banner.bottom) / 2.f;
        p.text(glyph::refresh, Font::Icon,
               D2D1::RectF(banner.left + p.dp(14.f), bcy - p.dp(12.f), banner.left + p.dp(38.f), bcy + p.dp(12.f)),
               theme::warning, Align::Center, VAlign::Middle);
        p.text(L"Настройки изменились", Font::BodyLarge,
               D2D1::RectF(banner.left + p.dp(46.f), banner.top, banner.right - p.dp(160.f), banner.bottom),
               theme::text, Align::Left, VAlign::Middle);
        p.text(L"Переподключить", Font::LabelLarge,
               D2D1::RectF(banner.right - p.dp(160.f), banner.top, banner.right - p.dp(18.f), banner.bottom),
               hot ? theme::text : theme::warning, Align::Right, VAlign::Middle);
        c.ui.zone(banner, ActReconnect);
        heroBottom = banner.top - gap;
    }

    D2D1_RECT_F hero = D2D1::RectF(area.left, area.top + p.dp(64.f), area.right, heroBottom);
    w::card(c.ui, hero);
    p.pushClip(hero);

    const float width = hero.right - hero.left;
    const float height = hero.bottom - hero.top;
    const float radius = std::min(p.dp(172.f), std::min(width * 0.225f, (height - p.dp(44.f)) * 0.5f));
    D2D1_POINT_2F center = D2D1::Point2F(hero.left + width * 0.265f, (hero.top + hero.bottom) * 0.5f);

    // мягкий ореол за пластинкой, привязан к состоянию: выключенная почти не светится
    p.glow(center, radius * 2.1f, error ? theme::danger : theme::accentCool,
           error ? 0.22f : 0.06f + c.glow * 0.22f);
    drawDisc(c, center, radius);
    if (!busy) c.ui.zone(D2D1::RectF(center.x - radius, center.y - radius, center.x + radius, center.y + radius),
                         c.server ? ActConnect : ActServerCard);

    const float left = hero.left + width * 0.54f;
    const float right = hero.right - p.dp(28.f);
    const float top = hero.top + std::max(p.dp(22.f), (height - p.dp(244.f)) / 2.f);

    statusPill(p, D2D1::Point2F(left, top + p.dp(13.f)), statusText(c.vpn), color);

    std::wstring title = active ? L"Вы в сети" : busy ? L"Ещё мгновение" : error ? L"Попробуем снова" :
                         c.server ? L"Готов к работе" : L"Начнём с сервера";
    p.text(title, Font::Headline, D2D1::RectF(left, top + p.dp(38.f), right, top + p.dp(80.f)),
           theme::text, Align::Left, VAlign::Middle);
    if (active) {
        p.text(fmt::duration(c.stats.uptime()), Font::Display,
               D2D1::RectF(left, top + p.dp(76.f), right, top + p.dp(128.f)),
               theme::text, Align::Left, VAlign::Middle);
        // через какой сервер идем: флаг и название прямо под таймером
        if (c.server != nullptr) {
            w::flagAvatar(c.ui, D2D1::Point2F(left + p.dp(13.f), top + p.dp(146.f)), p.dp(10.f),
                          c.server->flag, false);
            p.text(text::wide(c.server->name), Font::BodyMedium,
                   D2D1::RectF(left + p.dp(34.f), top + p.dp(135.f), right, top + p.dp(157.f)),
                   theme::textSecond, Align::Left, VAlign::Middle);
        }
    } else {
        std::wstring hint = busy ? L"Настраиваем соединение" : error ? c.vpnError :
                            c.server ? L"Подключитесь одним нажатием" : L"Добавьте подписку или ключ доступа";
        p.text(hint, Font::BodyMedium, D2D1::RectF(left, top + p.dp(88.f), right, top + p.dp(116.f)),
               error ? theme::danger : theme::textSecond, Align::Left, VAlign::Middle);
        p.text(c.server ? text::wide(c.server->name) : L"Все серверы будут в одном месте", Font::BodyMedium,
               D2D1::RectF(left, top + p.dp(117.f), right, top + p.dp(145.f)),
               theme::textMuted, Align::Left, VAlign::Middle);
    }
    D2D1_RECT_F button = D2D1::RectF(left, top + p.dp(168.f), right, top + p.dp(222.f));
    w::primaryButton(c.ui, button, busy ? L"Подождите…" : active ? L"Отключить" :
                     c.server ? L"Подключиться" : L"Добавить сервер", c.server ? glyph::power : glyph::add,
                     c.server ? ActConnect : ActServerCard, !busy);
    p.popClip();

    drawServerCard(c, serverCard);
    return 0.f;
}

void HomeView::drawDisc(ViewContext& c, D2D1_POINT_2F center, float radius) {
    Painter& p = c.p;
    const bool error = c.vpn == VpnState::Error;
    const float g = c.glow;
    radius *= 1.f + c.discHover * 0.02f - (c.ui.isPressed(ActConnect) ? 0.014f : 0.f);

    // тень под пластинкой, иначе она выглядит наклейкой на карточке
    p.shadow(D2D1::RectF(center.x - radius, center.y - radius, center.x + radius, center.y + radius),
             radius, p.dp(26.f), 0.55f, p.dp(8.f));

    // Сам винил: сверху чуть светлее, к низу почти черный. Когда туннель поднят,
    // пластинка заметно теплеет - по одному взгляду понятно, что вкл.
    p.circleGradient(center, radius,
                     mix(D2D1::ColorF(0x1E1B2B), D2D1::ColorF(0x2E2550), g),
                     mix(D2D1::ColorF(0x040308), D2D1::ColorF(0x0A0715), g));

    // дорожки. каждая четвертая ярче, от этого пластинка выглядит нарезанной, а не полосатой
    float grooveR = radius * 0.44f;
    int index = 0;
    while (grooveR < radius * 0.965f) {
        const float a = (index % 4 == 0) ? 0.075f : 0.030f;
        p.ring(center, grooveR, D2D1::ColorF(0xFFFFFF, a), 0.8f);
        grooveR += radius * 0.025f;
        index++;
    }

    // Блики по дорожкам. Широкие дуги складывались в заметную полосу-кляксу, поэтому
    // берем два тонких глянцевых отсвета: они едут вместе с вращением и по ним видно,
    // что пластинка крутится. На выключенной их почти нет.
    const float shine = 0.025f + 0.075f * g + c.discHover * 0.025f;
    p.arc(center, radius * 0.61f, c.angle - 26.f, 52.f, D2D1::ColorF(0xFFFFFF, shine), radius * 0.05f);
    p.arc(center, radius * 0.87f, c.angle - 18.f, 40.f, D2D1::ColorF(0xFFFFFF, shine * 0.75f), radius * 0.04f);
    p.arc(center, radius * 0.74f, c.angle + 156.f, 34.f, D2D1::ColorF(0xFFFFFF, shine * 0.45f), radius * 0.04f);

    // кромка
    p.ring(center, radius - 0.75f, D2D1::ColorF(0xFFFFFF, 0.13f), 1.5f);
    p.arc(center, radius - 0.75f, 200.f, 140.f, D2D1::ColorF(0x000000, 0.35f), 1.5f);

    // цветная дуга состояния
    const D2D1_COLOR_F arcColor = error ? alpha(theme::danger, 0.55f)
                                        : alpha(theme::accentBright, 0.16f + 0.48f * g);
    p.arc(center, radius * 0.8f, c.angle - 65.f, 48.f, arcColor, p.dp(1.6f));
    p.arc(center, radius * 0.62f, c.angle + 150.f, 26.f,
          alpha(D2D1::ColorF(0xFFFFFF), 0.06f + 0.14f * g), p.dp(1.3f));

    // наклейка по центру
    const float label = radius * 0.40f;
    p.circleGradient(center, label,
                     mix(D2D1::ColorF(0x2A2440), theme::accentDeep, g * 0.55f),
                     mix(D2D1::ColorF(0x14111F), theme::accentDeep, g * 0.20f));
    const D2D1_COLOR_F ringColor = error ? alpha(theme::danger, 0.6f)
                                         : alpha(theme::accentBright, 0.12f + 0.55f * g);
    p.ring(center, label - 0.75f, ringColor, 1.2f);
    p.arc(center, label - 0.75f, 205.f, 130.f, D2D1::ColorF(0x000000, 0.25f), 1.2f);

    // дырку рисуем до надписи, иначе она перечеркивает буквы
    p.circle(center, radius * 0.055f, theme::backgroundDeep);
    p.ring(center, radius * 0.055f, D2D1::ColorF(0xFFFFFF, 0.14f), 1.0f);

    const D2D1_COLOR_F markColor = alpha(theme::text, 0.45f + 0.45f * g);
    p.text(L"VINYL", Font::LabelSmall,
           D2D1::RectF(center.x - label, center.y - label * 0.76f, center.x + label, center.y - label * 0.20f),
           markColor, Align::Center, VAlign::Middle);
    p.roundGradient(D2D1::RectF(center.x - label * 0.34f, center.y + label * 0.38f,
                                center.x + label * 0.34f, center.y + label * 0.38f + p.dp(1.f)),
                    0.f, alpha(D2D1::ColorF(0xFFFFFF), 0.f),
                    alpha(D2D1::ColorF(0xFFFFFF), 0.10f + 0.16f * g), Grad::Horizontal);
}

void HomeView::drawTile(ViewContext& c, D2D1_RECT_F r, const wchar_t* icon, const std::wstring& label,
                        const std::wstring& value, const std::wstring& total, const D2D1_COLOR_F& tint,
                        const float* history) {
    Painter& p = c.p;
    w::card(c.ui, r);

    float peak = 0.f;
    for (int i = 0; i < kHistory; i++) peak = std::max(peak, history[i]);
    // без графика текст поднимаем к середине, иначе под ним зияет пустая половина плитки
    const float top = peak > 0.f ? r.top + p.dp(16.f) : (r.top + r.bottom) / 2.f - p.dp(28.f);

    w::iconTile(c.ui, D2D1::RectF(r.left + p.dp(18.f), top, r.left + p.dp(54.f), top + p.dp(36.f)), icon, tint);

    const float left = r.left + p.dp(66.f);
    p.text(label, Font::LabelMedium,
           D2D1::RectF(left, top - p.dp(1.f), r.right - p.dp(16.f), top + p.dp(15.f)),
           theme::textMuted, Align::Left, VAlign::Middle);
    p.text(value, Font::TitleLarge,
           D2D1::RectF(left, top + p.dp(15.f), r.right - p.dp(16.f), top + p.dp(41.f)),
           theme::text, Align::Left, VAlign::Middle);
    p.text(total.empty() ? L"пока нет трафика" : L"всего " + total, Font::BodyMedium,
           D2D1::RectF(left, top + p.dp(41.f), r.right - p.dp(16.f), top + p.dp(59.f)),
           theme::textMuted, Align::Left, VAlign::Middle);

    if (peak > 0.f) {
        D2D1_RECT_F chart = D2D1::RectF(left, r.bottom - p.dp(30.f), r.right - p.dp(18.f), r.bottom - p.dp(12.f));
        if (chart.right > chart.left + p.dp(40.f)) sparkline(p, chart, history, kHistory, tint);
    }
}

void HomeView::drawServerCard(ViewContext& c, D2D1_RECT_F r) {
    Painter& p = c.p;
    w::cardButton(c.ui, r, ActServerCard);
    const float cy = (r.top + r.bottom) / 2.f;
    const bool hot = c.ui.isHot(ActServerCard);

    if (c.server == nullptr) {
        p.circleGradient(D2D1::Point2F(r.left + p.dp(40.f), cy), p.dp(22.f),
                         alpha(theme::accent, 0.28f), alpha(theme::accentDeep, 0.12f));
        p.ring(D2D1::Point2F(r.left + p.dp(40.f), cy), p.dp(21.5f), alpha(theme::accent, 0.35f));
        p.text(glyph::add, Font::Icon,
               D2D1::RectF(r.left + p.dp(18.f), cy - p.dp(22.f), r.left + p.dp(62.f), cy + p.dp(22.f)),
               theme::accentBright, Align::Center, VAlign::Middle);
        p.text(L"Добавьте сервер", Font::TitleMedium,
               D2D1::RectF(r.left + p.dp(76.f), r.top + p.dp(16.f), r.right, cy + p.dp(2.f)),
               theme::text, Align::Left, VAlign::Bottom);
        p.text(L"Подписка или ключ из буфера обмена", Font::BodyMedium,
               D2D1::RectF(r.left + p.dp(76.f), cy + p.dp(2.f), r.right, r.bottom),
               theme::textMuted, Align::Left, VAlign::Top);
        return;
    }

    const Server& server = *c.server;
    w::flagAvatar(c.ui, D2D1::Point2F(r.left + p.dp(40.f), cy), p.dp(18.f), server.flag, false);

    std::wstring subtitle = text::wide(std::string(protocolLabel(server.protocol)) + " · " + server.host);
    if (c.state.selectedId == kAutoServerId) subtitle = L"Автовыбор · " + subtitle;

    p.text(text::wide(server.name), Font::TitleMedium,
           D2D1::RectF(r.left + p.dp(78.f), r.top + p.dp(16.f), r.right - p.dp(130.f), cy + p.dp(2.f)),
           theme::text, Align::Left, VAlign::Bottom);
    p.text(subtitle, Font::BodyMedium,
           D2D1::RectF(r.left + p.dp(78.f), cy + p.dp(2.f), r.right - p.dp(130.f), r.bottom),
           theme::textMuted, Align::Left, VAlign::Top);

    auto it = c.pings.find(server.id);
    w::pingBadge(c.ui, D2D1::Point2F(r.right - p.dp(48.f), cy), it == c.pings.end() ? 0 : it->second);
    p.text(glyph::chevron, Font::Icon,
           D2D1::RectF(r.right - p.dp(38.f), r.top, r.right - p.dp(14.f), r.bottom),
           hot ? theme::textSecond : theme::textMuted, Align::Center, VAlign::Middle);
}
