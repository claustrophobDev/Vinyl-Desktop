#include "ui/views/HomeView.h"

#include "core/Text.h"
#include "ui/Format.h"
#include "ui/Theme.h"

#include <algorithm>
#include <cmath>

using w::alpha;

namespace {
void chart(Painter& p, D2D1_RECT_F r, const float* values, int count, D2D1_COLOR_F tint) {
    float peak = 1.f;
    for (int i = 0; i < count; ++i) peak = std::max(peak, values[i]);
    const float step = (r.right - r.left) / float(count - 1);
    D2D1_POINT_2F previous{};
    for (int i = 0; i < count; ++i) {
        const float x = r.left + step * i;
        const float y = r.bottom - p.dp(2.f) - (r.bottom - r.top - p.dp(4.f)) * values[i] / peak;
        if (i) p.line(previous, D2D1::Point2F(x, y), alpha(tint, 0.70f), p.dp(1.5f));
        if (values[i] > 0.f) p.line(D2D1::Point2F(x, y), D2D1::Point2F(x, r.bottom), alpha(tint, 0.06f), step);
        previous = D2D1::Point2F(x, y);
    }
}
}

void HomeView::sample(const ViewContext& c) {
    const ULONGLONG now = GetTickCount64();
    if (sampledAt_ && now - sampledAt_ < 900) return;
    sampledAt_ = now;
    for (int i = 0; i + 1 < kHistory; ++i) {
        down_[i] = down_[i + 1];
        up_[i] = up_[i + 1];
    }
    const bool active = c.vpn == VpnState::Running;
    down_[kHistory - 1] = active ? float(c.stats.downSpeed()) : 0.f;
    up_[kHistory - 1] = active ? float(c.stats.upSpeed()) : 0.f;
}

float HomeView::draw(ViewContext& c, D2D1_RECT_F area) {
    Painter& p = c.p;
    sample(c);
    const bool active = c.vpn == VpnState::Running;
    const bool busy = c.checkingConnection ||
        (!c.canStopRecovery && (c.vpn == VpnState::Starting || c.vpn == VpnState::Stopping));
    const bool error = c.vpn == VpnState::Error;
    w::screenHeader(c.ui, D2D1::RectF(area.left, area.top, area.right, area.top + p.dp(52.f)),
                    L"Соединение", L"Ваше личное пространство в сети");
    if (c.connectionCheckCount || error || !c.vpnError.empty()) {
        const std::wstring label = c.connectionCheckCount
            ? L"Диагностика · " + std::to_wstring(c.connectionCheckCount) : L"Диагностика";
        const float buttonWidth = w::buttonWidth(p, label, nullptr, p.dp(36.f));
        w::secondaryButton(c.ui, D2D1::RectF(area.right - buttonWidth, area.top + p.dp(8.f),
                                           area.right, area.top + p.dp(44.f)),
                           label, nullptr, ActDiagnostics);
    }
    const float gap = p.dp(14.f);
    const auto server = D2D1::RectF(area.left, area.bottom - p.dp(82.f), area.right, area.bottom);
    const auto metrics = D2D1::RectF(area.left, server.top - gap - p.dp(104.f), area.right, server.top - gap);
    auto hero = D2D1::RectF(area.left, area.top + p.dp(72.f), area.right, metrics.top - gap);
    const float width = hero.right - hero.left;
    const float height = hero.bottom - hero.top;
    const float pad = p.dp(width < p.dp(800.f) ? 28.f : 38.f);

    p.roundGradient(hero, p.dp(28.f), theme::heroTop, theme::heroBottom, Grad::Diagonal);
    p.roundBorderGradient(hero, p.dp(28.f), alpha(theme::accentBright, 0.18f), theme::stroke(), 1.f);
    p.pushClip(w::inset(hero, 1.f, 1.f));
    const auto center = D2D1::Point2F(hero.left + width * 0.735f + c.pointerX * p.dp(5.f),
                                     hero.top + height * 0.48f + c.pointerY * p.dp(4.f));
    const float radius = std::min(p.dp(202.f), std::min(width * 0.255f, height * 0.53f));
    p.glow(center, radius * 1.65f, theme::accentCool, 0.20f + c.glow * 0.12f);
    p.glow(D2D1::Point2F(center.x + radius * .5f, center.y + radius * .2f), radius, theme::accent, 0.12f);
    drawDisc(c, center, radius);
    const int connectAction = c.server || c.canStopRecovery ? ActConnect : ActServerCard;
    if (!busy) c.ui.zone(D2D1::RectF(center.x - radius, center.y - radius * .85f,
                                     center.x + radius, center.y + radius * .85f), connectAction);

    const float left = hero.left + pad;
    const float right = hero.left + width * .51f;
    const float top = hero.top + std::max(p.dp(24.f), (height - p.dp(280.f)) / 2.f);
    p.text(L"НА СВОЕЙ ЧАСТОТЕ", Font::LabelSmall,
           D2D1::RectF(left, top, right, top + p.dp(18.f)), theme::accent);
    p.text(active ? L"На своей" : busy ? L"Ловим" : error ? L"Вернём" : L"Ваш мир.", Font::Hero,
           D2D1::RectF(left - p.dp(2.f), top + p.dp(28.f), right, top + p.dp(88.f)), theme::text);
    p.text(active ? L"волне." : busy ? L"вашу волну." : error ? L"соединение." : L"Без границ.", Font::Hero,
           D2D1::RectF(left - p.dp(2.f), top + p.dp(82.f), right, top + p.dp(145.f)),
           active ? theme::accent : theme::textSecond);

    std::wstring hint = c.checkingConnection ? L"Проверяем условия подключения…" :
                        active ? L"Сеанс " + fmt::duration(c.stats.uptime()) : busy ? L"Запускаем подключение…" :
                        error ? L"Проверьте сервер и попробуйте ещё раз" : c.server ? L"Один клик — и вы на связи." : L"Начните с подписки или ключа доступа.";
    p.text(hint, Font::BodyLarge, D2D1::RectF(left, top + p.dp(158.f), right, top + p.dp(184.f)), theme::textSecond);
    const float buttonWidth = std::min(p.dp(236.f), right - left - p.dp(8.f));
    const auto button = D2D1::RectF(left, top + p.dp(205.f), left + buttonWidth, top + p.dp(257.f));
    w::primaryButton(c.ui, button, busy ? L"Подождите…" : active || c.canStopRecovery ? L"Отключиться" : c.server ? L"Подключиться" : L"Добавить сервер",
                     c.server || c.canStopRecovery ? glyph::power : glyph::add, connectAction, !busy);
    const auto dot = D2D1::Point2F(left + p.dp(3.f), top + p.dp(278.f));
    p.circle(dot, p.dp(3.f), statusColor(c.vpn));
    p.text(c.checkingConnection ? L"Проверка перед подключением" : statusText(c.vpn), Font::LabelMedium,
           D2D1::RectF(left + p.dp(14.f), dot.y - p.dp(10.f), right, dot.y + p.dp(10.f)),
           statusColor(c.vpn), Align::Left, VAlign::Middle);

    // Подпись к объекту остаётся на плоскости экрана и не вращается с винилом.
    if (height > p.dp(338.f)) {
        // Раньше тут была просто подпись. Теперь на этом месте ответ на главный вопрос
        // к любому VPN: "а точно ли он работает". Спрашиваем только по нажатию.
        const auto strip = D2D1::RectF(hero.left + width * .52f, hero.bottom - p.dp(56.f),
                                       hero.right - pad, hero.bottom - p.dp(14.f));
        if (active) {
            std::wstring label = L"Проверить соединение";
            if (c.checkingWhere) label = L"Проверяем…";
            else if (!c.whereAmI.empty()) label = L"Выход: " + c.whereAmI;
            // Надпись тут меняется от "Проверить соединение" до "Выход: Нидерланды",
            // поэтому ширину считаем по ней, а не держим числом.
            const float want = w::buttonWidth(p, label, glyph::globe, strip.bottom - strip.top);
            const float maxWidth = std::min(want, strip.right - strip.left);
            const float middle = (strip.left + strip.right) * .5f;
            w::secondaryButton(c.ui, D2D1::RectF(middle - maxWidth * .5f, strip.top,
                                                 middle + maxWidth * .5f, strip.bottom),
                               label, glyph::globe, ActCheckIp);
        } else {
            p.text(L"VINYL  /  PRIVATE NETWORK", Font::LabelSmall,
                   D2D1::RectF(strip.left, strip.bottom - p.dp(21.f), strip.right, strip.bottom - p.dp(3.f)),
                   theme::textMuted, Align::Center);
        }
    }
    p.popClip();

    // Одна спокойная панель телеметрии вместо набора вложенных карточек.
    w::card(c.ui, metrics);
    const float half = (metrics.left + metrics.right) * .5f;
    p.line(D2D1::Point2F(half, metrics.top + p.dp(22.f)), D2D1::Point2F(half, metrics.bottom - p.dp(22.f)), theme::stroke());
    drawTile(c, D2D1::RectF(metrics.left, metrics.top, half, metrics.bottom), glyph::download, L"Загрузка",
             active ? fmt::speed(c.stats.downSpeed()) : L"0 Б/с", active ? fmt::bytes(c.stats.downTotal()) : L"0 Б", theme::accent, down_);
    drawTile(c, D2D1::RectF(half, metrics.top, metrics.right, metrics.bottom), glyph::upload, L"Отдача",
             active ? fmt::speed(c.stats.upSpeed()) : L"0 Б/с", active ? fmt::bytes(c.stats.upTotal()) : L"0 Б", theme::accentCool, up_);

    if (active && c.needReconnect) {
        w::cardButton(c.ui, server, ActReconnect);
        p.text(glyph::refresh, Font::Icon, D2D1::RectF(server.left + p.dp(20.f), server.top, server.left + p.dp(52.f), server.bottom),
               theme::warning, Align::Center, VAlign::Middle);
        p.text(L"Применить новые настройки", Font::TitleMedium,
               D2D1::RectF(server.left + p.dp(66.f), server.top + p.dp(17.f), server.right - p.dp(190.f), server.top + p.dp(40.f)), theme::text);
        p.text(L"Переподключение займёт несколько секунд", Font::BodyMedium,
               D2D1::RectF(server.left + p.dp(66.f), server.top + p.dp(44.f), server.right - p.dp(180.f), server.bottom - p.dp(12.f)), theme::textMuted);
        p.text(L"Переподключить  →", Font::LabelLarge, D2D1::RectF(server.right - p.dp(182.f), server.top, server.right - p.dp(24.f), server.bottom),
               theme::accent, Align::Right, VAlign::Middle);
    } else if (error && !c.vpnError.empty()) {
        // Сюда попадают и ограничения драйвера: название объясняет сам способ подключения.
        const float proxyButton = w::buttonWidth(p, L"Режим прокси", glyph::shield, p.dp(44.f));
        const float textRight = c.proxyHint ? server.right - p.dp(40.f) - proxyButton : server.right - p.dp(24.f);
        if (c.proxyHint) w::card(c.ui, server);
        else w::cardButton(c.ui, server, ActDiagnostics);
        p.text(L"Не удалось подключиться", Font::TitleMedium,
               D2D1::RectF(server.left + p.dp(24.f), server.top + p.dp(15.f), textRight, server.top + p.dp(38.f)), theme::danger);
        p.text(c.vpnError, Font::BodyMedium,
               D2D1::RectF(server.left + p.dp(24.f), server.top + p.dp(44.f), textRight, server.bottom - p.dp(12.f)), theme::textSecond);
        if (c.proxyHint) {
            const float cy = (server.top + server.bottom) * .5f;
            w::primaryButton(c.ui, D2D1::RectF(server.right - p.dp(24.f) - proxyButton, cy - p.dp(22.f),
                                               server.right - p.dp(24.f), cy + p.dp(22.f)),
                             L"Режим прокси", glyph::shield, ActUseProxyMode);
        }
    } else drawServerCard(c, server);
    return 0.f;
}

void HomeView::drawDisc(ViewContext& c, D2D1_POINT_2F center, float radius) {
    Painter& p = c.p;
    radius *= 1.f + c.discHover * .022f - (c.ui.isPressed(ActConnect) ? .012f : 0.f);
    const auto white = theme::text;
    // Тень отделяет объект от поверхности; наклон реагирует на положение курсора.
    const auto floor = D2D1::Point2F(center.x + p.dp(13.f), center.y + radius * .84f);
    p.pushTransform(D2D1::Matrix3x2F::Scale(1.f, .22f, floor));
    p.glow(floor, radius * 1.1f, D2D1::ColorF(0x000000), .9f);
    p.popTransform();
    p.pushTransform(D2D1::Matrix3x2F::Scale(1.f, .76f + c.pointerY * .035f, center) *
                    D2D1::Matrix3x2F::Rotation(-25.f + c.pointerX * 5.f, center));
    // Толщина винила и металлическая нижняя кромка — отдельные поверхности.
    for (int layer = 9; layer >= 1; --layer) {
        const auto at = D2D1::Point2F(center.x, center.y + p.dp(float(layer)));
        p.circle(at, radius, layer == 9 ? D2D1::ColorF(0x645676) : theme::backgroundDeep);
    }
    p.circleGradient(center, radius, D2D1::ColorF(0x756384), theme::surface);
    p.circleGradient(center, radius * .984f, D2D1::ColorF(0x231C2F), theme::backgroundDeep);
    // Мелкая нарезка и два широких отражения дают материалу глубину при любом размере.
    for (int i = 0; i < 58; ++i) {
        const float r = radius * (.34f + float(i) * .0109f);
        p.ring(center, r, alpha(white, i % 4 == 0 ? .11f : .038f), p.dp(.65f));
        const float shine = .11f + .075f * std::sin(float(i) * .12f);
        p.arc(center, r, -82.f + c.angle * .16f + c.pointerX * 10.f, 37.f, alpha(white, shine), radius * .0055f);
        p.arc(center, r, 108.f + c.angle * .16f, 32.f, alpha(theme::accentCool, shine * .48f), radius * .0055f);
    }
    p.ring(center, radius * .995f, alpha(white, .32f), p.dp(.8f));
    p.arc(center, radius * .996f, -132.f, 105.f, alpha(white, .8f), p.dp(1.3f));
    p.arc(center, radius * .965f, 36.f, 70.f, alpha(theme::accent, .3f + c.glow * .35f), p.dp(1.4f));
    // Анодированный центральный лейбл. Он поворачивается вместе с пластинкой.
    p.circleGradient(center, radius * .318f, theme::accentBright, theme::accentDeep);
    p.circleGradient(center, radius * .30f, theme::recordLabelTop, theme::recordLabelBottom);
    p.ring(center, radius * .288f, alpha(theme::accentBright, .30f), p.dp(.7f));
    p.pushTransform(D2D1::Matrix3x2F::Rotation(c.angle, center));
    const float label = radius * .28f;
    p.text(L"V I N Y L", Font::LabelMedium,
           D2D1::RectF(center.x - label, center.y - label * .71f, center.x + label, center.y - label * .22f),
           theme::accentBright, Align::Center, VAlign::Middle);
    p.text(L"33⅓ RPM", Font::LabelSmall,
           D2D1::RectF(center.x - label, center.y + label * .32f, center.x + label, center.y + label * .69f),
           alpha(theme::accentBright, .75f), Align::Center, VAlign::Middle);
    p.popTransform();
    p.circle(center, radius * .067f, theme::backgroundDeep);
    p.ring(center, radius * .067f, alpha(theme::accentBright, .6f), p.dp(1.4f));
    p.circleGradient(center, radius * .027f, theme::text, theme::textMuted);
    p.popTransform();
}

void HomeView::drawTile(ViewContext& c, D2D1_RECT_F r, const wchar_t* icon, const std::wstring& label,
                        const std::wstring& value, const std::wstring& total, const D2D1_COLOR_F& tint,
                        const float* history) {
    Painter& p = c.p;
    const float left = r.left + p.dp(24.f);
    p.text(icon, Font::Icon, D2D1::RectF(left, r.top + p.dp(18.f), left + p.dp(20.f), r.top + p.dp(39.f)), tint);
    p.text(label, Font::LabelMedium, D2D1::RectF(left + p.dp(30.f), r.top + p.dp(19.f), r.right - p.dp(20.f), r.top + p.dp(38.f)), theme::textSecond);
    p.text(value, Font::TitleLarge, D2D1::RectF(left, r.top + p.dp(46.f), r.right - p.dp(130.f), r.top + p.dp(77.f)), theme::text);
    p.text(L"Всего " + total, Font::LabelMedium,
           D2D1::RectF(left, r.top + p.dp(77.f), r.right - p.dp(125.f), r.bottom - p.dp(10.f)), theme::textMuted);
    chart(p, D2D1::RectF(r.right - p.dp(120.f), r.top + p.dp(46.f), r.right - p.dp(24.f), r.bottom - p.dp(22.f)), history, kHistory, tint);
}

void HomeView::drawServerCard(ViewContext& c, D2D1_RECT_F r) {
    Painter& p = c.p;
    w::cardButton(c.ui, r, ActServerCard);
    const float cy = (r.top + r.bottom) / 2.f;
    if (c.server) w::flagAvatar(c.ui, D2D1::Point2F(r.left + p.dp(38.f), cy), p.dp(17.f), c.server->flag, false);
    else w::iconTile(c.ui, D2D1::RectF(r.left + p.dp(20.f), cy - p.dp(19.f), r.left + p.dp(58.f), cy + p.dp(19.f)), glyph::globe, theme::accent);
    const float left = r.left + p.dp(78.f);
    p.text(c.server ? text::wide(c.server->name) : L"Ваш первый сервер", Font::TitleMedium,
           D2D1::RectF(left, r.top + p.dp(16.f), r.right - p.dp(184.f), cy), theme::text, Align::Left, VAlign::Bottom);
    // На автовыборе ядро может само переключиться на другой сервер группы, и человек
    // должен видеть, где он сейчас на самом деле, а не где был в момент подключения.
    std::wstring detail = c.server ? text::wide(std::string(protocolLabel(c.server->protocol)) + "  ·  " + c.server->host)
                                   : L"Добавьте подписку или ключ доступа";
    if (!c.activeServer.empty() && (!c.server || c.activeServer != text::wide(c.server->name))) {
        detail = L"Сейчас: " + c.activeServer;
    }
    p.text(detail, Font::BodyMedium, D2D1::RectF(left, cy + p.dp(5.f), r.right - p.dp(180.f), r.bottom - p.dp(12.f)), theme::textMuted);
    if (c.server) {
        const auto it = c.pings.find(c.server->id);
        w::pingBadge(c.ui, D2D1::Point2F(r.right - p.dp(106.f), cy), it == c.pings.end() ? 0 : it->second);
    }
    p.text(c.server ? L"Сменить  →" : L"Добавить  →", Font::LabelMedium,
           D2D1::RectF(r.right - p.dp(98.f), r.top, r.right - p.dp(24.f), r.bottom), theme::accent, Align::Right, VAlign::Middle);
}
