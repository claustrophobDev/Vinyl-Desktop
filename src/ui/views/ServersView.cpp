#include "ui/views/ServersView.h"

#include "core/Text.h"
#include "ui/Format.h"
#include "ui/Theme.h"

#include <algorithm>
#include <climits>

using w::alpha;

void ServersView::prepare(const ViewContext& c) {
    if (!dirty_ && search_ == c.serverSearch && sort_ == c.state.settings.sort) return;
    dirty_ = false;
    sort_ = c.state.settings.sort;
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

    // Порядок считаем здесь же, один раз на изменение списка: в подписке бывают тысячи
    // серверов, и сортировать их каждый кадр было бы расточительно.
    for (auto& group : groups_) {
        sortServers(c.state.servers, group.second, sort_, c.pings, c.state.favorites);
    }
    sortServers(c.state.servers, manual_, sort_, c.pings, c.state.favorites);
}

float ServersView::draw(ViewContext& c, D2D1_RECT_F area) {
    Painter& p = c.p;
    const AppState& state = c.state;
    prepare(c);
    const size_t count = state.servers.size();
    std::wstring subtitle = c.serverSearch.empty() ? std::to_wstring(count) + L" " + fmt::serversWord(count) :
                            std::to_wstring(found_) + L" из " + std::to_wstring(count);
    if (c.pinging) subtitle += L" · проверяем пинг";
    w::screenHeader(c.ui, D2D1::RectF(area.left, area.top, area.right - p.dp(300.f), area.top + p.dp(52.f)),
                    L"Серверы", subtitle);
    const float buttonR = p.dp(21.f);
    const float cy = area.top + p.dp(26.f);
    const float addWidth = w::buttonWidth(p, L"Добавить", glyph::add, buttonR * 2.f);
    w::primaryButton(c.ui, D2D1::RectF(area.right - addWidth, cy - buttonR, area.right, cy + buttonR),
                     L"Добавить", glyph::add, ActAddOpen);
    float bx = area.right - addWidth - p.dp(33.f);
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

    // Панели присылают серверы в своем порядке, и людям, которые к нему привыкли,
    // ломать его нельзя. Поэтому "как в подписке" остается первым и стоит по умолчанию.
    const float sortTop = area.top + p.dp(120.f);
    const float sortRight = area.left + std::min(p.dp(520.f), (area.right - area.left) * .62f);
    w::segmented(c.ui, D2D1::RectF(area.left, sortTop, sortRight, sortTop + p.dp(38.f)),
                 { L"Как в подписке", L"По пингу", L"По имени", L"По стране" },
                 static_cast<int>(state.settings.sort), ActSortBase);
    if (!state.favorites.empty()) {
        p.text(L"Избранные всегда сверху", Font::BodyMedium,
               D2D1::RectF(sortRight + p.dp(20.f), sortTop, area.right, sortTop + p.dp(38.f)),
               theme::textMuted, Align::Left, VAlign::Middle);
    }

    D2D1_RECT_F list = D2D1::RectF(area.left, area.top + p.dp(170.f), area.right, area.bottom);
    p.pushClip(list);
    p.offset(0, -c.scroll);
    c.ui.offsetY = -c.scroll;
    float y = list.top;
    const float rowHeight = p.dp(72.f);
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
            p.text(L"Лучшее соединение из доступных", Font::BodyMedium,
                   D2D1::RectF(row.left + p.dp(64.f), middle + p.dp(2.f), row.right - p.dp(40.f), row.bottom),
                   theme::textMuted, Align::Left, VAlign::Top);
            if (selected) {
                D2D1_POINT_2F at = D2D1::Point2F(row.right - p.dp(27.f), middle);
                p.glow(at, p.dp(20.f), theme::accent, 0.30f);
                p.circleGradient(at, p.dp(11.f), theme::primary, theme::accentDeep);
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

    const bool favorite = c.state.favorites.count(server.id) > 0;
    D2D1_RECT_F del = D2D1::RectF(right - p.dp(30.f), cy - p.dp(15.f), right, cy + p.dp(15.f));
    const bool overRow = c.ui.isHot(ActServerBase + index) || c.ui.isHot(ActServerDelete + index) ||
                         c.ui.isHot(ActServerFav + index);
    if (overRow) {
        const bool overDel = c.ui.isHot(ActServerDelete + index);
        if (overDel) p.round(del, p.dp(9.f), alpha(theme::danger, 0.16f));
        p.text(glyph::trash, Font::Icon, del,
               overDel ? theme::danger : theme::textMuted, Align::Center, VAlign::Middle);
        c.ui.zone(del, ActServerDelete + index);
        right -= p.dp(38.f);
    }
    // Звездочку показываем всегда, если она стоит: иначе непонятно, почему сервер
    // уехал наверх списка. У остальных строк она появляется под мышкой.
    if (favorite || overRow) {
        D2D1_RECT_F star = D2D1::RectF(right - p.dp(30.f), cy - p.dp(15.f), right, cy + p.dp(15.f));
        const bool overStar = c.ui.isHot(ActServerFav + index);
        if (overStar) p.round(star, p.dp(9.f), alpha(theme::accent, 0.16f));
        p.text(favorite ? glyph::starFill : glyph::star, Font::Icon, star,
               favorite ? theme::accentWarm : (overStar ? theme::accentBright : theme::textMuted),
               Align::Center, VAlign::Middle);
        c.ui.zone(star, ActServerFav + index);
        right -= p.dp(38.f);
    }
    if (selected) {
        D2D1_POINT_2F at = D2D1::Point2F(right - p.dp(11.f), cy);
        p.glow(at, p.dp(20.f), theme::accent, 0.30f);
        p.circleGradient(at, p.dp(11.f), theme::primary, theme::accentDeep);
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
    const float width = area.right - area.left;
    const float height = area.bottom - area.top;
    const float pad = p.dp(36.f);
    const auto panel = D2D1::RectF(area.left, area.top + p.dp(18.f), area.right, area.bottom - p.dp(12.f));
    p.roundGradient(panel, p.dp(24.f), theme::surfaceTop, theme::surface, Grad::Diagonal);
    p.roundBorder(panel, p.dp(24.f), theme::stroke());
    const float left = panel.left + pad;
    const float top = panel.top + std::max(p.dp(34.f), (height - p.dp(370.f)) * .4f);
    const float textRight = panel.left + width * .60f;
    p.text(L"ВАША КОЛЛЕКЦИЯ", Font::LabelSmall, D2D1::RectF(left, top, textRight, top + p.dp(20.f)), theme::accent);
    p.text(L"Мир ближе,", Font::Hero, D2D1::RectF(left - p.dp(2.f), top + p.dp(33.f), textRight, top + p.dp(95.f)), theme::text);
    p.text(L"чем кажется.", Font::Hero, D2D1::RectF(left - p.dp(2.f), top + p.dp(88.f), textRight, top + p.dp(153.f)), theme::textSecond);
    p.text(L"Добавьте подписку — и все ваши серверы", Font::BodyLarge,
           D2D1::RectF(left, top + p.dp(175.f), textRight, top + p.dp(200.f)), theme::textSecond);
    p.text(L"появятся здесь. Или начните с одного ключа.", Font::BodyLarge,
           D2D1::RectF(left, top + p.dp(201.f), textRight, top + p.dp(226.f)), theme::textMuted);

    // Схема орбит — иллюстрация коллекции, без вымышленных серверов или показателей.
    const auto center = D2D1::Point2F(panel.left + width * .80f, top + p.dp(130.f));
    const float radius = std::min(p.dp(108.f), width * .145f);
    p.glow(center, radius * 1.65f, theme::accent, .13f);
    p.pushTransform(D2D1::Matrix3x2F::Scale(.75f, 1.f, center) * D2D1::Matrix3x2F::Rotation(-28.f, center));
    for (int i = 0; i < 4; ++i) p.ring(center, radius * (.45f + .18f * i), alpha(theme::accentCool, .14f + .03f * i), p.dp(1.f));
    p.arc(center, radius * .99f, -90.f, 84.f, theme::accent, p.dp(2.f));
    p.circle(D2D1::Point2F(center.x, center.y - radius * .99f), p.dp(5.f), theme::accentBright);
    p.popTransform();
    p.circleGradient(center, p.dp(30.f), theme::recordLabelTop, theme::recordLabelBottom);
    p.ring(center, p.dp(30.f), alpha(theme::accent, .35f));
    p.text(glyph::globe, Font::Icon, D2D1::RectF(center.x - p.dp(20.f), center.y - p.dp(20.f), center.x + p.dp(20.f), center.y + p.dp(20.f)),
           theme::accent, Align::Center, VAlign::Middle);

    const float controls = std::min(top + p.dp(258.f), panel.bottom - p.dp(c.editingAdd ? 148.f : 110.f));
    if (c.editingAdd) {
        const auto field = D2D1::RectF(left, controls, panel.right - pad, controls + p.dp(48.f));
        w::field(c.ui, field, L"Ссылка на подписку или ключ vless://, trojan://, ss://…", c.editValue, ActAddField, &c.editState);
        const float submit = w::buttonWidth(p, L"Добавить сервер", glyph::check, p.dp(50.f));
        w::primaryButton(c.ui, D2D1::RectF(left, field.bottom + p.dp(14.f), left + submit, field.bottom + p.dp(64.f)),
                         L"Добавить сервер", glyph::check, ActAddSubmit);
    } else {
        const float tall = p.dp(52.f);
        const float paste = w::buttonWidth(p, L"Вставить из буфера", glyph::paste, tall);
        const float manual = w::buttonWidth(p, L"Ввести вручную", glyph::add, tall);
        w::primaryButton(c.ui, D2D1::RectF(left, controls, left + paste, controls + tall),
                         L"Вставить из буфера", glyph::paste, ActPaste);
        w::secondaryButton(c.ui, D2D1::RectF(left + paste + p.dp(12.f), controls,
                                             left + paste + p.dp(12.f) + manual, controls + tall),
                           L"Ввести вручную", glyph::add, ActAddField);
        p.text(L"VLESS  /  VMESS  /  TROJAN  /  SHADOWSOCKS  /  И ДРУГИЕ", Font::LabelSmall,
               D2D1::RectF(left, controls + p.dp(74.f), panel.right - pad, controls + p.dp(95.f)), theme::textMuted);
    }
}
