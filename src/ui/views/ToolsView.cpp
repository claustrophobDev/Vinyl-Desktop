#include "ui/views/ToolsView.h"

#include <algorithm>

#include "core/Text.h"
#include "ui/Actions.h"
#include "ui/Theme.h"

namespace {

float wifiPage(Ui& ui, D2D1_RECT_F area, const FeatureSettings& prefs, const wifi::Network& network) {
    auto& p = *ui.p;
    const float pad = p.dp(18.f);
    const auto card = D2D1::RectF(area.left, area.top, area.right, area.top + p.dp(145.f));
    w::card(ui, card);
    const auto networkName = network.unavailable ? L"Windows не сообщила имя сети" : network.ssid.empty() ? L"Wi-Fi не подключён" :
                             prefs.stream ? L"Текущая сеть скрыта" : text::wide(network.ssid);
    const float x = card.left + pad, right = card.right - pad;
    w::sectionLabel(ui, D2D1::RectF(x, card.top + p.dp(12.f), right, card.top + p.dp(31.f)), L"Текущая сеть");
    p.text(networkName, Font::TitleLarge, D2D1::RectF(x, card.top + p.dp(33.f), right, card.top + p.dp(66.f)), theme::text);
    const float h = p.dp(34.f);
    const float refresh = w::buttonWidth(p, L"Обновить", glyph::refresh, h);
    const float y = card.bottom - h - pad;
    w::secondaryButton(ui, D2D1::RectF(x, y, x + refresh, y + h), L"Обновить", glyph::refresh, ActWifiRefresh);
    const bool already = std::find(prefs.wifi.begin(), prefs.wifi.end(), network.ssid) != prefs.wifi.end();
    if (!network.ssid.empty() && !already && prefs.wifi.size() < features::kWifiLimit) {
        const float addX = x + refresh + p.dp(8.f);
        const float width = w::buttonWidth(p, L"Добавить эту сеть", glyph::add, h);
        w::primaryButton(ui, D2D1::RectF(addX, y, addX + width, y + h), L"Добавить эту сеть", glyph::add, ActWifiAdd);
    }
    const float listTop = card.bottom + p.dp(18.f);
    p.text(L"Сети для автоподключения", Font::TitleMedium,
           D2D1::RectF(area.left, listTop, area.right, listTop + p.dp(30.f)), theme::text);
    float row = listTop + p.dp(36.f);
    if (prefs.wifi.empty()) {
        p.text(L"Список пуст", Font::BodyMedium, D2D1::RectF(area.left, row, area.right, row + p.dp(28.f)), theme::textMuted);
        row += p.dp(28.f);
    }
    for (size_t i = 0; i < prefs.wifi.size(); ++i) {
        const auto box = D2D1::RectF(area.left, row, area.right, row + p.dp(46.f));
        if (p.visible(box)) {
            w::card(ui, box);
            const std::wstring title = prefs.stream ? L"Сеть " + std::to_wstring(i + 1) : text::wide(prefs.wifi[i]);
            p.text(title, Font::BodyLarge, D2D1::RectF(x, box.top, right - p.dp(45.f), box.bottom),
                   theme::text, Align::Left, VAlign::Middle);
            w::circleButton(ui, D2D1::Point2F(right - p.dp(14.f), row + p.dp(23.f)), p.dp(14.f),
                            glyph::trash, ActWifiRemove + static_cast<int>(i), theme::textMuted, theme::surfaceHigh);
        }
        row = box.bottom + p.dp(7.f);
    }
    return row + p.dp(8.f);
}

void streamCard(Ui& ui, D2D1_RECT_F r, bool enabled) {
    auto& p = *ui.p;
    w::card(ui, r);
    const float x = r.left + p.dp(18.f), right = r.right - p.dp(18.f);
    p.text(enabled ? L"Режим стрима включён" : L"Режим стрима выключен", Font::TitleMedium,
           D2D1::RectF(x, r.top + p.dp(15.f), right, r.top + p.dp(43.f)), theme::text);
    p.paragraph(L"Адреса, имена серверов и подписок скрываются в Vinyl и в трее. Журналы и поля с ключами доступны после выключения режима.",
                Font::BodyMedium, D2D1::RectF(x, r.top + p.dp(48.f), right, r.bottom - p.dp(58.f)), theme::textMuted);
    const auto name = enabled ? L"Выключить режим стрима" : L"Включить режим стрима";
    const float width = w::buttonWidth(p, name, glyph::shield, p.dp(36.f));
    w::primaryButton(ui, D2D1::RectF(x, r.bottom - p.dp(49.f), x + width, r.bottom - p.dp(13.f)),
                     name, glyph::shield, ActStreamToggle);
}

} // namespace

float drawTools(Ui& ui, D2D1_RECT_F area, float scroll, ToolPage page,
                const FeatureSettings& prefs, const wifi::Network& network) {
    auto& p = *ui.p;
    w::screenHeader(ui, D2D1::RectF(area.left, area.top, area.right, area.top + p.dp(52.f)),
                    L"Инструменты", L"Wi-Fi и режим стрима");
    const auto viewport = D2D1::RectF(area.left, area.top + p.dp(62.f), area.right, area.bottom);
    p.pushClip(viewport);
    p.offset(0.f, -scroll);
    ui.offsetY = -scroll;
    const float right = viewport.right - p.dp(12.f);
    const float width = right - viewport.left;
    const bool split = width >= p.dp(580.f);
    const float rail = split ? p.dp(183.f) : (width - p.dp(8.f)) * .5f;
    const wchar_t* names[] = {L"Автоподключение", L"Режим стрима"};
    for (int i = 0; i < 2; ++i) {
        const float x = viewport.left + (split ? 0.f : i * (rail + p.dp(8.f)));
        const float y = viewport.top + (split ? i * p.dp(52.f) : 0.f);
        const auto row = D2D1::RectF(x, y, x + rail, y + p.dp(44.f));
        w::cardButton(ui, row, ActToolsWifi + i, i == static_cast<int>(page));
        p.text(names[i], Font::LabelLarge, w::inset(row, p.dp(11.f), 0.f), theme::text, Align::Left, VAlign::Middle);
    }
    const float left = viewport.left + (split ? rail + p.dp(23.f) : 0.f);
    const float top = viewport.top + (split ? 0.f : p.dp(56.f));
    const auto panel = D2D1::RectF(left, top, right, top + p.dp(187.f));
    float bottom = panel.bottom;
    if (page == ToolPage::Wifi) bottom = wifiPage(ui, panel, prefs, network);
    else streamCard(ui, panel, prefs.stream);

    p.resetOffset();
    p.popClip();
    ui.offsetY = 0.f;
    const float height = bottom - viewport.top;
    w::scrollbar(ui, viewport, height, scroll);
    return height;
}

void drawPrivatePage(Ui& ui, D2D1_RECT_F area) {
    auto& p = *ui.p;
    w::screenHeader(ui, D2D1::RectF(area.left, area.top, area.right, area.top + p.dp(52.f)),
                    L"Режим стрима", L"Этот экран содержит приватные данные");
    streamCard(ui, D2D1::RectF(area.left, area.top + p.dp(62.f), area.right, area.top + p.dp(240.f)), true);
}
