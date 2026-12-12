#include "ui/views/SettingsView.h"

#include "ui/DesktopShell.h"

#include "app/Install.h"
#include "core/Text.h"
#include "ui/Atmosphere.h"
#include "ui/Sakura.h"

#include <algorithm>
#include <cmath>

namespace {

float sectionIntro(ViewContext& c, D2D1_RECT_F list, float& y, float width,
                   const wchar_t* title, const wchar_t* first, const wchar_t* second) {
    Painter& p = c.p;
    const auto label = D2D1::RectF(list.left, y, list.left + width, y + p.dp(27.f));
    p.text(title, Font::TitleMedium, label, theme::text, Align::Left, VAlign::Middle);
    if (*first && width >= p.dp(540.f)) {
        const auto hint = D2D1::RectF(list.left + width * .42f, y, list.left + width, label.bottom);
        const auto explanation = *second ? std::wstring(first) + L" " + second : std::wstring(first);
        p.text(explanation, Font::BodyMedium, hint, theme::textMuted, Align::Right, VAlign::Middle);
    }
    y += p.dp(35.f);
    return list.left;
}

// Кнопка по ширине своего текста, но не дальше limit. Возвращает ширину, чтобы
// следующую можно было поставить вплотную: ряд кнопок с числами в разметке разъезжается
// от любой правки надписи.
float buttonRow(ViewContext& c, float x, float y, float height, float limit,
                const wchar_t* text, const wchar_t* icon, int id) {
    Painter& p = c.p;
    const float want = w::buttonWidth(p, text, icon, height);
    const float actual = std::max(p.dp(48.f), std::min(want, limit - x));
    w::secondaryButton(c.ui, D2D1::RectF(x, y, x + actual, y + height), text, icon, id);
    return actual;
}

// Цвет строки журнала. Ядро пишет ERROR про каждое отдельное соединение, которое не
// открылось или оборвалось: сайт не ответил, вкладку закрыли. Это обычная жизнь сети,
// а не поломка VPN, и красный журнал пугал зря. Такие строки серые; красным — только
// то, что правда мешает работать: ядро не стартовало, сервер или DNS отказали.
D2D1_COLOR_F logTone(const std::wstring& line) {
    const auto has = [&line](const wchar_t* part) { return line.find(part) != std::wstring::npos; };
    if (has(L"FATAL") || has(L"PANIC")) return theme::danger;
    if (has(L"ERROR")) {
        const bool oneConnection = has(L"] connection: ") || has(L"process connection from");
        return oneConnection ? theme::textMuted : theme::danger;
    }
    if (has(L"WARN")) return theme::warning;
    return theme::textSecond;
}

// Плитка темы: окно в миниатюре её же красками — боковая панель, пластинка, кнопка
// и атмосфера темы вокруг. Рамку и подпись рисуем текущей темой: плитка живёт
// в нынешнем окне, а не в будущем.
void themeTile(ViewContext& c, D2D1_RECT_F r, const theme::Palette& pal, bool selected, int id) {
    Painter& p = c.p;
    const auto& col = pal.colors;
    const float hover = c.ui.hoverAmount(id);
    const float radius = p.dp(14.f);
    const D2D1_RECT_F preview = D2D1::RectF(r.left, r.top, r.right, r.bottom - p.dp(54.f));
    const float pw = preview.right - preview.left;
    const float ph = preview.bottom - preview.top;
    const D2D1_COLOR_F light = col[theme::Light];

    p.roundGradient(preview, radius, col[theme::HeroTop], col[theme::BackgroundDeep], Grad::Vertical);
    p.pushClip(w::inset(preview, p.dp(1.f), p.dp(1.f)));
    atmosphere::previewBack(p, preview, pal);
    // боковая панель с тремя пунктами, первый выбран
    const D2D1_RECT_F side = D2D1::RectF(preview.left + p.dp(6.f), preview.top + p.dp(6.f),
                                         preview.left + pw * .2f, preview.bottom - p.dp(6.f));
    p.round(side, p.dp(9.f), w::alpha(col[theme::Sidebar], .92f));
    for (int i = 0; i < 3; ++i) {
        const float top = side.top + p.dp(12.f + 14.f * i);
        p.round(D2D1::RectF(side.left + p.dp(6.f), top, side.right - p.dp(6.f), top + p.dp(6.f)), p.dp(3.f),
                i == 0 ? col[theme::Accent] : w::alpha(col[theme::TextMuted], .45f));
    }
    // пластинка на опорном диске
    const float disc = std::min(ph * .32f, pw * .17f);
    const auto center = D2D1::Point2F(side.right + (preview.right - side.right) * .3f, preview.top + ph * .56f);
    p.glow(center, disc * 1.9f, col[theme::Accent], .14f);
    p.circleGradient(center, disc * 1.07f, col[theme::PlatterTop], col[theme::PlatterBottom]);
    p.circle(center, disc, col[theme::Vinyl]);
    for (int i = 0; i < 4; ++i) p.ring(center, disc * (.5f + .12f * i), w::alpha(light, .06f), p.dp(.6f));
    p.circleGradient(center, disc * .34f, col[theme::RecordLabelTop], col[theme::RecordLabelBottom]);
    if (pal.atmosphere == theme::Atmosphere::Sakura) sakura::label(p, center, disc * .40f, c.time * 18.f);
    // заголовок, подпись и главная кнопка справа
    const float tx = center.x + disc * 1.4f;
    const float tw = preview.right - p.dp(10.f) - tx;
    if (tw > p.dp(24.f)) {
        const float ty = preview.top + ph * .36f;
        p.round(D2D1::RectF(tx, ty, tx + tw * .8f, ty + p.dp(6.f)), p.dp(3.f), w::alpha(col[theme::Text], .9f));
        p.round(D2D1::RectF(tx, ty + p.dp(11.f), tx + tw, ty + p.dp(15.f)), p.dp(2.f), w::alpha(col[theme::TextMuted], .7f));
        const D2D1_RECT_F pill = D2D1::RectF(tx, ty + p.dp(24.f), tx + tw * .75f, ty + p.dp(38.f));
        p.roundGradient(pill, p.dp(7.f), col[theme::Primary], col[theme::AccentDeep], Grad::Horizontal);
    }
    atmosphere::previewFront(p, preview, pal, c.time);
    p.popClip();

    // рамка: у выбранной — акцент, под мышкой — ярче
    if (selected) {
        p.roundBorder(w::inset(preview, -p.dp(1.f), -p.dp(1.f)), radius + p.dp(1.f), theme::accent, p.dp(2.f));
        w::checkCircle(c.ui, D2D1::Point2F(preview.right - p.dp(16.f), preview.top + p.dp(16.f)), true);
    } else {
        p.roundBorder(preview, radius, hover > 0.f ? theme::strokeStrong() : theme::stroke(), p.dp(1.f + hover * .5f));
    }
    p.text(pal.title, Font::TitleMedium,
           D2D1::RectF(r.left + p.dp(4.f), preview.bottom + p.dp(9.f), r.right, preview.bottom + p.dp(31.f)),
           selected ? theme::text : theme::textSecond, Align::Left, VAlign::Middle);
    p.text(pal.subtitle, Font::BodyMedium,
           D2D1::RectF(r.left + p.dp(4.f), preview.bottom + p.dp(31.f), r.right, r.bottom),
           theme::textMuted, Align::Left, VAlign::Middle);
    c.ui.zone(r, id);
}

} // namespace

float SettingsView::draw(ViewContext& c, D2D1_RECT_F area) {
    Painter& p = c.p;
    w::screenHeader(c.ui, D2D1::RectF(area.left, area.top, area.right, area.top + p.dp(52.f)),
                    L"Настройки", L"Подключение, приватность и диагностика");

    const float bandTop = area.top + p.dp(62.f);
    const auto list = D2D1::RectF(area.left, area.top + desktop::headerInset(p, Tab::Settings), area.right, area.bottom);
    const float fullWidth = list.right - list.left - p.dp(10.f);
    const bool wide = fullWidth >= p.dp(630.f);
    const wchar_t* labels[] = {L"Подключение", L"Оформление", L"DNS", L"Резервная копия", L"Журнал", L"О программе"};
    const wchar_t* shortLabels[] = {L"VPN", L"Тема", L"DNS", L"Копия", L"Журнал", L"Vinyl"};
    p.pushClip(list);
    p.offset(0.f, -c.scroll);
    c.ui.offsetY = -c.scroll;
    float y = list.top + p.dp(8.f);
    using Section = float (SettingsView::*)(ViewContext&, D2D1_RECT_F, float, float);
    const Section drawSection[] = {&SettingsView::drawConnection, &SettingsView::drawAppearance, &SettingsView::drawDns,
        &SettingsView::drawBackup, &SettingsView::drawLog, &SettingsView::drawFooter};
    for (int i = 0; i < sectionCount; ++i) {
        sections_[i] = std::max(0.f, y - list.top - p.dp(8.f));
        y = (this->*drawSection[i])(c, list, y, fullWidth);
    }

    const float contentHeight = y - list.top + p.dp(24.f);
    p.resetOffset();
    c.ui.offsetY = 0.f;
    p.popClip();
    int section = 0;
    for (int i = 1; i < sectionCount; ++i) {
        if (c.scroll + p.dp(12.f) >= sections_[i]) section = i;
    }
    const float gap = p.dp(5.f);
    const float cell = (fullWidth - (sectionCount - 1) * gap) / sectionCount;
    for (int i = 0; i < sectionCount; ++i) {
        const float x = area.left + i * (cell + gap);
        const auto tile = D2D1::RectF(x, bandTop, x + cell, bandTop + p.dp(34.f));
        const int id = ActSettingsSection + i;
        if (i == section || c.ui.isHot(id))
            p.round(tile, p.dp(8.f), i == section ? theme::surfaceHigh : theme::surfaceTop);
        p.text(wide ? labels[i] : shortLabels[i], Font::LabelMedium, tile,
               i == section ? theme::accentBright : theme::textSecond, Align::Center, VAlign::Middle);
        c.ui.zone(tile, id);
    }
    p.line(D2D1::Point2F(area.left, list.top - p.dp(5.f)), D2D1::Point2F(area.right, list.top - p.dp(5.f)), theme::strokeStrong());

    w::scrollbar(c.ui, list, contentHeight, c.scroll);
    return contentHeight;
}

float SettingsView::drawConnection(ViewContext& c, D2D1_RECT_F list, float y, float width) {
    Painter& p = c.p;
    const Settings& settings = c.state.settings;
    const float left = sectionIntro(c, list, y, width, L"Подключение",
                                    L"", L"");

    // Режим стоит первым: от него зависит, спросит ли программа права администратора
    const bool tunnel = settings.transport == Transport::Tunnel;
    const D2D1_RECT_F modeCard = D2D1::RectF(left, y, list.left + width, y + p.dp(132.f));
    w::card(c.ui, modeCard);
    p.text(L"РЕЖИМ VPN", Font::LabelSmall,
           D2D1::RectF(modeCard.left + p.dp(22.f), modeCard.top + p.dp(16.f),
                       modeCard.right - p.dp(22.f), modeCard.top + p.dp(34.f)),
           theme::textMuted, Align::Left, VAlign::Middle);
    w::segmented(c.ui, D2D1::RectF(modeCard.left + p.dp(18.f), modeCard.top + p.dp(40.f),
                                   modeCard.right - p.dp(18.f), modeCard.top + p.dp(88.f)),
                 { L"Туннель", L"Системный прокси" }, tunnel ? 0 : 1, ActTransportBase);
    p.text(tunnel ? L"Весь трафик системы. При подключении понадобятся права администратора"
                  : L"Без прав администратора, но только программы, которые ходят через прокси винды",
           Font::BodyMedium,
           D2D1::RectF(modeCard.left + p.dp(22.f), modeCard.top + p.dp(96.f),
                       modeCard.right - p.dp(22.f), modeCard.bottom - p.dp(10.f)),
           theme::textMuted, Align::Left, VAlign::Middle);
    y = modeCard.bottom + p.dp(14.f);
    struct Item {
        const wchar_t* icon;
        const wchar_t* title;
        const wchar_t* subtitle;
        bool on;
        int id;
    };
    const Item items[] = {
        { glyph::power, L"Подключать при запуске", L"Включать VPN при открытии Vinyl", settings.autoConnect, ActAutoConnect },
        { glyph::play, L"Запускать вместе с Windows", L"Появляться в трее сразу после входа", c.autostart, ActAutostart },
        { glyph::globe, L"Поддержка IPv6", L"Использовать IPv6-адреса для приложений", settings.ipv6, ActIpv6 },
        { glyph::shield, L"Блокировка при обрыве",
          tunnel ? L"Фильтры Windows действуют до отключения или выхода из Vinyl" : L"Доступна только в режиме «Туннель»",
          settings.killSwitch && tunnel, tunnel ? ActKillSwitch : ActNone },
        { glyph::restore, L"Страховка от обрывов",
          settings.failover ? L"Переход на запасной и возврат могут менять внешний IP"
                            : L"Один сервер без автосмены IP со стороны Vinyl — выберите его вручную",
          settings.failover, ActFailover },
    };
    const int count = (int)(sizeof(items) / sizeof(items[0]));
    const D2D1_RECT_F card = D2D1::RectF(left, y, list.left + width, y + p.dp(7.f + 82.f * count + 7.f));
    w::card(c.ui, card);
    for (int i = 0; i < count; ++i) {
        const float top = card.top + p.dp(7.f) + i * p.dp(82.f);
        const D2D1_RECT_F row = D2D1::RectF(card.left, top, card.right, top + p.dp(82.f));
        const float hover = c.ui.hoverAmount(items[i].id);
        if (hover > 0.f) {
            p.round(w::inset(row, p.dp(7.f), p.dp(3.f)), p.dp(12.f), w::alpha(theme::text, 0.045f * hover));
        }
        const float cy = (row.top + row.bottom) / 2.f;
        p.text(items[i].icon, Font::Icon,
               D2D1::RectF(row.left + p.dp(20.f), cy - p.dp(15.f), row.left + p.dp(46.f), cy + p.dp(15.f)),
               items[i].on ? theme::accentBright : theme::textMuted, Align::Center, VAlign::Middle);
        p.text(items[i].title, Font::TitleMedium,
               D2D1::RectF(row.left + p.dp(62.f), cy - p.dp(25.f), row.right - p.dp(86.f), cy),
               theme::text, Align::Left, VAlign::Middle);
        p.text(items[i].subtitle, Font::BodyMedium,
               D2D1::RectF(row.left + p.dp(62.f), cy + p.dp(4.f), row.right - p.dp(86.f), cy + p.dp(25.f)),
               theme::textMuted, Align::Left, VAlign::Middle);
        w::toggle(c.ui, D2D1::Point2F(row.right - p.dp(22.f), cy), items[i].on, items[i].id);
        c.ui.zone(row, items[i].id);
        if (i < count - 1) {
            w::divider(c.ui, D2D1::RectF(row.left + p.dp(62.f), row.bottom, row.right - p.dp(22.f), row.bottom));
        }
    }
    const float networkTop = card.bottom + p.dp(14.f);
    const D2D1_RECT_F networkCard = D2D1::RectF(left, networkTop, list.left + width, networkTop + p.dp(122.f));
    w::card(c.ui, networkCard);
    p.text(L"Выход в интернет", Font::TitleMedium,
        D2D1::RectF(networkCard.left + p.dp(22.f), networkCard.top + p.dp(14.f), networkCard.right - p.dp(22.f), networkCard.top + p.dp(38.f)),
        theme::text);
    const auto networkName = settings.outboundInterface.empty() ? std::wstring(L"Автоматически") : text::wide(settings.outboundInterface);
    w::secondaryButton(c.ui, D2D1::RectF(networkCard.left + p.dp(18.f), networkCard.top + p.dp(48.f), networkCard.right - p.dp(18.f), networkCard.top + p.dp(90.f)),
        networkName.c_str(), glyph::globe, ActNetworkInterface);
    p.text(L"Выберите адаптер, если автоматический выбор не подходит", Font::BodyMedium,
        D2D1::RectF(networkCard.left + p.dp(22.f), networkCard.top + p.dp(96.f), networkCard.right - p.dp(22.f), networkCard.bottom - p.dp(6.f)), theme::textMuted);
    const float relayTop = networkCard.bottom + p.dp(14.f);
    const D2D1_RECT_F relayCard = D2D1::RectF(left, relayTop, list.left + width, relayTop + p.dp(122.f));
    w::card(c.ui, relayCard);
    p.text(L"Промежуточный сервер", Font::TitleMedium,
        D2D1::RectF(relayCard.left + p.dp(22.f), relayTop + p.dp(14.f), relayCard.right - p.dp(22.f), relayTop + p.dp(38.f)),
        theme::text);
    const auto relay = settings.relays.find(c.state.selectedId);
    std::wstring relayName = L"Напрямую";
    if (relay != settings.relays.end()) {
        const auto found = std::find_if(c.state.servers.begin(), c.state.servers.end(), [&](const Server& server) {
            return server.id == relay->second;
        });
        relayName = found == c.state.servers.end() || !found->unsupported.empty() ? L"Профиль недоступен" : text::wide(found->name);
    }
    if (c.state.selectedId == kAutoServerId) relayName = L"Выберите конечный сервер";
    w::secondaryButton(c.ui, D2D1::RectF(relayCard.left + p.dp(18.f), relayTop + p.dp(48.f), relayCard.right - p.dp(18.f), relayTop + p.dp(90.f)),
        relayName.c_str(), glyph::globe, ActRelayServer);
    p.text(L"Только для выбранного сервера. Выход в интернет остаётся через него.", Font::BodyMedium,
        D2D1::RectF(relayCard.left + p.dp(22.f), relayTop + p.dp(96.f), relayCard.right - p.dp(22.f), relayCard.bottom - p.dp(6.f)), theme::textMuted);
    return relayCard.bottom + p.dp(28.f);
}

float SettingsView::drawAppearance(ViewContext& c, D2D1_RECT_F list, float y, float width) {
    Painter& p = c.p;
    const Settings& settings = c.state.settings;
    const float left = sectionIntro(c, list, y, width, L"Оформление",
                                    L"", L"");
    const int count = theme::paletteCount();
    const int current = std::max(0, theme::indexOf(settings.theme));
    const float pad = p.dp(18.f);
    const float gap = p.dp(14.f);
    const float tileH = p.dp(158.f);
    const float rowH = p.dp(82.f);
    const float right = list.left + width;
    const float room = right - left - pad * 2.f;
    const int maxColumns = std::clamp(int((room + gap) / (p.dp(132.f) + gap)), 1, count);
    const int rows = (count + maxColumns - 1) / maxColumns;
    const int columns = (count + rows - 1) / rows;
    const float tilesHeight = float(rows) * tileH + float(rows - 1) * gap;
    const D2D1_RECT_F card = D2D1::RectF(left, y, right, y + pad + tilesHeight + p.dp(12.f) + rowH);
    w::card(c.ui, card);
    const float tileW = (room - gap * float(columns - 1)) / float(columns);
    for (int i = 0; i < count; ++i) {
        const float x = card.left + pad + float(i % columns) * (tileW + gap);
        const float top = card.top + pad + float(i / columns) * (tileH + gap);
        themeTile(c, D2D1::RectF(x, top, x + tileW, top + tileH), theme::palette(i), i == current, ActThemeBase + i);
    }

    // Выключатель останавливает сцену, сохраняя фон.
    const bool animated = theme::palette(current).atmosphere == theme::Atmosphere::Sakura;
    const bool on = animated && settings.themeMotion;
    const D2D1_RECT_F row = D2D1::RectF(card.left, card.bottom - rowH, card.right, card.bottom);
    w::divider(c.ui, D2D1::RectF(row.left + p.dp(22.f), row.top, row.right - p.dp(22.f), row.top));
    const int id = animated ? ActThemeMotion : ActNone;
    const float hover = c.ui.hoverAmount(id);
    if (hover > 0.f) p.round(w::inset(row, p.dp(7.f), p.dp(5.f)), p.dp(12.f), w::alpha(theme::text, theme::active().hover * hover));
    const float cy = (row.top + row.bottom) * .5f;
    const auto icon = D2D1::Point2F(row.left + p.dp(33.f), cy);
    const D2D1_COLOR_F tint = on ? theme::accentBright : theme::textMuted;
    if (animated) sakura::blossom(p, icon, p.dp(11.f), tint);
    else p.text(glyph::settings, Font::Icon, D2D1::RectF(icon.x - p.dp(12.f), cy - p.dp(12.f),
                icon.x + p.dp(12.f), cy + p.dp(12.f)), tint, Align::Center, VAlign::Middle);
    p.text(L"Анимация темы", Font::TitleMedium,
           D2D1::RectF(row.left + p.dp(62.f), cy - p.dp(25.f), row.right - p.dp(86.f), cy),
           animated ? theme::text : theme::textMuted, Align::Left, VAlign::Middle);
    p.text(!animated ? L"Статичная тема" : on ? L"Летящие лепестки и блики на воде" : L"Лепестки и блики остановлены",
           Font::BodyMedium,
           D2D1::RectF(row.left + p.dp(62.f), cy + p.dp(4.f), row.right - p.dp(86.f), cy + p.dp(25.f)),
           theme::textMuted, Align::Left, VAlign::Middle);
    w::toggle(c.ui, D2D1::Point2F(row.right - p.dp(22.f), cy), on, id);
    c.ui.zone(row, id);
    return card.bottom + p.dp(28.f);
}

float SettingsView::drawDns(ViewContext& c, D2D1_RECT_F list, float y, float width) {
    Painter& p = c.p;
    const float left = sectionIntro(c, list, y, width, L"Приватность",
                                    L"Защищённые", L"DNS-запросы.");
    const bool editing = c.editAction == ActCustomDnsField;
    const bool custom = c.state.settings.dns == RemoteDns::Custom || editing;
    const D2D1_RECT_F card = D2D1::RectF(left, y, list.left + width, y + p.dp(custom ? 210.f : 124.f));
    w::card(c.ui, card);
    w::segmented(c.ui, D2D1::RectF(card.left + p.dp(18.f), card.top + p.dp(18.f),
                                   card.right - p.dp(18.f), card.top + p.dp(68.f)),
                 { L"Cloudflare", L"Google", L"Quad9", L"Свой" }, editing ? 3 : static_cast<int>(c.state.settings.dns), ActDnsBase);
    if (custom) {
        const auto field = D2D1::RectF(card.left + p.dp(18.f), card.top + p.dp(82.f),
                                      card.right - p.dp(18.f), card.top + p.dp(128.f));
        if (c.editRect) *c.editRect = field;
        w::field(c.ui, field, L"https://dns.example/dns-query",
                 editing ? c.editValue : text::wide(c.state.settings.customDnsUrl),
                 ActCustomDnsField, editing ? &c.editState : nullptr);
        const float button = w::buttonWidth(p, L"Сохранить", glyph::check, p.dp(40.f));
        w::primaryButton(c.ui, D2D1::RectF(card.right - p.dp(18.f) - button, card.top + p.dp(143.f),
                                         card.right - p.dp(18.f), card.top + p.dp(183.f)),
                         L"Сохранить", glyph::check, ActCustomDnsSave, editing);
        p.text(L"DNS-запросы через VPN", Font::BodyMedium,
               D2D1::RectF(card.left + p.dp(20.f), card.top + p.dp(149.f), card.right - button - p.dp(30.f), card.top + p.dp(175.f)),
               theme::textMuted, Align::Left, VAlign::Middle);
        p.text(L"Enter — сохранить. HTTPS, без логина, ? и #.", Font::LabelSmall,
               D2D1::RectF(card.left + p.dp(20.f), card.top + p.dp(184.f), card.right - p.dp(18.f), card.bottom - p.dp(7.f)),
               theme::textMuted, Align::Left, VAlign::Middle);
        return card.bottom + p.dp(32.f);
    }
    p.text(glyph::shield, Font::Icon,
           D2D1::RectF(card.left + p.dp(20.f), card.top + p.dp(81.f), card.left + p.dp(40.f), card.top + p.dp(106.f)),
           theme::accentBright, Align::Center, VAlign::Middle);
    p.text(L"Шифрование DNS-over-HTTPS через VPN", Font::BodyMedium,
           D2D1::RectF(card.left + p.dp(50.f), card.top + p.dp(81.f), card.right - p.dp(18.f), card.top + p.dp(106.f)),
           theme::textMuted, Align::Left, VAlign::Middle);
    return card.bottom + p.dp(32.f);
}

float SettingsView::drawBackup(ViewContext& c, D2D1_RECT_F list, float y, float width) {
    Painter& p = c.p;
    const float left = sectionIntro(c, list, y, width, L"Настройки",
                                    L"Серверы и правила", L"одним файлом.");
    const D2D1_RECT_F card = D2D1::RectF(left, y, list.left + width, y + p.dp(140.f));
    w::card(c.ui, card);

    p.text(glyph::folder, Font::Icon,
           D2D1::RectF(card.left + p.dp(20.f), card.top + p.dp(20.f), card.left + p.dp(44.f), card.top + p.dp(46.f)),
           theme::accentBright, Align::Center, VAlign::Middle);
    p.text(L"Перенос на другой компьютер", Font::TitleMedium,
           D2D1::RectF(card.left + p.dp(54.f), card.top + p.dp(18.f), card.right - p.dp(18.f), card.top + p.dp(42.f)),
           theme::text, Align::Left, VAlign::Middle);
    p.text(L"Серверы, подписки, маршруты и настройки уедут в один файл",
           Font::BodyMedium,
           D2D1::RectF(card.left + p.dp(54.f), card.top + p.dp(44.f), card.right - p.dp(18.f), card.top + p.dp(66.f)),
           theme::textMuted, Align::Left, VAlign::Middle);

    // Кнопки идут под подписью, а не поверх неё: раньше они считались от низа карточки
    // и при этой высоте срезали строку описания.
    const float bh = p.dp(42.f);
    const float by = card.bottom - p.dp(18.f) - bh;
    float bx = card.left + p.dp(18.f);
    bx += buttonRow(c, bx, by, bh, card.right - p.dp(18.f), L"Сохранить в файл", glyph::download, ActExportState);
    buttonRow(c, bx + p.dp(12.f), by, bh, card.right - p.dp(18.f), L"Восстановить", glyph::upload, ActImportState);
    return card.bottom + p.dp(32.f);
}

float SettingsView::drawLog(ViewContext& c, D2D1_RECT_F list, float y, float width) {
    Painter& p = c.p;
    const D2D1_RECT_F card = D2D1::RectF(list.left, y, list.left + width, y + p.dp(430.f));
    w::card(c.ui, card);
    const bool ownLog = c.logSource == 1;
    p.text(L"Журнал подключения", Font::TitleMedium,
           D2D1::RectF(card.left + p.dp(22.f), card.top + p.dp(16.f), card.right - p.dp(380.f), card.top + p.dp(42.f)),
           theme::text, Align::Left, VAlign::Middle);
    p.text(ownLog ? L"Что решала сама программа" : L"Что пишет ядро · серым — обычные обрывы соединений", Font::BodyMedium,
           D2D1::RectF(card.left + p.dp(22.f), card.top + p.dp(43.f), card.right - p.dp(380.f), card.top + p.dp(63.f)),
           theme::textMuted, Align::Left, VAlign::Middle);

    // Журналов два, и полезны оба: в одном соединения и обрывы, в другом — почему
    // программа выбрала такой порт, режим и сервер.
    w::segmented(c.ui, D2D1::RectF(card.left + p.dp(18.f), card.top + p.dp(74.f),
                                   card.left + p.dp(18.f) + std::min(p.dp(260.f), width * .36f),
                                   card.top + p.dp(112.f)),
                 { L"Ядро", L"Программа" }, ownLog ? 1 : 0, ActLogSourceBase);

    // Ряд собираем справа налево, ширину каждой кнопки берём по её же надписи.
    const float bh = p.dp(40.f);
    const float by = card.top + p.dp(20.f);
    float bx = card.right - p.dp(18.f);
    struct Item { const wchar_t* text; const wchar_t* icon; int id; };
    // В узком окне подписи кнопок уходят, иконки остаются: иначе ряд наезжал на заголовок.
    const bool narrow = width < p.dp(720.f);
    for (const Item& item : { Item{ L"Диагностика", glyph::help, ActDiagnostics },
                              Item{ L"Копировать", glyph::copy, ActLogCopy },
                              Item{ L"Файлы", glyph::folder, ActLogFolder } }) {
        if (narrow) {
            w::circleButton(c.ui, D2D1::Point2F(bx - bh * .5f, by + bh * .5f), bh * .5f, item.icon, item.id,
                            theme::textSecond, theme::surface);
            bx -= bh + p.dp(8.f);
            continue;
        }
        const float bw = w::buttonWidth(p, item.text, item.icon, bh);
        w::secondaryButton(c.ui, D2D1::RectF(bx - bw, by, bx, by + bh), item.text, item.icon, item.id);
        bx -= bw + p.dp(10.f);
    }

    const D2D1_RECT_F box = D2D1::RectF(card.left + p.dp(18.f), card.top + p.dp(124.f),
                                         card.right - p.dp(18.f), card.bottom - p.dp(18.f));
    p.round(box, p.dp(10.f), theme::backgroundDeep);
    p.roundBorder(box, p.dp(10.f), theme::stroke());
    // Журнал прокручивается колесом сам по себе: раньше из двухсот строк было видно
    // около десятка, а остальное только через "Файлы".
    const float lineH = p.dp(18.f);
    const float inner = box.bottom - box.top - p.dp(22.f);
    logMax_ = std::max(0.f, c.logLines.size() * lineH - inner);
    const float shift = std::clamp(c.logScroll, 0.f, logMax_);
    c.ui.zone(box, ActLogScroll);
    p.pushClip(box);
    if (c.logLines.empty()) {
        const float cy = (box.top + box.bottom) / 2.f;
        p.text(glyph::terminal, Font::Icon,
               D2D1::RectF(box.left, cy - p.dp(43.f), box.right, cy - p.dp(10.f)),
               theme::textMuted, Align::Center, VAlign::Middle);
        p.text(ownLog ? L"Здесь появятся решения программы" : L"Здесь появятся события подключения",
               Font::BodyMedium,
               D2D1::RectF(box.left + p.dp(20.f), cy, box.right - p.dp(20.f), cy + p.dp(26.f)),
               theme::textMuted, Align::Center, VAlign::Middle);
    } else {
        float ly = box.top + p.dp(12.f) - shift;
        for (const std::wstring& line : c.logLines) {
            if (ly > box.bottom) break;
            if (ly + lineH < box.top) {
                ly += lineH;
                continue;
            }
            const D2D1_COLOR_F color = logTone(line);
            p.text(line, Font::Mono,
                   D2D1::RectF(box.left + p.dp(14.f), ly, box.right - p.dp(14.f), ly + lineH),
                   color, Align::Left, VAlign::Middle);
            ly += lineH;
        }
    }
    p.popClip();
    if (logMax_ > 0.f) w::scrollbar(c.ui, w::inset(box, p.dp(3.f), p.dp(3.f)), logMax_ + inner, shift);
    return card.bottom + p.dp(30.f);
}

float SettingsView::drawFooter(ViewContext& c, D2D1_RECT_F list, float y, float width) {
    Painter& p = c.p;
    const float right = list.left + width;
    w::divider(c.ui, D2D1::RectF(list.left, y, right, y));
    const D2D1_POINT_2F disc = D2D1::Point2F(list.left + p.dp(26.f), y + p.dp(50.f));
    const float radius = p.dp(24.f);
    p.circleGradient(disc, radius, theme::surfaceHover, theme::backgroundDeep);
    for (int i = 0; i < 4; ++i) {
        p.ring(disc, radius * (0.54f + i * 0.11f), w::alpha(theme::textSecond, i % 2 ? 0.08f : 0.14f), p.dp(0.7f));
    }
    p.arc(disc, radius * 0.87f, -120.f, 70.f, w::alpha(theme::accentBright, 0.45f), p.dp(1.f));
    p.circleGradient(disc, radius * 0.33f, theme::accentBright, theme::accentDeep);
    p.circle(disc, radius * 0.08f, theme::backgroundDeep);
    const bool hasUpdate = !c.updateVersion.empty();
    const bool downloading = c.updateProgress >= 0;
    // Кнопка обновления растёт по надписи, текст слева занимает остаток.
    const std::wstring action = c.updateReady ? L"Перезапустить и обновить"
                              : downloading ? L"Скачиваем… " + std::to_wstring(c.updateProgress) + L"%"
                              : hasUpdate ? L"Обновить" : L"Проверить обновления";
    const float buttonH = p.dp(44.f);
    const float buttonW = std::min(w::buttonWidth(p, action, glyph::download, buttonH), width * .5f);
    const float textRight = right - buttonW - p.dp(16.f);
    p.text(L"Vinyl " + text::wide(install::kVersion), Font::TitleMedium,
           D2D1::RectF(list.left + p.dp(68.f), y + p.dp(24.f), textRight, y + p.dp(50.f)),
           theme::textSecond, Align::Left, VAlign::Middle);
    const std::wstring line = c.updateReady ? L"Версия " + c.updateVersion + L" скачана и проверена"
                            : hasUpdate ? L"Вышла версия " + c.updateVersion : L"Разработчик · claustrophobDev";
    const auto lineRect = D2D1::RectF(list.left + p.dp(68.f), y + p.dp(52.f), textRight, y + p.dp(74.f));
    p.text(line, Font::BodyMedium, lineRect,
           hasUpdate ? theme::accentBright : c.ui.isHot(ActGithub) ? theme::textSecond : theme::textMuted,
           Align::Left, VAlign::Middle);
    // ссылка на разработчика осталась, просто переехала из кнопки в подпись
    if (!hasUpdate) {
        const float linkW = std::min(lineRect.right - lineRect.left, p.measure(line, Font::BodyMedium, 1000.f).width);
        c.ui.zone(D2D1::RectF(lineRect.left, lineRect.top, lineRect.left + linkW, lineRect.bottom), ActGithub);
    }
    const auto button = D2D1::RectF(right - buttonW, y + p.dp(28.f), right, y + p.dp(28.f) + buttonH);
    if (c.updateReady || (hasUpdate && !downloading)) {
        w::primaryButton(c.ui, button, action, glyph::download, ActInstallUpdate);
    } else if (downloading) {
        w::primaryButton(c.ui, button, action, glyph::download, ActNone, false);
    } else {
        w::secondaryButton(c.ui, button, action, glyph::refresh, ActCheckUpdate);
    }
    return y + p.dp(90.f);
}
