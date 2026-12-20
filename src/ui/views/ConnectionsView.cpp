#include "ui/views/ConnectionsView.h"

#include "core/Text.h"
#include "ui/Format.h"

#include <algorithm>
#include <cmath>

using w::alpha;

namespace {

const float kRowHeight = 54.f;

// "final" и "rule_set" человеку ничего не говорят, переводим на понятное.
// Ядро отдаёт правило вместе с условием, например "rule_set=geosite-ru => route(direct)",
// поэтому смотрим на начало строки.
std::wstring reasonOf(const LiveConnection& item) {
    if (item.route == ConnectionRoute::Unknown) return {};
    const std::string& rule = item.rule;
    auto starts = [&rule](const char* prefix) { return rule.rfind(prefix, 0) == 0; };
    if (rule.empty() || starts("final")) return item.route == ConnectionRoute::Vpn ? L"по умолчанию" : L"мимо VPN";
    if (rule.find("bank") != std::string::npos || rule.find("gov-ru") != std::string::npos) return L"банки и госуслуги";
    if (starts("rule_set") && rule.find("profile-") != std::string::npos) return L"профиль провайдера";
    if (starts("rule_set")) return L"российские сайты";
    if (starts("domain_suffix") && rule.find("yamiko.ru") != std::string::npos) return L"yamiko.ru всегда через VPN";
    if (starts("domain_suffix") || starts("domain")) return L"свой список сайтов";
    if (starts("process_name") || starts("process_path")) return L"правило программы";
    if (starts("ip_is_private")) return L"локальная сеть";
    return text::wide(rule.size() > 40 ? rule.substr(0, 40) + "…" : rule);
}

} // namespace

float ConnectionsView::draw(ViewContext& c, D2D1_RECT_F area) {
    Painter& p = c.p;
    w::screenHeader(c.ui, D2D1::RectF(area.left, area.top, area.right, area.top + p.dp(52.f)),
                    L"Трафик", L"Активные соединения и их маршруты");

    D2D1_RECT_F list = D2D1::RectF(area.left, area.top + p.dp(62.f), area.right, area.bottom);
    p.pushClip(list);
    const float dy = -c.scroll;
    p.offset(0.f, dy);
    c.ui.offsetY = dy;

    float y = list.top;
    const float width = list.right - list.left;

    if (c.vpn != VpnState::Running) {
        y = drawEmpty(c, list, y, width, L"Подключитесь, чтобы увидеть трафик");
    } else if (c.connections.empty()) {
        y = drawEmpty(c, list, y, width, L"Пока тихо: ни одного активного соединения");
    } else {
        y = drawSummary(c, list, y, width);
        y = drawList(c, list, y, width);
    }

    const float contentHeight = y - list.top + p.dp(24.f);
    p.resetOffset();
    c.ui.offsetY = 0.f;
    p.popClip();
    w::scrollbar(c.ui, list, contentHeight, c.scroll);
    return contentHeight;
}

float ConnectionsView::drawEmpty(ViewContext& c, D2D1_RECT_F list, float y, float width, const wchar_t* text) {
    Painter& p = c.p;
    const D2D1_RECT_F card = D2D1::RectF(list.left, y, list.left + width, y + p.dp(148.f));
    w::card(c.ui, card);
    const float cy = (card.top + card.bottom) * .5f;
    p.text(glyph::routes, Font::Icon,
           D2D1::RectF(card.left, cy - p.dp(34.f), card.right, cy - p.dp(6.f)),
           theme::textMuted, Align::Center, VAlign::Middle);
    p.text(text, Font::BodyLarge,
           D2D1::RectF(card.left + p.dp(24.f), cy + p.dp(4.f), card.right - p.dp(24.f), cy + p.dp(32.f)),
           theme::textSecond, Align::Center, VAlign::Middle);
    return card.bottom + p.dp(24.f);
}

float ConnectionsView::drawSummary(ViewContext& c, D2D1_RECT_F list, float y, float width) {
    Painter& p = c.p;
    size_t tunnelled = 0;
    size_t direct = 0;
    size_t unknown = 0;
    for (const LiveConnection& item : c.connections) {
        if (item.route == ConnectionRoute::Vpn) ++tunnelled;
        else if (item.route == ConnectionRoute::Direct) ++direct;
        else ++unknown;
    }

    const float cell = width / 4.f;
    const float height = p.dp(78.f);
    const auto band = D2D1::RectF(list.left, y, list.left + width, y + height);
    w::card(c.ui, band);
    const struct { const wchar_t* label; size_t count; D2D1_COLOR_F tint; } values[] = {
        {L"Активные", c.connections.size(), theme::text},
        {L"Через VPN", tunnelled, theme::accentBright},
        {L"Напрямую", direct, theme::direct},
        {L"Не определён", unknown, theme::textSecond},
    };
    for (int i = 0; i < 4; ++i) {
        const float x = band.left + cell * float(i);
        if (i) p.line(D2D1::Point2F(x, y + p.dp(12.f)), D2D1::Point2F(x, band.bottom - p.dp(12.f)), theme::stroke());
        p.text(values[i].label, Font::LabelMedium,
               D2D1::RectF(x + p.dp(15.f), y + p.dp(12.f), x + cell, y + p.dp(33.f)), theme::textMuted);
        p.text(std::to_wstring(values[i].count), Font::TitleLarge,
               D2D1::RectF(x + p.dp(15.f), y + p.dp(34.f), x + cell, band.bottom - p.dp(8.f)), values[i].tint);
    }
    return band.bottom + p.dp(17.f);
}

float ConnectionsView::drawList(ViewContext& c, D2D1_RECT_F list, float y, float width) {
    Painter& p = c.p;
    const float rowH = p.dp(kRowHeight);
    const float right = list.left + width - p.dp(10.f);
    const float left = list.left;
    const auto header = D2D1::RectF(left, y, right, y + p.dp(33.f));
    p.round(header, p.dp(7.f), theme::surfaceHigh);
    const bool wide = width >= p.dp(620.f);
    const float received = right - p.dp(wide ? 176.f : 96.f);
    const float sent = right - p.dp(wide ? 90.f : 96.f);
    const float routeLeft = received - p.dp(126.f);
    const auto label = [&](const wchar_t* title, float a, float b, Align align = Align::Left) {
        p.text(title, Font::LabelMedium, D2D1::RectF(a, header.top, b, header.bottom),
               theme::textMuted, align, VAlign::Middle);
    };
    label(L"Хост / программа", left + p.dp(13.f), routeLeft);
    label(L"Путь", routeLeft, received);
    if (wide) {
        label(L"↓ Загрузка", received, sent - p.dp(12.f), Align::Right);
        label(L"↑ Отдача", sent, right - p.dp(12.f), Align::Right);
    } else label(L"Объём", received, right - p.dp(12.f), Align::Right);

    const float start = header.bottom + p.dp(3.f);
    const float bottom = start + rowH * c.connections.size();
    p.rect(D2D1::RectF(left, start, right, bottom), alpha(theme::surface, .89f));
    const auto first = static_cast<size_t>(std::max(0.f, std::floor((list.top - c.ui.offsetY - start) / rowH)));
    const auto end = std::min(c.connections.size(), static_cast<size_t>(
        std::max(0.f, std::ceil((list.bottom - c.ui.offsetY - start) / rowH))));
    for (size_t i = first; i < end; ++i) {
        const auto& item = c.connections[i];
        const float top = start + rowH * i;
        const auto row = D2D1::RectF(left, top, right, top + rowH);
        const float cy = (row.top + row.bottom) * .5f;
        const bool viaVpn = item.route == ConnectionRoute::Vpn;
        const bool direct = item.route == ConnectionRoute::Direct;
        const auto tint = viaVpn ? theme::accentBright : direct ? theme::direct : theme::textMuted;
        const wchar_t* route = viaVpn ? L"VPN" : direct ? L"Напрямую" : L"Не определён";
        const int id = ActConnectionBase + static_cast<int>(i);
        const float hover = c.ui.hoverAmount(id);
        if (hover > 0.f) p.round(w::inset(row, p.dp(8.f), p.dp(3.f)), p.dp(12.f), alpha(theme::text, 0.045f * hover));
        c.ui.zone(row, id);

        const float dot = row.left + p.dp(14.f);
        p.circle(D2D1::Point2F(dot, cy), p.dp(3.f), tint);
        p.text(text::wide(item.host), Font::TitleMedium,
               D2D1::RectF(dot + p.dp(12.f), cy - p.dp(22.f), routeLeft - p.dp(8.f), cy),
               theme::text, Align::Left, VAlign::Middle);
        const auto reason = reasonOf(item);
        const auto process = text::wide(item.process);
        const auto detail = process.empty() ? reason : reason.empty() ? process : process + L" · " + reason;
        p.text(detail, Font::BodyMedium,
               D2D1::RectF(dot + p.dp(12.f), cy, routeLeft - p.dp(8.f), cy + p.dp(19.f)),
               theme::textMuted, Align::Left, VAlign::Middle);
        p.text(route, Font::LabelMedium,
               D2D1::RectF(routeLeft, row.top, received - p.dp(7.f), row.bottom), tint, Align::Left, VAlign::Middle);
        if (wide) {
            p.text(fmt::bytes(item.download), Font::LabelMedium,
                   D2D1::RectF(received, row.top, sent - p.dp(12.f), row.bottom), theme::textSecond, Align::Right, VAlign::Middle);
            p.text(fmt::bytes(item.upload), Font::LabelMedium,
                   D2D1::RectF(sent, row.top, right - p.dp(12.f), row.bottom), theme::textMuted, Align::Right, VAlign::Middle);
        } else {
            p.text(L"↓ " + fmt::bytes(item.download), Font::LabelMedium,
                   D2D1::RectF(received, row.top, right - p.dp(12.f), cy), theme::textSecond, Align::Right, VAlign::Middle);
            p.text(L"↑ " + fmt::bytes(item.upload), Font::LabelMedium,
                   D2D1::RectF(received, cy, right - p.dp(12.f), row.bottom), theme::textMuted, Align::Right, VAlign::Middle);
        }
        w::divider(c.ui, D2D1::RectF(left + p.dp(9.f), row.bottom, right - p.dp(9.f), row.bottom));
    }
    return bottom + p.dp(8.f);
}
