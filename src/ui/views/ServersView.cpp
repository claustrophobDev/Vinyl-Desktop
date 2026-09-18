#include "ui/views/ServersView.h"

#include "core/Text.h"
#include "ui/Format.h"
#include "ui/Theme.h"

#include <algorithm>
#include <climits>

using w::alpha;

void ServersView::prepare(const ViewContext& c) {
    if (!dirty_ && search_ == c.serverSearch) return;
    dirty_ = false;
    search_ = c.serverSearch;
    std::wstring query = search_;
    CharLowerBuffW(query.data(), static_cast<DWORD>(query.size()));
    groups_.clear();
    manual_.clear();
    found_ = 0;
    for (const auto& sub : c.state.subscriptions) groups_[sub.id];
    for (size_t i = 0; i < c.state.servers.size(); ++i) {
        const auto& server = c.state.servers[i];
        if (!query.empty()) {
            std::wstring label = text::wide(server.name + " " + server.host + " " + protocolLabel(server.protocol));
            CharLowerBuffW(label.data(), static_cast<DWORD>(label.size()));
            if (label.find(query) == std::wstring::npos) continue;
        }
        auto group = groups_.find(server.subscriptionId);
        if (group == groups_.end()) manual_.push_back(i);
        else group->second.push_back(i);
        ++found_;
    }
}

float ServersView::draw(ViewContext& c, D2D1_RECT_F area) {
    Painter& p = c.p;
    const AppState& state = c.state;
    prepare(c);
    const size_t count = state.servers.size();
    std::wstring subtitle = c.serverSearch.empty() ? std::to_wstring(count) + L" " + fmt::serversWord(count) :
                            std::to_wstring(found_) + L" из " + std::to_wstring(count);
    if (c.pinging) subtitle += L" · проверяем пинг";
    w::screenHeader(c.ui, D2D1::RectF(area.left, area.top, area.right - p.dp(220.f), area.top + p.dp(52.f)),
                    L"Серверы", subtitle);
    const float buttonR = p.dp(21.f);
    const float cy = area.top + p.dp(26.f);
    float bx = area.right - buttonR;
    w::circleButton(c.ui, D2D1::Point2F(bx, cy), buttonR, glyph::add, ActAddOpen,
                    theme::text, theme::accent);
    bx -= p.dp(52.f);
    w::circleButton(c.ui, D2D1::Point2F(bx, cy), buttonR, glyph::paste, ActPaste,
                    theme::textSecond, theme::surface);
    if (!state.subscriptions.empty()) {
        bx -= p.dp(52.f);
        w::circleButton(c.ui, D2D1::Point2F(bx, cy), buttonR, glyph::refresh, ActRefreshAll,
                        c.refreshing.empty() ? theme::textSecond : theme::accentBright, theme::surface);
    }
    if (count > 0) {
        bx -= p.dp(52.f);
        w::circleButton(c.ui, D2D1::Point2F(bx, cy), buttonR, glyph::stopwatch, ActPingAll,
                        c.pinging ? theme::accentBright : theme::textSecond, theme::surface);
    }
    if (state.servers.empty() && state.subscriptions.empty()) {
        drawEmpty(c, D2D1::RectF(area.left, area.top + p.dp(62.f), area.right, area.bottom));
        return 0.f;
    }

    D2D1_RECT_F field = D2D1::RectF(area.left, area.top + p.dp(62.f),
                                    area.right - (c.editingAdd ? p.dp(58.f) : 0.f), area.top + p.dp(110.f));
    if (c.editingAdd) {
        w::field(c.ui, field, L"Ссылка на подписку или ключ", c.editValue, ActAddField, &c.editState);
        w::circleButton(c.ui, D2D1::Point2F(area.right - p.dp(24.f), area.top + p.dp(86.f)), p.dp(22.f),
                        glyph::check, ActAddSubmit, theme::text, theme::accent);
    } else {
        const bool editingSearch = c.editAction == ActServerSearch;
        w::field(c.ui, field, L"Поиск по названию, адресу или протоколу…",
                 editingSearch ? c.editValue : c.serverSearch,
                 ActServerSearch, editingSearch ? &c.editState : nullptr);
    }

    D2D1_RECT_F list = D2D1::RectF(area.left, area.top + p.dp(122.f), area.right, area.bottom);
    p.pushClip(list);
    p.offset(0, -c.scroll);
    c.ui.offsetY = -c.scroll;
    float y = list.top;
    const float rowHeight = p.dp(66.f);
    if (c.serverSearch.empty()) {
        D2D1_RECT_F row = D2D1::RectF(list.left, y, list.right - p.dp(10.f), y + rowHeight);
        const bool selected = state.selectedId == kAutoServerId;
        if (p.visible(row)) {
            w::cardButton(c.ui, row, ActAutoSelect, selected);
            const float middle = (row.top + row.bottom) / 2.f;
            w::iconTile(c.ui, D2D1::RectF(row.left + p.dp(14.f), middle - p.dp(20.f),
                                         row.left + p.dp(54.f), middle + p.dp(20.f)), glyph::bolt, theme::accentBright);
            p.text(L"Автовыбор", Font::TitleMedium,
                   D2D1::RectF(row.left + p.dp(64.f), row.top + p.dp(10.f), row.right - p.dp(40.f), middle + p.dp(1.f)),
                   theme::text, Align::Left, VAlign::Bottom);
            p.text(L"Сервер с наименьшим пингом", Font::BodyMedium,
                   D2D1::RectF(row.left + p.dp(64.f), middle + p.dp(2.f), row.right - p.dp(40.f), row.bottom),
                   theme::textMuted, Align::Left, VAlign::Top);
            if (selected) {
                D2D1_POINT_2F at = D2D1::Point2F(row.right - p.dp(27.f), middle);
                p.glow(at, p.dp(20.f), theme::accent, 0.30f);
                p.circleGradient(at, p.dp(11.f), theme::accentCool, theme::accentWarm);
                p.text(glyph::check, Font::Icon,
                       D2D1::RectF(at.x - p.dp(11.f), at.y - p.dp(11.f), at.x + p.dp(11.f), at.y + p.dp(11.f)),
                       D2D1::ColorF(0xFFFFFF), Align::Center, VAlign::Middle);
            }
        }
        y = row.bottom + p.dp(8.f);
    }

    auto drawRows = [&](const std::vector<size_t>& indexes) {
        const float step = rowHeight + p.dp(6.f);
        // Начинаем сразу с видимой строки, в том числе в подписках на тысячи серверов.
        const size_t first = static_cast<size_t>(std::max(0.f, (list.top + c.scroll - y) / step));
        for (size_t rowIndex = first; rowIndex < indexes.size(); ++rowIndex) {
            const size_t i = indexes[rowIndex];
            const float rowTop = y + static_cast<float>(rowIndex) * step;
            if (rowTop - c.scroll > list.bottom) break;
            D2D1_RECT_F row = D2D1::RectF(list.left, rowTop, list.right - p.dp(10.f), rowTop + rowHeight);
            auto ping = c.pings.find(state.servers[i].id);
            drawRow(c, row, state.servers[i], static_cast<int>(i), state.servers[i].id == state.selectedId,
                    ping == c.pings.end() ? 0 : ping->second);
        }
        y += static_cast<float>(indexes.size()) * step;
    };
    for (size_t s = 0; s < state.subscriptions.size(); ++s) {
        const auto& sub = state.subscriptions[s];
        const auto& indexes = groups_.at(sub.id);
        if (!c.serverSearch.empty() && indexes.empty()) continue;
        std::wstring info = std::to_wstring(indexes.size()) + L" " + fmt::serversWord(indexes.size()) + L" · ";
        info += c.refreshing.count(sub.id) ? L"обновляется" : fmt::ago(sub.updatedAt);
        y = drawGroupHeader(c, list, y, text::wide(sub.name), info, static_cast<int>(s));
        if (sub.totalBytes > 0) {
            const double used = static_cast<double>(sub.uploadBytes) + static_cast<double>(sub.downloadBytes);
            const float part = static_cast<float>(std::clamp(used / static_cast<double>(sub.totalBytes), 0.0, 1.0));
            const auto usedBytes = static_cast<long long>(std::min(used, static_cast<double>(LLONG_MAX / 2)));
            const bool low = part > 0.9f;

            std::wstring infoLine = fmt::bytes(usedBytes) + L" из " + fmt::bytes(sub.totalBytes);
            if (sub.expireAt > 0) infoLine += L" · до " + fmt::date(sub.expireAt);
            p.text(infoLine, Font::BodyMedium,
                   D2D1::RectF(list.left + p.dp(46.f), y - p.dp(4.f), list.right - p.dp(70.f), y + p.dp(14.f)),
                   theme::textSecond, Align::Left, VAlign::Middle);
            p.text(std::to_wstring((int)(part * 100.f + 0.5f)) + L"%", Font::LabelMedium,
                   D2D1::RectF(list.right - p.dp(70.f), y - p.dp(4.f), list.right - p.dp(16.f), y + p.dp(14.f)),
                   low ? theme::danger : theme::textMuted, Align::Right, VAlign::Middle);

            // полоска расхода трафика: с градиентом и подсветкой видно, когда пакет кончается
            D2D1_RECT_F track = D2D1::RectF(list.left + p.dp(46.f), y + p.dp(20.f),
                                            list.right - p.dp(16.f), y + p.dp(26.f));
            p.round(track, p.dp(3.f), theme::backgroundDeep);
            p.roundBorder(track, p.dp(3.f), theme::stroke());
            if (part > 0.f) {
                const float end = track.left + std::max(p.dp(6.f), (track.right - track.left) * part);
                D2D1_RECT_F fill = D2D1::RectF(track.left, track.top, end, track.bottom);
                p.glow(D2D1::Point2F(end, (track.top + track.bottom) / 2.f), p.dp(16.f),
                       low ? theme::danger : theme::accent, 0.45f);
                p.roundGradient(fill, p.dp(3.f), low ? theme::danger : theme::accentCool,
                                low ? theme::warning : theme::accentWarm, Grad::Horizontal);
            }
            y = track.bottom + p.dp(16.f);
        }
        drawRows(indexes);
        y += p.dp(6.f);
    }
    if (!manual_.empty()) {
        y = drawGroupHeader(c, list, y, L"Добавлены вручную",
                            std::to_wstring(manual_.size()) + L" " + fmt::serversWord(manual_.size()), -1);
        drawRows(manual_);
    }
    if (!c.serverSearch.empty() && found_ == 0) {
        p.text(L"Ничего не найдено. Попробуйте другое название или адрес.", Font::BodyLarge,
               D2D1::RectF(list.left, y + p.dp(32.f), list.right, y + p.dp(80.f)),
               theme::textMuted, Align::Center, VAlign::Middle);
        y += p.dp(100.f);
    }
    const float contentHeight = y - list.top + p.dp(20.f);
    p.resetOffset();
    c.ui.offsetY = 0.f;
    p.popClip();
    w::scrollbar(c.ui, list, contentHeight, c.scroll);
    return contentHeight;
}
float ServersView::drawGroupHeader(ViewContext& c, D2D1_RECT_F area, float y, const std::wstring& title,
                                   const std::wstring& info, int subIndex) {
    Painter& p = c.p;
    D2D1_RECT_F header = D2D1::RectF(area.left + p.dp(4.f), y, area.right - p.dp(10.f), y + p.dp(58.f));
    const float cy = (header.top + header.bottom) / 2.f;

    // квадратик с первой буквой: подписки в списке различаются с одного взгляда
    D2D1_RECT_F mark = D2D1::RectF(header.left, cy - p.dp(15.f), header.left + p.dp(30.f), cy + p.dp(15.f));
    p.roundGradient(mark, p.dp(10.f), alpha(theme::accent, 0.26f), alpha(theme::accentDeep, 0.10f), Grad::Vertical);
    p.roundBorder(mark, p.dp(10.f), alpha(theme::accent, 0.26f));
    if (subIndex >= 0) {
        p.text(title.substr(0, 1), Font::TitleMedium, mark, theme::accentBright, Align::Center, VAlign::Middle);
    } else {
        p.text(glyph::add, Font::Icon, mark, theme::accentBright, Align::Center, VAlign::Middle);
    }

    const float left = header.left + p.dp(42.f);
    p.text(title, Font::TitleLarge,
           D2D1::RectF(left, header.top + p.dp(12.f), header.right - p.dp(96.f), header.top + p.dp(34.f)),
           theme::text, Align::Left, VAlign::Middle);
    p.text(info, Font::BodyMedium,
           D2D1::RectF(left, header.top + p.dp(33.f), header.right - p.dp(96.f), header.bottom - p.dp(4.f)),
           theme::textMuted, Align::Left, VAlign::Middle);

    if (subIndex >= 0) {
        w::circleButton(c.ui, D2D1::Point2F(header.right - p.dp(58.f), cy), p.dp(17.f),
                        glyph::refresh, ActSubRefresh + subIndex, theme::textSecond, theme::surface);
        w::circleButton(c.ui, D2D1::Point2F(header.right - p.dp(18.f), cy), p.dp(17.f),
                        glyph::trash, ActSubDelete + subIndex, theme::textSecond, theme::surface);
    }
    return header.bottom;
}

void ServersView::drawRow(ViewContext& c, D2D1_RECT_F r, const Server& server, int index,
                          bool selected, int ping) {
    Painter& p = c.p;
    const bool broken = !server.unsupported.empty();
    w::cardButton(c.ui, r, ActServerBase + index, selected);

    const float cy = (r.top + r.bottom) / 2.f;
    w::flagAvatar(c.ui, D2D1::Point2F(r.left + p.dp(36.f), cy), p.dp(16.f), server.flag, broken);

    const float left = r.left + p.dp(68.f);
    float right = r.right - p.dp(16.f);

    D2D1_RECT_F del = D2D1::RectF(right - p.dp(30.f), cy - p.dp(15.f), right, cy + p.dp(15.f));
    const bool overRow = c.ui.isHot(ActServerBase + index) || c.ui.isHot(ActServerDelete + index);
    if (overRow) {
        const bool overDel = c.ui.isHot(ActServerDelete + index);
        if (overDel) p.round(del, p.dp(9.f), alpha(theme::danger, 0.16f));
        p.text(glyph::trash, Font::Icon, del,
               overDel ? theme::danger : theme::textMuted, Align::Center, VAlign::Middle);
        c.ui.zone(del, ActServerDelete + index);
        right -= p.dp(38.f);
    }
    if (selected) {
        D2D1_POINT_2F at = D2D1::Point2F(right - p.dp(11.f), cy);
        p.glow(at, p.dp(20.f), theme::accent, 0.30f);
        p.circleGradient(at, p.dp(11.f), theme::accentCool, theme::accentWarm);
        p.text(glyph::check, Font::Icon,
               D2D1::RectF(at.x - p.dp(11.f), at.y - p.dp(11.f), at.x + p.dp(11.f), at.y + p.dp(11.f)),
               D2D1::ColorF(0xFFFFFF), Align::Center, VAlign::Middle);
        right -= p.dp(32.f);
    }
    if (!broken) {
        w::pingBadge(c.ui, D2D1::Point2F(right, cy), ping);
        right -= w::pingWidth(p, ping) + p.dp(12.f);
    }

    p.text(text::wide(server.name), Font::TitleMedium,
           D2D1::RectF(left, r.top + p.dp(11.f), right, cy + p.dp(1.f)),
           broken ? theme::textMuted : theme::text, Align::Left, VAlign::Bottom);

    const std::wstring label = text::wide(protocolLabel(server.protocol));
    w::chip(c.ui, D2D1::Point2F(left, cy + p.dp(16.f)), label,
            broken ? theme::textMuted : theme::accentBright);

    const std::wstring tail = broken ? text::wide(server.unsupported) : text::wide(server.host);
    p.text(tail, Font::BodyMedium,
           D2D1::RectF(left + w::chipWidth(p, label) + p.dp(9.f), cy + p.dp(5.f), right, r.bottom - p.dp(6.f)),
           theme::textMuted, Align::Left, VAlign::Middle);
}

void ServersView::drawEmpty(ViewContext& c, D2D1_RECT_F area) {
    Painter& p = c.p;
    const float cx = (area.left + area.right) / 2.f;
    const float cy = (area.top + area.bottom) / 2.f;

    // вместо голого кружка рисуем ту же пластинку, что и на главной, только маленькую
    const D2D1_POINT_2F disc = D2D1::Point2F(cx, cy - p.dp(96.f));
    const float radius = p.dp(46.f);
    p.glow(disc, radius * 2.2f, theme::accent, 0.22f);
    p.shadow(D2D1::RectF(disc.x - radius, disc.y - radius, disc.x + radius, disc.y + radius),
             radius, p.dp(18.f), 0.5f, p.dp(6.f));
    p.circleGradient(disc, radius, D2D1::ColorF(0x241F36), D2D1::ColorF(0x07060C));
    for (int i = 0; i < 5; i++) {
        p.ring(disc, radius * (0.52f + i * 0.09f), D2D1::ColorF(0xFFFFFF, i % 2 ? 0.05f : 0.08f), 0.8f);
    }
    p.ring(disc, radius - 0.75f, D2D1::ColorF(0xFFFFFF, 0.12f), 1.2f);
    p.circleGradient(disc, radius * 0.38f, theme::accent, theme::accentDeep);
    p.circle(disc, radius * 0.08f, theme::background);

    p.text(L"Пока пусто", Font::TitleLarge,
           D2D1::RectF(area.left, cy - p.dp(34.f), area.right, cy - p.dp(6.f)),
           theme::text, Align::Center, VAlign::Middle);
    p.text(L"Скопируйте ссылку на подписку или ключ vless://, trojan://, ss:// и вставьте сюда",
           Font::BodyLarge, D2D1::RectF(area.left, cy - p.dp(4.f), area.right, cy + p.dp(24.f)),
           theme::textMuted, Align::Center, VAlign::Middle);

    const float buttonWidth = p.dp(300.f);
    D2D1_RECT_F paste = D2D1::RectF(cx - buttonWidth / 2, cy + p.dp(46.f),
                                    cx + buttonWidth / 2, cy + p.dp(46.f) + p.dp(w::kButtonHeight));
    w::primaryButton(c.ui, paste, L"Вставить из буфера", glyph::paste, ActPaste);

    D2D1_RECT_F manual = D2D1::RectF(cx - buttonWidth / 2, paste.bottom + p.dp(12.f),
                                     cx + buttonWidth / 2, paste.bottom + p.dp(12.f) + p.dp(w::kButtonHeight));
    if (c.editingAdd) {
        w::field(c.ui, manual, L"vless://… или ссылка на подписку", c.editValue, ActAddField, &c.editState);
        D2D1_RECT_F ok = D2D1::RectF(manual.left, manual.bottom + p.dp(12.f),
                                     manual.right, manual.bottom + p.dp(12.f) + p.dp(w::kButtonHeight));
        w::primaryButton(c.ui, ok, L"Добавить", glyph::check, ActAddSubmit);
    } else {
        if (c.editRect != nullptr) *c.editRect = manual;
        w::secondaryButton(c.ui, manual, L"Ввести вручную", glyph::add, ActAddField);
    }
}
