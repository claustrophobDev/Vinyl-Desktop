#include "ui/views/SettingsView.h"

#include "app/Install.h"
#include "core/Text.h"

#include <algorithm>

namespace {

float sectionIntro(ViewContext& c, D2D1_RECT_F list, float y, float width,
                   const wchar_t* title, const wchar_t* first, const wchar_t* second) {
    Painter& p = c.p;
    const float rail = std::clamp(width * 0.21f, p.dp(140.f), p.dp(190.f));
    const D2D1_RECT_F label = D2D1::RectF(list.left, y + p.dp(10.f), list.left + rail, y + p.dp(36.f));
    p.text(title, Font::TitleMedium, label, theme::text, Align::Left, VAlign::Middle);
    p.text(first, Font::BodyMedium,
           D2D1::RectF(label.left, y + p.dp(44.f), label.right, y + p.dp(64.f)), theme::textMuted);
    p.text(second, Font::BodyMedium,
           D2D1::RectF(label.left, y + p.dp(65.f), label.right, y + p.dp(85.f)), theme::textMuted);
    return list.left + rail + p.dp(24.f);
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

} // namespace

float SettingsView::draw(ViewContext& c, D2D1_RECT_F area) {
    Painter& p = c.p;
    w::screenHeader(c.ui, D2D1::RectF(area.left, area.top, area.right, area.top + p.dp(52.f)),
                    L"Настройки", L"Подключение, приватность и диагностика");

    D2D1_RECT_F list = D2D1::RectF(area.left, area.top + p.dp(62.f), area.right, area.bottom);
    p.pushClip(list);
    const float dy = -c.scroll;
    p.offset(0, dy);
    c.ui.offsetY = dy;

    const float width = list.right - list.left - p.dp(10.f);
    float y = list.top + p.dp(8.f);
    y = drawConnection(c, list, y, width);
    y = drawDns(c, list, y, width);
    y = drawBackup(c, list, y, width);
    y = drawLog(c, list, y, width);
    y = drawFooter(c, list, y, width);

    const float contentHeight = y - list.top + p.dp(24.f);
    p.resetOffset();
    c.ui.offsetY = 0.f;
    p.popClip();
    w::scrollbar(c.ui, list, contentHeight, c.scroll);
    return contentHeight;
}

float SettingsView::drawConnection(ViewContext& c, D2D1_RECT_F list, float y, float width) {
    Painter& p = c.p;
    const Settings& settings = c.state.settings;
    const float left = sectionIntro(c, list, y, width, L"Подключение",
                                    L"Готов к работе", L"в нужный момент.");

    // Режим стоит первым: от него зависит, спросит ли программа права администратора
    const bool tunnel = settings.transport == Transport::Tunnel;
    const D2D1_RECT_F modeCard = D2D1::RectF(left, y, list.left + width, y + p.dp(132.f));
    w::card(c.ui, modeCard);
    p.text(L"ЧЕМ ЛОВИМ ТРАФИК", Font::LabelSmall,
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
    return networkCard.bottom + p.dp(28.f);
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
    const D2D1_RECT_F card = D2D1::RectF(list.left, y, list.left + width, y + p.dp(356.f));
    w::card(c.ui, card);
    const bool ownLog = c.logSource == 1;
    p.text(L"Журнал подключения", Font::TitleMedium,
           D2D1::RectF(card.left + p.dp(22.f), card.top + p.dp(16.f), card.right - p.dp(380.f), card.top + p.dp(42.f)),
           theme::text, Align::Left, VAlign::Middle);
    p.text(ownLog ? L"Что решала сама программа" : L"Что пишет ядро sing-box", Font::BodyMedium,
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
    for (const Item& item : { Item{ L"Обновить", glyph::refresh, ActLogRefresh },
                              Item{ L"Копировать", glyph::copy, ActLogCopy },
                              Item{ L"Файлы", glyph::folder, ActLogFolder } }) {
        const float bw = w::buttonWidth(p, item.text, item.icon, bh);
        w::secondaryButton(c.ui, D2D1::RectF(bx - bw, by, bx, by + bh), item.text, item.icon, item.id);
        bx -= bw + p.dp(10.f);
    }

    const D2D1_RECT_F box = D2D1::RectF(card.left + p.dp(18.f), card.top + p.dp(124.f),
                                         card.right - p.dp(18.f), card.bottom - p.dp(18.f));
    p.round(box, p.dp(10.f), theme::backgroundDeep);
    p.roundBorder(box, p.dp(10.f), theme::stroke());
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
        float ly = box.top + p.dp(12.f);
        for (const std::wstring& line : c.logLines) {
            if (ly + p.dp(18.f) > box.bottom - p.dp(10.f)) break;
            D2D1_COLOR_F color = theme::textSecond;
            if (line.find(L"FATAL") != std::wstring::npos || line.find(L"ERROR") != std::wstring::npos) {
                color = theme::danger;
            } else if (line.find(L"WARN") != std::wstring::npos) {
                color = theme::warning;
            }
            p.text(line, Font::Mono,
                   D2D1::RectF(box.left + p.dp(14.f), ly, box.right - p.dp(14.f), ly + p.dp(18.f)),
                   color, Align::Left, VAlign::Middle);
            ly += p.dp(18.f);
        }
    }
    p.popClip();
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
    p.text(L"Vinyl " + text::wide(install::kVersion), Font::TitleMedium,
           D2D1::RectF(list.left + p.dp(68.f), y + p.dp(24.f), right - p.dp(274.f), y + p.dp(50.f)),
           theme::textSecond, Align::Left, VAlign::Middle);
    const bool hasUpdate = !c.updateVersion.empty();
    p.text(hasUpdate ? L"Вышла версия " + c.updateVersion : L"VPN для Windows", Font::BodyMedium,
           D2D1::RectF(list.left + p.dp(68.f), y + p.dp(52.f), right - p.dp(274.f), y + p.dp(74.f)),
           hasUpdate ? theme::accentBright : theme::textMuted, Align::Left, VAlign::Middle);
    // пока обновления нет, на этом месте живет ссылка на разработчика
    w::secondaryButton(c.ui, D2D1::RectF(right - p.dp(264.f), y + p.dp(28.f), right, y + p.dp(72.f)),
                       hasUpdate ? L"Скачать обновление" : L"Разработчик · claustrophobDev", nullptr,
                       hasUpdate ? ActUpdate : ActGithub);
    return y + p.dp(90.f);
}
