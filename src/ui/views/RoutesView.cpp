#include "ui/views/RoutesView.h"

#include "core/Text.h"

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
    float y = list.top + p.dp(8.f);
    y = drawMode(c, list, y, width);
    y = drawSiteMode(c, list, y, width);
    // Готовые наборы говорят "пустить мимо VPN". В режиме, где мимо идет вообще все,
    // они просто ни о чем, поэтому и не показываем.
    if (c.state.routing.siteMode == SiteMode::Bypass) y = drawPresets(c, list, y, width);
    y = drawDomains(c, list, y, width);
    y = drawApps(c, list, y, width, dy);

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
    sectionTitle(c, list, y, width, L"Режим подключения");
    y += p.dp(36.f);

    const wchar_t* icons[] = { glyph::globe, glyph::apps, glyph::routes };
    const wchar_t* titles[] = { L"Все программы", L"Только выбранные", L"Кроме выбранных" };
    const wchar_t* details[] = { L"Весь трафик через VPN", L"VPN для вашего списка", L"Ваш список — напрямую" };
    const float gap = p.dp(12.f);
    const float tileWidth = (width - gap * 2.f) / 3.f;
    for (int i = 0; i < 3; ++i) {
        const bool selected = static_cast<int>(routing.appMode) == i;
        const float x = list.left + i * (tileWidth + gap);
        const D2D1_RECT_F tile = D2D1::RectF(x, y, x + tileWidth, y + p.dp(126.f));
        w::cardButton(c.ui, tile, ActModeBase + i, selected);
        p.text(icons[i], Font::Icon,
               D2D1::RectF(x + p.dp(20.f), y + p.dp(17.f), x + p.dp(44.f), y + p.dp(43.f)),
               selected ? theme::accentBright : theme::textMuted, Align::Center, VAlign::Middle);
        w::checkCircle(c.ui, D2D1::Point2F(tile.right - p.dp(25.f), y + p.dp(30.f)), selected);
        p.text(titles[i], Font::TitleMedium,
               D2D1::RectF(x + p.dp(20.f), y + p.dp(58.f), tile.right - p.dp(16.f), y + p.dp(82.f)),
               theme::text, Align::Left, VAlign::Middle);
        p.text(details[i], Font::BodyMedium,
               D2D1::RectF(x + p.dp(20.f), y + p.dp(86.f), tile.right - p.dp(16.f), y + p.dp(108.f)),
               selected ? theme::textSecond : theme::textMuted, Align::Left, VAlign::Middle);
    }
    y += p.dp(126.f);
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
    const wchar_t* details[] = { L"Список ниже — напрямую", L"Всё напрямую, список — через VPN" };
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

float RoutesView::drawDomains(ViewContext& c, D2D1_RECT_F list, float y, float width) {
    Painter& p = c.p;
    const auto& domains = c.state.routing.directDomains;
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
    w::field(c.ui, input, L"Домен, например kinopoisk.ru", c.editingDomain ? c.editValue : std::wstring(),
             ActDomainField, c.editingDomain ? &c.editState : nullptr);
    w::secondaryButton(c.ui,
                       D2D1::RectF(input.right + p.dp(10.f), input.top, box.right - p.dp(20.f), input.bottom),
                       L"Добавить", glyph::add, ActDomainAdd);

    if (domains.empty()) {
        p.text(L"Сайт и его поддомены будут открываться напрямую.", Font::BodyMedium,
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
            p.round(chip, p.dp(8.f), w::mix(theme::surfaceHigh, alpha(theme::danger, 0.10f), hover));
            p.roundBorder(chip, p.dp(8.f), w::mix(theme::stroke(), alpha(theme::danger, 0.40f), hover));
            p.text(text::wide(domains[i]), Font::BodyMedium,
                   D2D1::RectF(chip.left + p.dp(12.f), chip.top, chip.right - p.dp(27.f), chip.bottom),
                   theme::textSecond, Align::Left, VAlign::Middle);
            p.text(glyph::close, Font::Icon,
                   D2D1::RectF(chip.right - p.dp(26.f), chip.top, chip.right - p.dp(7.f), chip.bottom),
                   w::mix(theme::textMuted, theme::danger, hover), Align::Center, VAlign::Middle);
            c.ui.zone(chip, id);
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
    size_t found = 0;
    for (size_t i = 0; i < c.apps.size(); ++i) {
        const processes::Item& app = c.apps[i];
        if (!search.empty() && app.exe.find(search) == std::string::npos) continue;
        ++found;
        const D2D1_RECT_F row = D2D1::RectF(list.left, y, list.left + width, y + p.dp(68.f));
        y = row.bottom + p.dp(4.f);
        if (row.bottom + dy < list.top || row.top + dy > list.bottom) continue;

        const bool checked = std::find(routing.apps.begin(), routing.apps.end(), app.exe) != routing.apps.end();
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
        p.text(app.title.substr(0, 1), Font::TitleMedium, badge,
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
