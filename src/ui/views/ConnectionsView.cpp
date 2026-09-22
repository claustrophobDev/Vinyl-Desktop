#include "ui/views/ConnectionsView.h"

#include "core/Text.h"
#include "ui/Format.h"

using w::alpha;

namespace {

const float kRowHeight = 72.f;

bool throughTunnel(const LiveConnection& item) {
    // ядро называет наш прокси одним и тем же тегом во всех конфигах
    return item.outbound == "proxy";
}

// "final" и "rule_set" человеку ничего не говорят, переводим на понятное
std::wstring reasonOf(const LiveConnection& item) {
    if (item.rule == "final") return throughTunnel(item) ? L"по умолчанию" : L"мимо VPN";
    if (item.rule == "rule_set") return L"список сайтов";
    if (item.rule == "domain_suffix" || item.rule == "domain") return L"свой список";
    if (item.rule == "process_name") return L"правило программы";
    if (item.rule == "ip_is_private") return L"локальная сеть";
    if (item.rule.empty()) return std::wstring();
    return text::wide(item.rule);
}

} // namespace

float ConnectionsView::draw(ViewContext& c, D2D1_RECT_F area) {
    Painter& p = c.p;
    w::screenHeader(c.ui, D2D1::RectF(area.left, area.top, area.right, area.top + p.dp(52.f)),
                    L"Трафик", L"Что идёт через туннель прямо сейчас");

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
    for (const LiveConnection& item : c.connections) {
        if (throughTunnel(item)) tunnelled++;
    }
    const size_t direct = c.connections.size() - tunnelled;

    const D2D1_RECT_F card = D2D1::RectF(list.left, y, list.left + width, y + p.dp(96.f));
    w::card(c.ui, card);

    struct Tile {
        const wchar_t* title;
        std::wstring value;
        D2D1_COLOR_F color;
    };
    const Tile tiles[] = {
        { L"Всего", std::to_wstring(c.connections.size()), theme::text },
        { L"Через VPN", std::to_wstring(tunnelled), theme::accentBright },
        { L"Напрямую", std::to_wstring(direct), theme::accentCool },
    };
    const int count = (int)(sizeof(tiles) / sizeof(tiles[0]));
    const float step = (card.right - card.left) / count;
    for (int i = 0; i < count; ++i) {
        const float left = card.left + i * step;
        if (i > 0) {
            p.line(D2D1::Point2F(left, card.top + p.dp(20.f)), D2D1::Point2F(left, card.bottom - p.dp(20.f)),
                   theme::stroke());
        }
        p.text(tiles[i].title, Font::LabelMedium,
               D2D1::RectF(left, card.top + p.dp(22.f), left + step, card.top + p.dp(42.f)),
               theme::textMuted, Align::Center, VAlign::Middle);
        p.text(tiles[i].value, Font::TitleLarge,
               D2D1::RectF(left, card.top + p.dp(44.f), left + step, card.bottom - p.dp(18.f)),
               tiles[i].color, Align::Center, VAlign::Middle);
    }
    return card.bottom + p.dp(20.f);
}

float ConnectionsView::drawList(ViewContext& c, D2D1_RECT_F list, float y, float width) {
    Painter& p = c.p;
    const float rowH = p.dp(kRowHeight);
    const D2D1_RECT_F card = D2D1::RectF(list.left, y, list.left + width,
                                         y + p.dp(8.f) + rowH * c.connections.size() + p.dp(8.f));
    w::card(c.ui, card);

    for (size_t i = 0; i < c.connections.size(); ++i) {
        const LiveConnection& item = c.connections[i];
        const float top = card.top + p.dp(8.f) + rowH * i;
        const D2D1_RECT_F row = D2D1::RectF(card.left, top, card.right, top + rowH);
        // строки за нижним краем не рисуем: соединений бывает много
        if (row.bottom + c.ui.offsetY < list.top - rowH || row.top + c.ui.offsetY > list.bottom) continue;

        const float cy = (row.top + row.bottom) * .5f;
        const bool viaVpn = throughTunnel(item);
        const auto tint = viaVpn ? theme::accentBright : theme::accentCool;

        p.text(viaVpn ? glyph::shield : glyph::globe, Font::Icon,
               D2D1::RectF(row.left + p.dp(20.f), cy - p.dp(15.f), row.left + p.dp(46.f), cy + p.dp(15.f)),
               tint, Align::Center, VAlign::Middle);

        const float textRight = row.right - p.dp(150.f);
        p.text(text::wide(item.host), Font::TitleMedium,
               D2D1::RectF(row.left + p.dp(58.f), cy - p.dp(22.f), textRight, cy + p.dp(1.f)),
               theme::text, Align::Left, VAlign::Middle);

        std::wstring detail = text::wide(item.process);
        const std::wstring reason = reasonOf(item);
        if (!reason.empty()) detail = detail.empty() ? reason : detail + L" · " + reason;
        p.text(detail, Font::BodyMedium,
               D2D1::RectF(row.left + p.dp(58.f), cy + p.dp(3.f), textRight, cy + p.dp(24.f)),
               theme::textMuted, Align::Left, VAlign::Middle);

        p.text(L"↓ " + fmt::bytes(item.download), Font::LabelMedium,
               D2D1::RectF(row.right - p.dp(138.f), cy - p.dp(20.f), row.right - p.dp(20.f), cy + p.dp(1.f)),
               theme::textSecond, Align::Right, VAlign::Middle);
        p.text(L"↑ " + fmt::bytes(item.upload), Font::LabelMedium,
               D2D1::RectF(row.right - p.dp(138.f), cy + p.dp(2.f), row.right - p.dp(20.f), cy + p.dp(23.f)),
               theme::textMuted, Align::Right, VAlign::Middle);

        if (i + 1 < c.connections.size()) {
            w::divider(c.ui, D2D1::RectF(row.left + p.dp(58.f), row.bottom, row.right - p.dp(20.f), row.bottom));
        }
    }
    return card.bottom + p.dp(8.f);
}
