#include "ui/views/RoutesView.h"

#include <string_view>
#include <unordered_set>

#include "core/RoutingProfile.h"
#include "core/Text.h"
#include "ui/Format.h"

#include <algorithm>

using w::alpha;

namespace {

struct SwitchItem {
    const wchar_t* icon;
    const wchar_t* title;
    const wchar_t* subtitle;
    bool on;
    int id;
};

void switchRow(ViewContext& c, D2D1_RECT_F row, const SwitchItem& item) {
    Painter& p = c.p;
    const float hover = c.ui.hoverAmount(item.id);
    if (hover > 0.f) {
        p.round(w::inset(row, p.dp(8.f), p.dp(3.f)), p.dp(12.f), alpha(theme::text, 0.045f * hover));
    }
    const float cy = (row.top + row.bottom) / 2.f;
    p.text(item.icon, Font::Icon,
           D2D1::RectF(row.left + p.dp(22.f), cy - p.dp(16.f), row.left + p.dp(50.f), cy + p.dp(16.f)),
           item.on ? theme::accentBright : theme::textMuted, Align::Center, VAlign::Middle);
    p.text(item.title, Font::TitleMedium,
           D2D1::RectF(row.left + p.dp(68.f), cy - p.dp(24.f), row.right - p.dp(94.f), cy),
           theme::text, Align::Left, VAlign::Middle);
    p.text(item.subtitle, Font::BodyMedium,
           D2D1::RectF(row.left + p.dp(68.f), cy + p.dp(3.f), row.right - p.dp(94.f), cy + p.dp(24.f)),
           theme::textMuted, Align::Left, VAlign::Middle);
    w::toggle(c.ui, D2D1::Point2F(row.right - p.dp(24.f), cy), item.on, item.id);
    c.ui.zone(row, item.id);
}

void sectionTitle(ViewContext& c, D2D1_RECT_F list, float y, float width,
                  const std::wstring& title, const std::wstring& detail = {}) {
    Painter& p = c.p;
    p.text(title, Font::TitleMedium, D2D1::RectF(list.left, y, list.left + width, y + p.dp(26.f)),
           theme::text, Align::Left, VAlign::Middle);
    if (!detail.empty()) {
        p.text(detail, Font::LabelMedium,
               D2D1::RectF(list.left + width / 2.f, y, list.left + width, y + p.dp(26.f)),
               theme::textMuted, Align::Right, VAlign::Middle);
    }
}

} // namespace

float RoutesView::draw(ViewContext& c, D2D1_RECT_F area) {
    Painter& p = c.p;
    w::screenHeader(c.ui, D2D1::RectF(area.left, area.top, area.right, area.top + p.dp(52.f)),
                    L"Маршруты", L"Управляйте трафиком приложений и сайтов");

    D2D1_RECT_F list = D2D1::RectF(area.left, area.top + p.dp(62.f), area.right, area.bottom);
    p.pushClip(list);
    const float dy = -c.scroll;
    p.offset(0, dy);
    c.ui.offsetY = dy;

    const float width = list.right - list.left - p.dp(10.f);
    const float start = list.top + p.dp(4.f);
    const auto sites = [&](D2D1_RECT_F column, float y, float w) {
        y = drawProfiles(c, column, y, w);
        if (!c.state.routing.active()) {
            y = drawSiteMode(c, column, y, w);
            if (c.state.routing.siteMode == SiteMode::Bypass) y = drawPresets(c, column, y, w);
            y = drawDomains(c, column, y, w);
        }
        return drawPinned(c, column, y, w);
    };
    float y = 0.f;
    if (width >= p.dp(850.f)) {
        const float gap = p.dp(20.f);
        const float siteWidth = (width - gap * 2.f) * .53f;
        const float split = list.left + siteWidth;
        const auto websites = D2D1::RectF(list.left, list.top, split, list.bottom);
        const auto programs = D2D1::RectF(split + gap * 2.f, list.top, list.left + width, list.bottom);
        const float appsWidth = programs.right - programs.left;
        p.line(D2D1::Point2F(split + gap, start - dy), D2D1::Point2F(split + gap, list.bottom - dy), theme::strokeStrong());
        sectionTitle(c, websites, start, siteWidth, L"Правила сайтов");
        const float lastSite = sites(websites, start + p.dp(42.f), siteWidth);
        const float mode = drawMode(c, programs, start, appsWidth);
        y = std::max(lastSite, drawApps(c, programs, mode, appsWidth, dy));
    } else {
        y = drawMode(c, list, start, width);
        y = sites(list, y, width);
        y = drawApps(c, list, y, width, dy);
    }

    const float contentHeight = y - list.top + p.dp(20.f);
    p.resetOffset();
    c.ui.offsetY = 0.f;
    p.popClip();
    w::scrollbar(c.ui, list, contentHeight, c.scroll);
    return contentHeight;
}

float RoutesView::drawMode(ViewContext& c, D2D1_RECT_F list, float y, float width) {
    Painter& p = c.p;
    const Routing& routing = c.state.routing;
    sectionTitle(c, list, y, width, L"Правила приложений");
    y += p.dp(36.f);
    const wchar_t* names[] = {L"Все программы", L"Только выбранные", L"Кроме выбранных"};
    const wchar_t* details[] = {L"Весь трафик через VPN", L"VPN для вашего списка", L"Ваш список идёт напрямую"};
    const bool stacked = width < p.dp(610.f);
    const float gap = p.dp(7.f);
    const float row = p.dp(stacked ? 48.f : 69.f);
    const float cell = stacked ? width : (width - 2.f * gap) / 3.f;
    for (int i = 0; i < 3; ++i) {
        const float x = list.left + (stacked ? 0.f : i * (cell + gap));
        const float top = y + (stacked ? i * (row + gap) : 0.f);
        const auto box = D2D1::RectF(x, top, x + cell, top + row);
        const bool selected = static_cast<int>(routing.appMode) == i;
        w::cardButton(c.ui, box, ActModeBase + i, selected);
        w::checkCircle(c.ui, D2D1::Point2F(x + p.dp(21.f), top + p.dp(22.f)), selected);
        p.text(names[i], Font::TitleMedium,
               D2D1::RectF(x + p.dp(42.f), top + p.dp(5.f), box.right - p.dp(6.f), top + p.dp(33.f)),
               theme::text, Align::Left, VAlign::Middle);
        p.text(details[i], Font::BodyMedium,
               D2D1::RectF(x + p.dp(42.f), top + p.dp(30.f), box.right - p.dp(6.f), box.bottom),
               theme::textMuted);
    }
    y += stacked ? row * 3.f + gap * 2.f : row;
    if (routing.appMode == AppMode::Only && routing.apps.empty()) {
        p.text(L"Выберите программы ниже. Пока список пуст, VPN работает для всех.", Font::BodyMedium,
               D2D1::RectF(list.left, y + p.dp(10.f), list.left + width, y + p.dp(40.f)),
               theme::warning, Align::Left, VAlign::Middle);
        y += p.dp(40.f);
    }
    return y + p.dp(28.f);
}

float RoutesView::drawSiteMode(ViewContext& c, D2D1_RECT_F list, float y, float width) {
    Painter& p = c.p;
    const bool onlyListed = c.state.routing.siteMode == SiteMode::Only;
    sectionTitle(c, list, y, width, L"Сайты");
    y += p.dp(36.f);

    const wchar_t* icons[] = { glyph::globe, glyph::shield };
    const wchar_t* titles[] = { L"Все через VPN", L"Только выбранные" };
    const wchar_t* details[] = { L"Список ниже — напрямую", L"Через VPN только список" };
    const float gap = p.dp(12.f);
    const float tileWidth = (width - gap) / 2.f;
    for (int i = 0; i < 2; ++i) {
        const bool selected = (i == 1) == onlyListed;
        const float x = list.left + i * (tileWidth + gap);
        const D2D1_RECT_F tile = D2D1::RectF(x, y, x + tileWidth, y + p.dp(104.f));
        w::cardButton(c.ui, tile, ActSiteModeBase + i, selected);
        p.text(icons[i], Font::Icon,
               D2D1::RectF(x + p.dp(20.f), y + p.dp(16.f), x + p.dp(44.f), y + p.dp(42.f)),
               selected ? theme::accentBright : theme::textMuted, Align::Center, VAlign::Middle);
        w::checkCircle(c.ui, D2D1::Point2F(tile.right - p.dp(25.f), y + p.dp(29.f)), selected);
        p.text(titles[i], Font::TitleMedium,
               D2D1::RectF(x + p.dp(20.f), y + p.dp(52.f), tile.right - p.dp(16.f), y + p.dp(76.f)),
               selected ? theme::text : theme::textSecond, Align::Left, VAlign::Middle);
        p.text(details[i], Font::BodyMedium,
               D2D1::RectF(x + p.dp(20.f), y + p.dp(74.f), tile.right - p.dp(16.f), y + p.dp(96.f)),
               theme::textMuted, Align::Left, VAlign::Middle);
    }
    return y + p.dp(104.f) + p.dp(26.f);
}

float RoutesView::drawPresets(ViewContext& c, D2D1_RECT_F list, float y, float width) {
    Painter& p = c.p;
    const Routing& routing = c.state.routing;
    sectionTitle(c, list, y, width, L"Напрямую, без VPN", L"Готовые правила");
    y += p.dp(36.f);

    const D2D1_RECT_F presets = D2D1::RectF(list.left, y, list.left + width, y + p.dp(164.f));
    w::card(c.ui, presets);
    const SwitchItem items[] = {
        { glyph::bank, L"Банки и Госуслуги", L"Сбер, Т-Банк, Альфа, ВТБ, Госуслуги", routing.bypassBanks, ActBypassBanks },
        { glyph::globe, L"Российские сайты", L".ru, .рф, Яндекс, VK, Mail.ru", routing.directRuSites, ActDirectRu },
    };
    for (int i = 0; i < 2; ++i) {
        const float top = presets.top + p.dp(8.f) + i * p.dp(74.f);
        const D2D1_RECT_F row = D2D1::RectF(presets.left, top, presets.right, top + p.dp(74.f));
        switchRow(c, row, items[i]);
        if (i == 0) {
            w::divider(c.ui, D2D1::RectF(row.left + p.dp(68.f), row.bottom, row.right - p.dp(24.f), row.bottom));
        }
    }
    return presets.bottom + p.dp(28.f);
}

float RoutesView::drawProfiles(ViewContext& c, D2D1_RECT_F list, float y, float width) {
    Painter& p = c.p;
    const auto& profiles = c.state.routing.profiles;
    if (profiles.empty()) return y;
    sectionTitle(c, list, y, width, L"Маршруты провайдера", L"формат Happ");
    y += p.dp(36.f);
    const float rowH = p.dp(78.f);
    const D2D1_RECT_F card = D2D1::RectF(list.left, y, list.left + width,
                                         y + p.dp(8.f) * 2.f + rowH * static_cast<float>(profiles.size()));
    w::card(c.ui, card);
    for (size_t i = 0; i < profiles.size(); ++i) {
        const RoutingProfile& profile = profiles[i];
        const bool on = c.state.routing.activeProfile == profile.name;
        const float top = card.top + p.dp(8.f) + rowH * static_cast<float>(i);
        const D2D1_RECT_F row = D2D1::RectF(card.left, top, card.right, top + rowH);
        const float cy = (row.top + row.bottom) / 2.f;
        const int id = ActProfileBase + static_cast<int>(i);
        const float hover = c.ui.hoverAmount(id);
        if (hover > 0.f) p.round(w::inset(row, p.dp(8.f), p.dp(3.f)), p.dp(12.f), alpha(theme::text, 0.045f * hover));
        c.ui.zone(row, id);

        p.text(glyph::routes, Font::Icon,
               D2D1::RectF(row.left + p.dp(22.f), cy - p.dp(16.f), row.left + p.dp(50.f), cy + p.dp(16.f)),
               on ? theme::accentBright : theme::textMuted, Align::Center, VAlign::Middle);
        float right = row.right - p.dp(94.f);
        if (profile.subscriptionId.empty()) {
            // руками добавленный профиль можно удалить; профиль подписки уходит с ней
            const auto at = D2D1::Point2F(right - p.dp(4.f), cy);
            w::circleButton(c.ui, at, p.dp(16.f), glyph::trash, ActProfileDelete + static_cast<int>(i),
                            theme::textSecond, theme::surface);
            right -= p.dp(44.f);
        }
        p.text(text::wide(profile.name), Font::TitleMedium,
               D2D1::RectF(row.left + p.dp(68.f), cy - p.dp(25.f), right, cy - p.dp(1.f)),
               theme::text, Align::Left, VAlign::Middle);

        // Что профиль делает и что с его базами: качаются, не скачались, чего в базе нет.
        std::wstring detail = text::wide(routing::summary(profile));
        D2D1_COLOR_F tint = theme::textMuted;
        auto status = c.profiles ? c.profiles->find(profile.name) : std::map<std::string, ProfileView>::const_iterator();
        const bool known = c.profiles && status != c.profiles->end();
        if (known && status->second.preparing) {
            detail = L"Загружаются списки сайтов и адресов…";
            tint = theme::warning;
        } else if (known && !status->second.error.empty()) {
            detail = L"Списки не загрузились. " + text::wide(status->second.error);
            tint = theme::danger;
        } else if (known && status->second.missing > 0) {
            detail += L" · " + std::to_wstring(status->second.missing) + L" нет в базе";
        }
        if (!profile.subscriptionId.empty() && !(known && (status->second.preparing || !status->second.error.empty()))) {
            for (const Subscription& sub : c.state.subscriptions) {
                if (sub.id == profile.subscriptionId) detail += L" · из «" + text::wide(sub.name) + L"»";
            }
        }
        p.text(detail, Font::BodyMedium, D2D1::RectF(row.left + p.dp(68.f), cy + p.dp(2.f), right, cy + p.dp(24.f)),
               tint, Align::Left, VAlign::Middle);
        w::toggle(c.ui, D2D1::Point2F(row.right - p.dp(24.f), cy), on, id);
        if (i + 1 < profiles.size()) {
            w::divider(c.ui, D2D1::RectF(row.left + p.dp(68.f), row.bottom, row.right - p.dp(24.f), row.bottom));
        }
    }
    y = card.bottom + p.dp(10.f);
    if (c.state.routing.active()) {
        p.text(L"Пока профиль включён, какие сайты идут мимо VPN, решает он. Программы и yamiko.ru — по вашим правилам.",
               Font::BodyMedium, D2D1::RectF(list.left + p.dp(4.f), y, list.left + width, y + p.dp(22.f)),
               theme::textMuted, Align::Left, VAlign::Middle);
        y += p.dp(26.f);
    }
    return y + p.dp(18.f);
}

float RoutesView::drawPinned(ViewContext& c, D2D1_RECT_F list, float y, float width) {
    Painter& p = c.p;
    sectionTitle(c, list, y, width, L"Всегда через VPN");
    y += p.dp(36.f);
    const D2D1_RECT_F card = D2D1::RectF(list.left, y, list.left + width, y + p.dp(90.f));
    w::card(c.ui, card);
    const SwitchItem item = { glyph::shield, L"yamiko.ru",
                              L"Сайт и все поддомены, даже когда российские сайты напрямую",
                              c.state.routing.yamikoViaVpn, ActYamiko };
    switchRow(c, D2D1::RectF(card.left, card.top + p.dp(8.f), card.right, card.bottom - p.dp(8.f)), item);
    return card.bottom + p.dp(28.f);
}

float RoutesView::drawDomains(ViewContext& c, D2D1_RECT_F list, float y, float width) {
    Painter& p = c.p;
    const auto& domains = c.state.routing.sites();
    const bool onlyListed = c.state.routing.siteMode == SiteMode::Only;
    sectionTitle(c, list, y, width, onlyListed ? L"Эти сайты через VPN" : L"Исключения для сайтов",
                 domains.empty() ? L"" : std::to_wstring(domains.size()) + L" в списке");
    y += p.dp(36.f);

    std::vector<float> chipWidths;
    float lineWidth = 0.f;
    int rows = domains.empty() ? 0 : 1;
    const float availableWidth = width - p.dp(40.f);
    for (const auto& domain : domains) {
        const float chipWidth = std::min(availableWidth,
            p.measure(text::wide(domain), Font::BodyMedium, width).width + p.dp(44.f));
        if (lineWidth > 0.f && lineWidth + chipWidth > availableWidth) { ++rows; lineWidth = 0.f; }
        chipWidths.push_back(chipWidth);
        lineWidth += chipWidth + p.dp(8.f);
    }
    const float height = domains.empty() ? p.dp(120.f) : p.dp(96.f) + rows * p.dp(38.f);
    const D2D1_RECT_F box = D2D1::RectF(list.left, y, list.left + width, y + height);
    w::card(c.ui, box);

    // Ширину кнопки берём по её надписи, поле занимает остальное. С числом в разметке
    // надпись либо резалась многоточием, либо болталась в пустой таблетке.
    const float addWidth = w::buttonWidth(p, L"Добавить", glyph::add, p.dp(48.f));
    const D2D1_RECT_F input = D2D1::RectF(box.left + p.dp(20.f), box.top + p.dp(20.f),
                                         box.right - p.dp(30.f) - addWidth, box.top + p.dp(68.f));
    if (!c.editingDomain && c.editRect != nullptr) *c.editRect = input;
    w::field(c.ui, input, L"Сайт или несколько через запятую", c.editingDomain ? c.editValue : std::wstring(),
             ActDomainField, c.editingDomain ? &c.editState : nullptr);
    w::secondaryButton(c.ui,
                       D2D1::RectF(input.right + p.dp(10.f), input.top, box.right - p.dp(20.f), input.bottom),
                       L"Добавить", glyph::add, ActDomainAdd);

    if (domains.empty()) {
        p.text(onlyListed ? L"Сайт и его поддомены пойдут через VPN. Список можно вставить через Ctrl+V."
                          : L"Сайт и его поддомены будут открываться напрямую. Список можно вставить через Ctrl+V.",
               Font::BodyMedium,
               D2D1::RectF(input.left, input.bottom + p.dp(10.f), box.right - p.dp(20.f), box.bottom - p.dp(12.f)),
               theme::textMuted, Align::Left, VAlign::Middle);
    } else {
        float chipX = input.left;
        float chipY = input.bottom + p.dp(16.f);
        for (size_t i = 0; i < domains.size(); ++i) {
            const float chipWidth = chipWidths[i];
            if (chipX > input.left && chipX + chipWidth > box.right - p.dp(20.f)) {
                chipX = input.left;
                chipY += p.dp(38.f);
            }
            const D2D1_RECT_F chip = D2D1::RectF(chipX, chipY, chipX + chipWidth, chipY + p.dp(30.f));
            const int id = ActDomainBase + static_cast<int>(i);
            const float hover = c.ui.hoverAmount(id);
            // Удаляет только крестик: раньше кнопкой был весь чип, и промах мимо
            // соседнего сайта молча убирал его из списка.
            const D2D1_RECT_F cross = D2D1::RectF(chip.right - p.dp(28.f), chip.top + p.dp(3.f),
                                                  chip.right - p.dp(4.f), chip.bottom - p.dp(3.f));
            p.round(chip, p.dp(8.f), theme::surfaceHigh);
            p.roundBorder(chip, p.dp(8.f), w::mix(theme::stroke(), alpha(theme::danger, 0.40f), hover));
            if (hover > 0.f) p.round(cross, p.dp(6.f), alpha(theme::danger, 0.16f * hover));
            p.text(text::wide(domains[i]), Font::BodyMedium,
                   D2D1::RectF(chip.left + p.dp(12.f), chip.top, chip.right - p.dp(29.f), chip.bottom),
                   theme::textSecond, Align::Left, VAlign::Middle);
            p.text(glyph::close, Font::Icon, cross,
                   w::mix(theme::textMuted, theme::danger, hover), Align::Center, VAlign::Middle);
            c.ui.zone(cross, id);
            chipX += chipWidth + p.dp(8.f);
        }
    }
    return box.bottom + p.dp(28.f);
}

float RoutesView::drawApps(ViewContext& c, D2D1_RECT_F list, float y, float width, float dy) {
    Painter& p = c.p;
    const Routing& routing = c.state.routing;
    if (routing.appMode == AppMode::All) return y;

    sectionTitle(c, list, y, width,
                 routing.appMode == AppMode::Only ? L"Программы через VPN" : L"Программы без VPN",
                 L"Выбрано: " + std::to_wstring(routing.apps.size()));
    y += p.dp(36.f);

    // Справа кружок обновления и кнопка выбора файла, поле забирает остаток строки.
    const float pickWidth = w::buttonWidth(p, L"Добавить с диска", glyph::folder, p.dp(48.f));
    const float right = list.left + width;
    const D2D1_RECT_F searchBox = D2D1::RectF(list.left, y, right - pickWidth - p.dp(60.f), y + p.dp(48.f));
    const bool editingSearch = c.editAction == ActAppSearch;
    w::field(c.ui, searchBox, L"Найти программу…", editingSearch ? c.editValue : c.appSearch,
             ActAppSearch, editingSearch ? &c.editState : nullptr);
    w::circleButton(c.ui, D2D1::Point2F(searchBox.right + p.dp(30.f), y + p.dp(24.f)), p.dp(21.f),
                    glyph::refresh, ActAppsRefresh, c.appsLoading ? theme::accentBright : theme::textSecond,
                    theme::surface);
    w::secondaryButton(c.ui, D2D1::RectF(right - pickWidth, y, right, y + p.dp(48.f)),
                       L"Добавить с диска", glyph::folder, ActAppPick);
    y += p.dp(62.f);

    const std::string search = text::lower(text::narrow(c.appSearch));
    const std::wstring searchWide = text::lowerW(c.appSearch);
    size_t found = 0;
    // Выбранные наверху: их проверяют чаще всего, и в списке из сотни программ
    // искать свою галочку прокруткой неудобно.
    const std::unordered_set<std::string_view> selected(routing.apps.begin(), routing.apps.end());
    std::vector<size_t> order;
    order.reserve(c.apps.size());
    for (size_t i = 0; i < c.apps.size(); ++i) {
        if (selected.contains(c.apps[i].exe)) order.push_back(i);
    }
    for (size_t i = 0; i < c.apps.size(); ++i) {
        if (!selected.contains(c.apps[i].exe)) order.push_back(i);
    }
    for (size_t i : order) {
        const processes::Item& app = c.apps[i];
        // ищем и по файлу, и по названию: "хром" найдёт Google Chrome только так
        if (!search.empty() && app.exe.find(search) == std::string::npos &&
            text::lowerW(app.title).find(searchWide) == std::wstring::npos) continue;
        ++found;
        const D2D1_RECT_F row = D2D1::RectF(list.left, y, list.left + width, y + p.dp(68.f));
        y = row.bottom + p.dp(4.f);
        if (row.bottom + dy < list.top || row.top + dy > list.bottom) continue;

        const bool checked = selected.contains(app.exe);
        const int id = ActAppBase + static_cast<int>(i);
        const float hover = c.ui.hoverAmount(id);
        if (checked || hover > 0.f) {
            p.round(row, p.dp(12.f), checked ? alpha(theme::accent, 0.07f + hover * 0.06f)
                                            : alpha(theme::text, 0.045f * hover));
        }
        if (checked) p.roundBorder(row, p.dp(12.f), alpha(theme::accent, 0.16f));

        const float cy = (row.top + row.bottom) / 2.f;
        const D2D1_RECT_F badge = D2D1::RectF(row.left + p.dp(14.f), cy - p.dp(19.f),
                                             row.left + p.dp(52.f), cy + p.dp(19.f));
        p.round(badge, p.dp(10.f), theme::surfaceHigh);
        p.text(fmt::initial(app.title), Font::TitleMedium, badge,
               checked ? theme::accentBright : theme::textSecond, Align::Center, VAlign::Middle);
        p.text(app.title, Font::TitleMedium,
               D2D1::RectF(row.left + p.dp(66.f), cy - p.dp(24.f), row.right - p.dp(64.f), cy),
               theme::text, Align::Left, VAlign::Middle);
        p.text(text::wide(app.exe), Font::BodyMedium,
               D2D1::RectF(row.left + p.dp(66.f), cy + p.dp(2.f), row.right - p.dp(64.f), cy + p.dp(24.f)),
               theme::textMuted, Align::Left, VAlign::Middle);
        w::checkCircle(c.ui, D2D1::Point2F(row.right - p.dp(28.f), cy), checked);
        c.ui.zone(row, id);
    }
    if (found == 0) {
        p.text(c.appsLoading ? L"Загружаем список программ…" : L"Ничего не найдено. Откройте программу или добавьте её с диска.",
               Font::BodyMedium, D2D1::RectF(list.left + p.dp(14.f), y, list.left + width, y + p.dp(64.f)),
               theme::textMuted, Align::Left, VAlign::Middle);
        y += p.dp(64.f);
    }
    return y;
}
