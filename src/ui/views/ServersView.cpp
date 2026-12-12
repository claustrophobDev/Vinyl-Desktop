#include "ui/views/ServersView.h"

#include "ui/DesktopShell.h"

#include "core/Clock.h"
#include "core/Text.h"
#include "net/Ping.h"
#include "ui/Format.h"
#include "ui/Theme.h"

#include <algorithm>
#include <climits>

using w::alpha;

namespace {

void drawSelection(ViewContext& c, D2D1_RECT_F area) {
    Painter& p = c.p;
    const bool automatic = c.state.selectedId == kAutoServerId;
    const auto selected = std::find_if(c.state.servers.begin(), c.state.servers.end(),
        [&](const Server& server) { return server.id == c.state.selectedId; });
    const Server* server = automatic ? c.server : selected != c.state.servers.end() ? &*selected : nullptr;
    const auto row = [&](float y, float height) {
        return D2D1::RectF(area.left, area.top + p.dp(y), area.right, area.top + p.dp(y + height));
    };
    w::sectionLabel(c.ui, row(0.f, 22.f), L"Выбранный сервер");
    if (!server) {
        p.text(automatic ? L"Автовыбор" : L"Сервер не выбран", Font::TitleLarge, row(32.f, 28.f), theme::text);
        return;
    }

    w::flagAvatar(c.ui, D2D1::Point2F(area.left + p.dp(16.f), area.top + p.dp(49.f)), p.dp(16.f), server->flag, false);
    auto name = row(30.f, 38.f);
    name.left += p.dp(44.f);
    p.text(!c.activeServer.empty() && automatic ? c.activeServer : text::wide(server->name),
           Font::TitleLarge, name, theme::text, Align::Left, VAlign::Middle);
    std::wstring protocol = text::wide(protocolLabel(server->protocol));
    if (!server->xray.empty()) protocol += L" · " + text::wide(server->xray);
    p.text(protocol, Font::BodyMedium, row(75.f, 24.f), theme::textSecond, Align::Left, VAlign::Middle);

    const auto ping = c.pings.find(server->id);
    const int delay = c.vpn == VpnState::Running && c.server && c.server->id == server->id && c.latency > 0
        ? c.latency : ping == c.pings.end() ? 0 : ping->second;
    const auto bounds = row(108.f, 43.f);
    w::divider(c.ui, bounds);
    p.text(L"Задержка", Font::BodyMedium, bounds, theme::textSecond, Align::Left, VAlign::Middle);
    p.text(delay > 0 ? std::to_wstring(delay) + L" мс" : L"—", Font::LabelLarge,
           bounds, theme::text, Align::Right, VAlign::Middle);
    const auto provider = std::find_if(c.state.subscriptions.begin(), c.state.subscriptions.end(),
        [&](const Subscription& item) { return item.id == server->subscriptionId; });
    w::divider(c.ui, row(151.f, 0.f));
    if (!server->unsupported.empty()) {
        p.paragraph(text::wide(server->unsupported), Font::BodyMedium, row(164.f, 62.f), theme::warning);
    } else {
        const auto source = provider != c.state.subscriptions.end() ? text::wide(provider->name) : L"Добавлен вручную";
        p.text(source, Font::BodyMedium, row(160.f, 22.f), theme::textMuted);
    }
    if (!automatic && selected != c.state.servers.end()) {
        const int index = static_cast<int>(selected - c.state.servers.begin());
        w::secondaryButton(c.ui, row(225.f, 36.f), L"Действия", glyph::more, ActServerMenu + index);
    }
}

} // namespace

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
            // транспорт тоже ищется: "xhttp" в поиске находит все такие серверы
            std::wstring label = text::wide(server.name + " " + server.host + " " + protocolLabel(server.protocol) +
                                            " " + server.xray);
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
    const float sortTop = area.top + p.dp(115.f);
    const float sortRight = area.left + std::min(p.dp(520.f), (area.right - area.left) * .70f);
    // В узком окне длинные подписи резались многоточием: берём короткие.
    const bool roomy = (sortRight - area.left) / 4.f >= p.measure(L"Как в подписке", Font::LabelLarge, 1000.f).width + p.dp(18.f);
    w::segmented(c.ui, D2D1::RectF(area.left, sortTop, sortRight, sortTop + p.dp(38.f)),
                 roomy ? std::vector<std::wstring>{ L"Как в подписке", L"По пингу", L"По имени", L"По стране" }
                       : std::vector<std::wstring>{ L"Подписка", L"Пинг", L"Имя", L"Страна" },
                 static_cast<int>(state.settings.sort), ActSortBase);
    if (!state.favorites.empty()) {
        p.text(L"Избранные всегда сверху", Font::BodyMedium,
               D2D1::RectF(sortRight + p.dp(20.f), sortTop, area.right, sortTop + p.dp(38.f)),
               theme::textMuted, Align::Left, VAlign::Middle);
    }

    const float tableTop = area.top + p.dp(156.f);
    D2D1_RECT_F list = D2D1::RectF(area.left, area.top + desktop::headerInset(p, Tab::Servers), area.right, area.bottom);
    if (area.right - area.left >= p.dp(780.f) && area.bottom - list.top >= p.dp(270.f)) {
        const float rail = p.dp(222.f);
        const float gap = p.dp(18.f);
        list.right = area.right - rail - gap * 2.f;
        const float divider = list.right + gap;
        p.line(D2D1::Point2F(divider, tableTop), D2D1::Point2F(divider, list.bottom), theme::strokeStrong());
        drawSelection(c, D2D1::RectF(divider + gap, tableTop, area.right, list.bottom));
    }
    const auto columns = D2D1::RectF(list.left, tableTop, list.right - p.dp(10.f), list.top - p.dp(4.f));
    p.round(columns, p.dp(7.f), theme::surfaceTop);
    w::sectionLabel(c.ui, D2D1::RectF(columns.left + p.dp(15.f), columns.top, columns.right, columns.bottom), L"Сервер / протокол");
    p.text(L"Задержка", Font::LabelSmall, D2D1::RectF(columns.left, columns.top, columns.right - p.dp(18.f), columns.bottom),
           theme::textMuted, Align::Right, VAlign::Middle);
    p.pushClip(list);
    p.offset(0, -c.scroll);
    c.ui.offsetY = -c.scroll;
    float y = list.top;
    const float rowHeight = p.dp(60.f);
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
                       theme::onPrimary, Align::Center, VAlign::Middle);
            }
        }
        y = row.bottom + p.dp(8.f);
    }

    auto drawRows = [&](const std::vector<size_t>& indexes) {
        if (indexes.empty()) return;
        // Одна карточка на группу, строки разделены линиями: так список читается спокойнее,
        // чем стопка отдельных коробок с рамками.
        const float step = p.dp(56.f);
        const float pad = p.dp(6.f);
        const auto group = D2D1::RectF(list.left, y, list.right - p.dp(10.f),
                                       y + pad * 2.f + step * static_cast<float>(indexes.size()));
        w::card(c.ui, group);
        const float top = y + pad;
        // Начинаем сразу с видимой строки, в том числе в подписках на тысячи серверов.
        const size_t first = static_cast<size_t>(std::max(0.f, (list.top + c.scroll - top) / step));
        for (size_t rowIndex = first; rowIndex < indexes.size(); ++rowIndex) {
            const size_t i = indexes[rowIndex];
            const float rowTop = top + static_cast<float>(rowIndex) * step;
            if (rowTop - c.scroll > list.bottom) break;
            const D2D1_RECT_F row = D2D1::RectF(group.left, rowTop, group.right, rowTop + step);
            auto ping = c.pings.find(state.servers[i].id);
            drawRow(c, row, state.servers[i], static_cast<int>(i), state.servers[i].id == state.selectedId,
                    ping == c.pings.end() ? 0 : ping->second);
            if (rowIndex + 1 < indexes.size()) {
                w::divider(c.ui, D2D1::RectF(row.left + p.dp(68.f), row.bottom, row.right - p.dp(18.f), row.bottom));
            }
        }
        y = group.bottom + p.dp(10.f);
    };
    const long long nowMs = clk::nowMs();
    for (size_t s = 0; s < state.subscriptions.size(); ++s) {
        const auto& sub = state.subscriptions[s];
        const auto& indexes = groups_.at(sub.id);
        if (!c.serverSearch.empty() && indexes.empty()) continue;
        std::wstring info = std::to_wstring(indexes.size()) + L" " + fmt::serversWord(indexes.size()) + L" · ";
        info += c.refreshing.count(sub.id) ? L"обновляется" : fmt::ago(sub.updatedAt);
        // Срок подписки виден заранее: кончившаяся подписка — частая причина "не работает".
        D2D1_COLOR_F infoColor = theme::textMuted;
        const long long left = sub.expireAt > 0 ? sub.expireAt - nowMs : 0;
        if (sub.expireAt > 0 && left <= 0) infoColor = theme::danger;
        else if (sub.expireAt > 0 && left < 3ll * 24 * 60 * 60 * 1000) infoColor = theme::warning;
        if (sub.expireAt > 0 && sub.totalBytes <= 0) {
            info += left <= 0 ? L" · закончилась " + fmt::date(sub.expireAt) : L" · до " + fmt::date(sub.expireAt);
        }
        y = drawGroupHeader(c, list, y, text::wide(sub.name), info, static_cast<int>(s), &sub,
                            sub.totalBytes > 0 ? theme::textMuted : infoColor);
        // Плашка под заголовком подписки: значок слева, текст до двух строк, справа
        // по желанию кнопка (продлить, открыть страницу провайдера).
        auto notice = [&](const std::wstring& message, const wchar_t* icon, const D2D1_COLOR_F& tint,
                          const std::wstring& button = {}, int buttonId = 0) {
            const auto box = D2D1::RectF(list.left + p.dp(46.f), y, list.right - p.dp(10.f), y);
            const float buttonWidth = button.empty() ? 0.f : w::buttonWidth(p, button, nullptr, p.dp(30.f));
            const float textLeft = box.left + p.dp(36.f);
            const float textRight = box.right - p.dp(14.f) - (button.empty() ? 0.f : buttonWidth + p.dp(10.f));
            const float textHeight = std::min(p.paragraphHeight(message, Font::BodyMedium, textRight - textLeft), p.dp(38.f));
            const float height = std::max(textHeight, button.empty() ? 0.f : p.dp(30.f));
            const auto r = D2D1::RectF(box.left, y, box.right, y + height + p.dp(16.f));
            p.round(r, p.dp(10.f), alpha(tint, 0.08f));
            p.roundBorder(r, p.dp(10.f), alpha(tint, 0.20f));
            p.text(icon, Font::Icon, D2D1::RectF(r.left + p.dp(10.f), r.top + p.dp(8.f), r.left + p.dp(28.f), r.top + p.dp(26.f)),
                   tint, Align::Center, VAlign::Middle);
            p.pushClip(D2D1::RectF(textLeft, r.top, textRight, r.bottom - p.dp(4.f)));
            p.paragraph(message, Font::BodyMedium, D2D1::RectF(textLeft, r.top + p.dp(8.f), textRight, r.top + p.dp(48.f)),
                        theme::textSecond);
            p.popClip();
            if (!button.empty()) {
                const float cy = (r.top + r.bottom) / 2.f;
                w::secondaryButton(c.ui, D2D1::RectF(r.right - p.dp(10.f) - buttonWidth, cy - p.dp(15.f),
                                                     r.right - p.dp(10.f), cy + p.dp(15.f)),
                                   button, nullptr, buttonId);
            }
            y = r.bottom + p.dp(10.f);
        };
        if (c.refreshErrors && !c.refreshing.count(sub.id)) {
            // Фоновое обновление молчит, поэтому причина висит здесь, пока не пройдёт удачное.
            auto failed = c.refreshErrors->find(sub.id);
            if (failed != c.refreshErrors->end()) {
                notice(L"Не обновилась: " + text::wide(failed->second), glyph::warning, theme::danger);
            }
        }
        // Срок вышел или вот-вот выйдет: говорим словами и даём кнопку, если провайдер
        // назвал, где продлевать. Цвет в строке под названием легко не заметить.
        if (sub.expireAt > 0 && left < 3ll * 24 * 60 * 60 * 1000) {
            const std::wstring renew = !sub.renewUrl.empty() || !sub.webPageUrl.empty() ? L"Продлить" : L"";
            notice(left <= 0 ? L"Подписка закончилась " + fmt::date(sub.expireAt) + L". Серверы могут не отвечать"
                             : L"Подписка заканчивается " + fmt::date(sub.expireAt),
                   glyph::warning, left <= 0 ? theme::danger : theme::warning, renew, ActSubRenew + static_cast<int>(s));
        }
        // Инфоблок провайдера: его цвет и его кнопка.
        if (!sub.infoText.empty()) {
            const D2D1_COLOR_F tint = sub.infoColor == "red" ? theme::danger : sub.infoColor == "green" ? theme::success : theme::direct;
            notice(text::wide(sub.infoText), glyph::info, tint,
                   sub.infoButtonLink.empty() ? std::wstring() : text::wide(sub.infoButtonText), ActSubInfoButton + static_cast<int>(s));
        }
        // Объявление панели: техработы, новые серверы, продление.
        if (!sub.announce.empty()) notice(text::wide(sub.announce), glyph::info, theme::accentBright);
        if (sub.totalBytes > 0) {
            const double used = static_cast<double>(sub.uploadBytes) + static_cast<double>(sub.downloadBytes);
            const float part = static_cast<float>(std::clamp(used / static_cast<double>(sub.totalBytes), 0.0, 1.0));
            const auto usedBytes = static_cast<long long>(std::min(used, static_cast<double>(LLONG_MAX / 2)));
            const bool low = part > 0.9f;

            std::wstring infoLine = fmt::bytes(usedBytes) + L" из " + fmt::bytes(sub.totalBytes);
            if (sub.expireAt > 0) {
                infoLine += left <= 0 ? L" · закончилась " + fmt::date(sub.expireAt) : L" · до " + fmt::date(sub.expireAt);
            }
            p.text(infoLine, Font::BodyMedium,
                   D2D1::RectF(list.left + p.dp(46.f), y - p.dp(4.f), list.right - p.dp(70.f), y + p.dp(14.f)),
                   infoColor.r == theme::textMuted.r ? theme::textSecond : infoColor, Align::Left, VAlign::Middle);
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
                                   const std::wstring& info, int subIndex, const Subscription* sub,
                                   D2D1_COLOR_F infoColor) {
    Painter& p = c.p;
    D2D1_RECT_F header = D2D1::RectF(area.left + p.dp(4.f), y, area.right - p.dp(10.f), y + p.dp(58.f));
    const float cy = (header.top + header.bottom) / 2.f;

    // квадратик с первой буквой: подписки в списке различаются с одного взгляда
    D2D1_RECT_F mark = D2D1::RectF(header.left, cy - p.dp(15.f), header.left + p.dp(30.f), cy + p.dp(15.f));
    p.roundGradient(mark, p.dp(10.f), alpha(theme::accent, 0.26f), alpha(theme::accentDeep, 0.10f), Grad::Vertical);
    p.roundBorder(mark, p.dp(10.f), alpha(theme::accent, 0.26f));
    if (subIndex >= 0) {
        p.text(fmt::initial(title), Font::TitleMedium, mark, theme::accentBright, Align::Center, VAlign::Middle);
    } else {
        p.text(glyph::add, Font::Icon, mark, theme::accentBright, Align::Center, VAlign::Middle);
    }

    // кнопки справа налево: меню, обновление и, если панель её дала, поддержка
    float buttonsLeft = header.right;
    if (sub != nullptr && subIndex >= 0) {
        float x = header.right - p.dp(18.f);
        w::circleButton(c.ui, D2D1::Point2F(x, cy), p.dp(17.f), glyph::more, ActSubMenu + subIndex,
                        theme::textSecond, theme::surface);
        x -= p.dp(40.f);
        w::circleButton(c.ui, D2D1::Point2F(x, cy), p.dp(17.f), glyph::refresh, ActSubRefresh + subIndex,
                        c.refreshing.count(sub->id) ? theme::accentBright : theme::textSecond, theme::surface);
        buttonsLeft = x - p.dp(22.f);
        if (!sub->supportUrl.empty()) {
            const float width = w::buttonWidth(p, L"Поддержка", glyph::help, p.dp(34.f));
            const auto r = D2D1::RectF(buttonsLeft - width, cy - p.dp(17.f), buttonsLeft, cy + p.dp(17.f));
            w::secondaryButton(c.ui, r, L"Поддержка", glyph::help, ActSubSupport + subIndex);
            buttonsLeft = r.left - p.dp(8.f);
        }
    }

    const float left = header.left + p.dp(42.f);
    const int renameId = ActSubRename + subIndex;
    if (subIndex >= 0 && c.editAction == renameId) {
        // Новое название набирается прямо на месте заголовка. Enter — сохранить, Esc — отмена.
        const auto field = D2D1::RectF(left, header.top + p.dp(6.f), buttonsLeft, header.top + p.dp(44.f));
        if (c.editRect) *c.editRect = field;
        w::field(c.ui, field, L"Название подписки", c.editValue, renameId, &c.editState);
        return header.bottom;
    }
    p.text(title, Font::TitleLarge,
           D2D1::RectF(left, header.top + p.dp(12.f), buttonsLeft, header.top + p.dp(34.f)),
           theme::text, Align::Left, VAlign::Middle);
    p.text(info, Font::BodyMedium,
           D2D1::RectF(left, header.top + p.dp(33.f), buttonsLeft, header.bottom - p.dp(4.f)),
           infoColor, Align::Left, VAlign::Middle);
    return header.bottom;
}

namespace {

// Задержка столбиками сигнала и цифрой: качество видно раньше, чем прочитаешь число.
// Возвращает ширину, которую заняло.
float signal(Painter& p, D2D1_POINT_2F rightCenter, int ms) {
    using w::alpha;
    D2D1_COLOR_F color = theme::textMuted;
    int bars = 0;
    std::wstring label = L"—";
    if (ms == ping::kUdp) label = L"UDP";
    else if (ms < 0) { label = L"нет ответа"; color = theme::danger; }
    else if (ms > 0) {
        label = std::to_wstring(ms) + L" мс";
        bars = ms < 250 ? 4 : ms < 500 ? 3 : ms < 1000 ? 2 : 1;
        color = bars >= 3 ? theme::success : bars == 2 ? theme::warning : theme::danger;
    }
    const float textW = p.measure(label, Font::LabelMedium, 400.f).width;
    const float barW = p.dp(3.f), barGap = p.dp(2.f), barsW = barW * 4 + barGap * 3;
    const float right = rightCenter.x;
    p.text(label, Font::LabelMedium, D2D1::RectF(right - textW - p.dp(1.f), rightCenter.y - p.dp(10.f), right, rightCenter.y + p.dp(10.f)),
           color, Align::Right, VAlign::Middle);
    const float barsLeft = right - textW - p.dp(8.f) - barsW;
    const float base = rightCenter.y + p.dp(6.f);
    for (int i = 0; i < 4; ++i) {
        const float h = p.dp(4.f + 3.f * i);
        const float x = barsLeft + i * (barW + barGap);
        p.round(D2D1::RectF(x, base - h, x + barW, base), p.dp(1.f), i < bars ? color : alpha(theme::text, .12f));
    }
    return textW + p.dp(8.f) + barsW;
}

} // namespace

void ServersView::drawRow(ViewContext& c, D2D1_RECT_F r, const Server& server, int index,
                          bool selected, int ping) {
    Painter& p = c.p;
    const bool broken = !server.unsupported.empty();
    const int id = ActServerBase + index;
    const bool overRow = c.ui.isHot(id) || c.ui.isHot(ActServerDelete + index) || c.ui.isHot(ActServerFav + index);
    const float hover = std::max(c.ui.hoverAmount(id), overRow ? 1.f : 0.f);
    const auto inner = w::inset(r, p.dp(6.f), p.dp(3.f));
    if (selected) {
        // выбранный: мягкая заливка акцентом и полоса слева, видно краем глаза
        p.round(inner, p.dp(8.f), w::mix(theme::surfaceTop, theme::accent, .13f + hover * .04f));
        p.roundGradient(D2D1::RectF(inner.left, inner.top + p.dp(12.f), inner.left + p.dp(3.f), inner.bottom - p.dp(12.f)),
                        p.dp(1.5f), theme::accentBright, theme::accent, Grad::Vertical);
    } else if (hover > 0.f) {
        p.round(inner, p.dp(12.f), alpha(theme::text, .05f * hover));
    }
    c.ui.zone(r, id);

    const float cy = (r.top + r.bottom) / 2.f;
    w::flagAvatar(c.ui, D2D1::Point2F(r.left + p.dp(36.f), cy), p.dp(15.f), server.flag, broken);

    const float left = r.left + p.dp(68.f);
    float right = r.right - p.dp(18.f);

    const bool favorite = c.state.favorites.count(server.id) > 0;
    D2D1_RECT_F del = D2D1::RectF(right - p.dp(30.f), cy - p.dp(15.f), right, cy + p.dp(15.f));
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
        D2D1_POINT_2F at = D2D1::Point2F(right - p.dp(10.f), cy);
        p.glow(at, p.dp(18.f), theme::accent, 0.28f);
        p.circleGradient(at, p.dp(10.f), theme::primary, theme::accentDeep);
        p.text(glyph::check, Font::Icon,
               D2D1::RectF(at.x - p.dp(10.f), at.y - p.dp(10.f), at.x + p.dp(10.f), at.y + p.dp(10.f)),
               theme::onPrimary, Align::Center, VAlign::Middle);
        right -= p.dp(30.f);
    }
    if (!broken) right -= signal(p, D2D1::Point2F(right, cy), ping) + p.dp(16.f);

    p.text(text::wide(server.name), Font::TitleMedium,
           D2D1::RectF(left, cy - p.dp(21.f), right, cy + p.dp(1.f)),
           broken ? theme::textMuted : theme::text, Align::Left, VAlign::Middle);

    // протокол и адрес одной строкой: метка-плашка на каждой строке шумела.
    // Транспорт пишем только у серверов через Xray: XHTTP, mKCP и REALITY люди ищут глазами.
    // Подпись провайдера ("для игр", "без рекламы") важнее адреса: её ставят для выбора.
    std::wstring tail = text::wide(protocolLabel(server.protocol));
    if (!server.xray.empty()) tail += L" " + text::wide(server.xray);
    tail += L"  ·  " + (broken ? text::wide(server.unsupported)
                               : text::wide(server.description.empty() ? server.host : server.description));
    p.text(tail, Font::BodyMedium, D2D1::RectF(left, cy + p.dp(2.f), right, cy + p.dp(21.f)),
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
