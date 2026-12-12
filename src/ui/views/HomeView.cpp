#include "ui/views/HomeView.h"

#include <algorithm>
#include <cmath>
#include <cwchar>

#include "core/Text.h"
#include "ui/Format.h"
#include "ui/Sakura.h"

namespace {

using D2D1::Point2F;
using D2D1::RectF;
using w::alpha;

void actionLink(Ui& ui, D2D1_RECT_F row, const std::wstring& label, int action) {
    Painter& p = *ui.p;
    const auto color = ui.isHot(action) ? theme::accentBright : theme::accent;
    if (ui.isHot(action)) p.round(row, p.dp(6.f), theme::accentSoft());
    p.text(label, Font::LabelLarge,
           RectF(row.left + p.dp(3.f), row.top, row.right - p.dp(24.f), row.bottom),
           color, Align::Left, VAlign::Middle);
    p.text(glyph::chevron, Font::Icon,
           RectF(row.right - p.dp(22.f), row.top, row.right - p.dp(3.f), row.bottom),
           color, Align::Center, VAlign::Middle);
    ui.zone(row, action);
}

void record(Painter& p, D2D1_RECT_F card, float angle) {
    const float height = card.bottom - card.top;
    if (card.right - card.left < p.dp(360.f)) return;

    const auto axle = Point2F(card.left + (card.right - card.left) * .65f, card.bottom - height * .20f);
    const float radius = height * 1.16f;
    p.pushOpacity(1.f, card, p.dp(12.f));
    p.circleGradient(axle, radius, w::mix(theme::vinyl, theme::text, .10f), theme::vinyl);
    p.ring(axle, radius, alpha(theme::text, .12f), p.dp(1.f));
    for (int i = 0; i < 32; ++i) {
        const float groove = radius * (.26f + .023f * float(i));
        p.ring(axle, groove, alpha(theme::text, i % 9 == 0 ? .12f : .055f), p.dp(.65f));
        if (i % 2 == 0) {
            p.arc(axle, groove, 212.f, 57.f, alpha(theme::accentBright, .095f), p.dp(1.3f));
        }
    }
    if (theme::active().atmosphere == theme::Atmosphere::Sakura) {
        sakura::label(p, axle, height * .22f, angle);
    } else {
        p.circleGradient(axle, height * .21f, theme::surfaceHigh, theme::vinyl);
        p.ring(axle, height * .21f, theme::strokeStrong(), p.dp(.8f));
    }
    p.circleGradient(axle, p.dp(6.f), theme::recordLabelTop, theme::recordLabelBottom);
    const float left = card.left + (card.right - card.left) * .30f;
    p.roundGradient(RectF(left, card.top, card.right, card.bottom),
                    0.f, theme::heroTop, alpha(theme::heroTop, 0.f), Grad::Horizontal);
    p.popOpacity();
}

std::wstring timer(long long seconds) {
    seconds = std::max(0ll, seconds);
    wchar_t value[32];
    swprintf_s(value, L"%02lld:%02lld:%02lld", seconds / 3600, seconds / 60 % 60, seconds % 60);
    return value;
}

std::wstring graphNumber(float value) {
    wchar_t result[32];
    if (std::abs(value - std::round(value)) < .01f) swprintf_s(result, L"%.0f", value);
    else swprintf_s(result, L"%.1f", value);
    std::wstring label(result);
    std::replace(label.begin(), label.end(), L'.', L',');
    return label;
}

float graphStep(float value) {
    const float factor = std::pow(10.f, std::floor(std::log10(value)));
    for (float step : {1.f, 2.f, 2.5f, 4.f, 5.f}) {
        if (step * factor >= value) return step * factor;
    }
    return 10.f * factor;
}

} // namespace

void HomeView::clearTraffic() {
    second_ = 0;
    down_.fill(-1);
    up_.fill(-1);
}

void HomeView::sampleTraffic(long long down, long long up, unsigned long long second) {
    if (second_ != 0 && second <= second_) return;
    const auto gap = second_ == 0 ? kHistory : std::min<unsigned long long>(kHistory, second - second_);
    const auto shift = static_cast<int>(gap);
    for (auto* values : {&down_, &up_}) {
        std::move(values->begin() + shift, values->end(), values->begin());
        std::fill(values->end() - shift, values->end(), -1);
    }
    down_.back() = std::max(0ll, down);
    up_.back() = std::max(0ll, up);
    second_ = second;
}

HomeView::Status HomeView::status(const ViewContext& c) {
    if (c.checkingConnection) return {theme::warning, L"Проверяем систему", L"Драйвер, права и сеть"};
    switch (c.vpn) {
    case VpnState::Starting:
        return {theme::warning, c.canStopRecovery ? L"Возвращаем связь" : L"Подключаемся",
                c.trafficGuardVerified ? L"Защита удерживает трафик" : L""};
    case VpnState::Stopping:
        return {theme::warning, L"Отключаемся", L""};
    case VpnState::Running:
        if (c.unreachable) {
            return {theme::danger, L"Нет выхода в сеть",
                    c.autoSelect ? L"Ищем живой сервер в группе" : L"Сервер не пропускает трафик"};
        }
        return {theme::success, L"Подключено", timer(c.stats.uptime())};
    case VpnState::Error:
        return {theme::danger, L"Ошибка подключения", L""};
    case VpnState::Stopped:
        break;
    }
    return {theme::textMuted, L"Не подключено", c.server ? L"" : L"Добавьте подписку или ключ доступа"};
}

float HomeView::draw(ViewContext& c, D2D1_RECT_F area) {
    Painter& p = c.p;
    const float width = area.right - area.left;
    const float height = area.bottom - area.top;
    if (width <= 0.f || height <= 0.f) return 0.f;

    const float gap = p.dp(22.f);
    float top = area.top + p.dp(48.f);
    p.pushClip(area);
    p.text(L"Соединение", Font::Headline, RectF(area.left, area.top - p.dp(4.f), area.right, top - p.dp(8.f)),
           theme::text, Align::Left, VAlign::Middle);
    if (height >= p.dp(295.f) && drawBanner(c, RectF(area.left, top, area.right, top + p.dp(60.f)))) {
        top += p.dp(60.f) + p.dp(12.f);
    }

    const bool wide = width >= p.dp(540.f);
    const float cardHeight = p.dp(wide ? 106.f : 146.f);
    const auto control = RectF(area.left, top, area.right, top + cardHeight);
    drawConnection(c, control);
    const float content = control.bottom + gap;
    const float infoWidth = std::clamp(width * .30f, p.dp(184.f), p.dp(290.f));
    if (wide) {
        const float divider = area.right - infoWidth - gap;
        p.line(Point2F(divider, content), Point2F(divider, area.bottom), theme::strokeStrong());
        drawServer(c, RectF(divider + gap, content, area.right, area.bottom));
        if (area.bottom - content >= p.dp(100.f))
            drawTraffic(c, RectF(area.left, content, divider - gap, area.bottom));
    } else {
        drawServer(c, RectF(area.left, content, area.right, area.bottom), true);
        const float traffic = content + p.dp(125.f);
        if (area.bottom - traffic >= p.dp(100.f))
            drawTraffic(c, RectF(area.left, traffic, area.right, area.bottom));
    }
    p.popClip();
    return 0.f;
}

void HomeView::drawConnection(ViewContext& c, D2D1_RECT_F r) {
    Painter& p = c.p;
    p.round(r, p.dp(12.f), theme::heroTop);
    record(p, r, c.angle);
    p.roundBorder(r, p.dp(12.f), theme::stroke());

    const Status look = status(c);
    const float left = r.left + p.dp(19.f);
    const float width = r.right - r.left;
    const bool wide = width >= p.dp(540.f);
    const float right = wide ? r.left + width * .53f : r.right - p.dp(14.f);
    const float y = r.top + p.dp(17.f);
    p.circle(Point2F(left + p.dp(5.f), y + p.dp(22.f)), p.dp(5.2f), look.tint);
    const auto title = RectF(left + p.dp(19.f), y, right, y + p.dp(44.f));
    const Font font = p.measure(look.title, Font::Headline, 10000.f).width <= title.right - title.left
        ? Font::Headline : Font::TitleLarge;
    p.text(look.title, font, title, theme::text, Align::Left, VAlign::Middle);
    p.text(look.detail, Font::BodyLarge, RectF(left, y + p.dp(44.f), right, y + p.dp(68.f)),
           theme::textSecond, Align::Left, VAlign::Middle);

    const bool busy = c.checkingConnection ||
        (!c.canStopRecovery && (c.vpn == VpnState::Starting || c.vpn == VpnState::Stopping));
    const bool canStop = c.vpn == VpnState::Running || c.canStopRecovery;
    const std::wstring label = busy ? L"Подождите…" : canStop ? L"Отключить"
                            : c.server ? L"Подключить" : L"Добавить сервер";
    const float height = p.dp(42.f);
    const float buttonWidth = std::min(right - left, std::max(p.dp(147.f), w::buttonWidth(p, label, nullptr, height)));
    const float buttonBottom = wide ? (r.top + r.bottom + height) * .5f : r.bottom - p.dp(14.f);
    const float buttonLeft = wide ? r.right - p.dp(21.f) - buttonWidth : left;
    w::primaryButton(c.ui, RectF(buttonLeft, buttonBottom - height, buttonLeft + buttonWidth, buttonBottom),
                     label, nullptr, canStop || c.server ? ActConnect : ActServerCard, !busy);
}

void HomeView::drawServer(ViewContext& c, D2D1_RECT_F r, bool compact) {
    Painter& p = c.p;
    const auto band = [&](float y, float h) { return RectF(r.left, y, r.right, y + p.dp(h)); };
    if (theme::active().atmosphere == theme::Atmosphere::Sakura) {
        const float bottom = std::min(r.bottom, r.top + p.dp(compact ? 114.f : 350.f));
        p.round(RectF(r.left - p.dp(8.f), r.top - p.dp(5.f), r.right + p.dp(5.f), bottom),
                p.dp(8.f), alpha(theme::backgroundDeep, .73f));
    }
    w::sectionLabel(c.ui, band(r.top, 19.f), L"Сервер");
    const float nameY = r.top + p.dp(24.f);
    if (c.server) w::flagAvatar(c.ui, Point2F(r.left + p.dp(16.f), nameY + p.dp(22.f)), p.dp(16.f), c.server->flag, false);
    const float nameX = r.left + p.dp(c.server ? 43.f : 0.f);
    const auto name = !c.activeServer.empty() ? c.activeServer : c.server ? text::wide(c.server->name) : L"Нет сервера";
    p.text(name, Font::TitleLarge, RectF(nameX, nameY, r.right, nameY + p.dp(28.f)),
           theme::text, Align::Left, VAlign::Middle);
    if (c.server) {
        auto detail = c.autoSelect ? L"Автовыбор" : text::wide(protocolLabel(c.server->protocol));
        if (c.vpn == VpnState::Running && c.stats.onBackup()) detail = L"Резервный сервер";
        else if (!c.autoSelect && !c.server->xray.empty()) detail += L" · " + text::wide(c.server->xray);
        p.text(detail, Font::BodyMedium, RectF(nameX, nameY + p.dp(28.f), r.right, nameY + p.dp(47.f)),
               theme::textMuted, Align::Left, VAlign::Middle);
    }
    float y = nameY + p.dp(51.f);
    const wchar_t* serverAction = c.server ? L"Сменить сервер" : L"Добавить сервер";
    if (compact) {
        const float middle = (r.left + r.right) * .5f;
        actionLink(c.ui, RectF(r.left, y, middle - p.dp(4.f), y + p.dp(36.f)), serverAction, ActServerCard);
        actionLink(c.ui, RectF(middle, y, r.right, y + p.dp(36.f)), L"Диагностика", ActDiagnostics);
        return;
    }
    actionLink(c.ui, band(y, 36.f), serverAction, ActServerCard);
    y += p.dp(45.f);
    const auto data = [&](const wchar_t* label, const std::wstring& value) {
        p.line(Point2F(r.left, y), Point2F(r.right, y), theme::stroke());
        const float middle = r.left + (r.right - r.left) * .48f;
        p.text(label, Font::BodyMedium, RectF(r.left, y, middle, y + p.dp(40.f)),
               theme::textSecond, Align::Left, VAlign::Middle);
        p.text(value, Font::LabelLarge, RectF(middle, y, r.right - p.dp(1.f), y + p.dp(40.f)),
               theme::text, Align::Right, VAlign::Middle);
        y += p.dp(40.f);
    };
    const auto ping = c.server ? c.pings.find(c.server->id) : c.pings.end();
    const bool connected = c.vpn == VpnState::Running;
    const int latency = connected ? c.latency : ping != c.pings.end() ? ping->second : 0;
    data(L"Задержка", latency > 0 ? std::to_wstring(latency) + L" мс" : L"—");
    data(L"Режим", c.state.settings.transport == Transport::Tunnel ? L"Туннель" : L"Прокси");
    const auto& rules = c.state.routing;
    data(L"Правила", rules.active() ? L"По профилю"
         : rules.appMode != AppMode::All || rules.siteMode == SiteMode::Only || !rules.sites().empty()
             ? L"Выборочные" : L"Обычные");
    p.line(Point2F(r.left, y), Point2F(r.right, y), theme::stroke());
    actionLink(c.ui, band(y + p.dp(4.f), 38.f), L"Диагностика сети", ActDiagnostics);
    y += p.dp(46.f);
    if (connected && !c.stream && y + p.dp(38.f) <= r.bottom) {
        const std::wstring label = c.checkingWhere ? L"Проверяем выход…" :
                                   c.whereAmI.empty() ? L"Проверить внешний IP" : c.whereAmI;
        if (c.checkingWhere) p.text(label, Font::BodyMedium, band(y, 38.f), theme::textMuted, Align::Left, VAlign::Middle);
        else actionLink(c.ui, band(y, 38.f), label, ActCheckIp);
    }
}

void HomeView::drawTraffic(ViewContext& c, D2D1_RECT_F r) {
    Painter& p = c.p;
    const bool running = c.vpn == VpnState::Running;
    if (theme::active().atmosphere == theme::Atmosphere::Sakura) {
        p.round(RectF(r.left - p.dp(8.f), r.top - p.dp(5.f), r.right + p.dp(8.f), r.bottom),
                p.dp(8.f), alpha(theme::backgroundDeep, .63f));
    }
    const auto down = running && second_ ? down_.back() : 0ll;
    const auto up = running && second_ ? up_.back() : 0ll;
    const float middle = r.left + (r.right - r.left) * .50f;
    p.text(L"Трафик", Font::TitleLarge, RectF(r.left, r.top, r.right, r.top + p.dp(28.f)), theme::text);
    p.text(L"↓  " + fmt::bitRate(down), Font::TitleMedium, RectF(r.left, r.top + p.dp(32.f), middle, r.top + p.dp(57.f)),
           theme::accent);
    p.text(L"↑  " + fmt::bitRate(up), Font::TitleMedium, RectF(middle, r.top + p.dp(32.f), r.right, r.top + p.dp(57.f)),
           theme::textSecond);

    const auto plot = RectF(r.left + p.dp(49.f), r.top + p.dp(82.f), r.right - p.dp(3.f), r.bottom - p.dp(24.f));
    if (plot.bottom - plot.top < p.dp(24.f)) return;
    float peak = 0.f;
    if (running && second_) {
        peak = static_cast<float>(std::max(*std::max_element(down_.begin(), down_.end()),
                                           *std::max_element(up_.begin(), up_.end())));
    }
    const bool mbps = peak >= 125000.f;
    const float divisor = mbps ? 125000.f : 125.f;
    const float step = graphStep(std::max(mbps ? .25f : 25.f, peak / divisor / 4.f));
    p.text(mbps ? L"Мбит/с" : L"Кбит/с", Font::LabelMedium,
           RectF(r.left, plot.top - p.dp(20.f), plot.right, plot.top), theme::textMuted);

    for (int i = 0; i <= 4; ++i) {
        const float y = plot.bottom - (plot.bottom - plot.top) * float(i) / 4.f;
        p.line(Point2F(plot.left, y), Point2F(plot.right, y), theme::stroke());
        p.text(graphNumber(step * i), Font::LabelMedium,
               RectF(r.left, y - p.dp(9.f), plot.left - p.dp(8.f), y + p.dp(9.f)),
               theme::textMuted, Align::Right, VAlign::Middle);
    }
    for (int i = 0; i <= 3; ++i) {
        const float x = plot.left + (plot.right - plot.left) * float(i) / 3.f;
        p.line(Point2F(x, plot.top), Point2F(x, plot.bottom), theme::stroke());
        const float distance = p.dp(i == 3 ? 63.f : 35.f);
        const auto label = i == 3 ? std::wstring(L"Сейчас") : std::to_wstring(45 - i * 15) + L" с";
        p.text(label, Font::LabelMedium,
               RectF(std::max(plot.left, x - distance), plot.bottom + p.dp(6.f), std::min(plot.right, x + distance), r.bottom),
               theme::textMuted, i == 0 ? Align::Left : i == 3 ? Align::Right : Align::Center, VAlign::Middle);
    }
    if (!running || !second_) return;
    const auto series = [&](const auto& values, const D2D1_COLOR_F& color) {
        auto previous = Point2F();
        for (int i = 0; i < kHistory; ++i) {
            if (values[i] < 0) continue;
            const auto point = Point2F(plot.left + (plot.right - plot.left) * float(i) / float(kHistory - 1),
                 plot.bottom - (plot.bottom - plot.top) * static_cast<float>(values[i]) / (divisor * step * 4.f));
            if (i && values[i - 1] >= 0) p.line(previous, point, color, p.dp(1.55f));
            if (i == kHistory - 1) p.circle(point, p.dp(2.5f), color);
            previous = point;
        }
    };
    series(up_, theme::textMuted);
    series(down_, theme::accent);
}

bool HomeView::drawBanner(ViewContext& c, D2D1_RECT_F r) {
    Painter& p = c.p;
    const bool active = c.vpn == VpnState::Running;
    const bool error = c.vpn == VpnState::Error && !c.vpnError.empty();
    const float cy = (r.top + r.bottom) * .5f;
    auto lines = [&](const D2D1_COLOR_F& tint, const wchar_t* icon, const std::wstring& title, const std::wstring& detail,
                     float right) {
        p.text(icon, Font::Icon, D2D1::RectF(r.left + p.dp(18.f), r.top, r.left + p.dp(46.f), r.bottom), tint,
               Align::Center, VAlign::Middle);
        p.text(title, Font::TitleMedium, D2D1::RectF(r.left + p.dp(58.f), cy - p.dp(21.f), right, cy + p.dp(1.f)),
               theme::text, Align::Left, VAlign::Middle);
        p.text(detail, Font::BodyMedium, D2D1::RectF(r.left + p.dp(58.f), cy + p.dp(2.f), right, cy + p.dp(21.f)),
               theme::textMuted, Align::Left, VAlign::Middle);
    };
    auto tinted = [&](const D2D1_COLOR_F& tint, int id) {
        w::cardButton(c.ui, r, id);
        p.roundBorder(r, p.dp(w::kRowRadius), alpha(tint, .35f));
    };

    if (active && c.unreachable && !c.autoSelect) {
        // Одиночный сервер не отвечает: ядро само не переключится, предлагаем выход.
        tinted(theme::danger, ActHealthAction);
        lines(theme::danger, glyph::warning, L"Сервер не пропускает трафик", L"Возможно, он заблокирован или перегружен",
              r.right - p.dp(220.f));
        p.text(L"Включить автовыбор  →", Font::LabelLarge, D2D1::RectF(r.right - p.dp(220.f), r.top, r.right - p.dp(22.f), r.bottom),
               theme::accentBright, Align::Right, VAlign::Middle);
        return true;
    }
    if (active && c.needReconnect) {
        tinted(theme::warning, ActReconnect);
        lines(theme::warning, glyph::refresh, L"Применить новые настройки", L"Переподключение займёт несколько секунд",
              r.right - p.dp(190.f));
        p.text(L"Переподключить  →", Font::LabelLarge, D2D1::RectF(r.right - p.dp(190.f), r.top, r.right - p.dp(22.f), r.bottom),
               theme::accentBright, Align::Right, VAlign::Middle);
        return true;
    }
    if (error) {
        // Сюда попадают и ограничения драйвера: название объясняет сам способ подключения.
        const float proxyButton = w::buttonWidth(p, L"Режим прокси", glyph::shield, p.dp(42.f));
        const float right = c.proxyHint ? r.right - p.dp(36.f) - proxyButton : r.right - p.dp(22.f);
        if (c.proxyHint) {
            w::card(c.ui, r);
            p.roundBorder(r, p.dp(w::kCardRadius), alpha(theme::danger, .35f));
        } else {
            tinted(theme::danger, ActDiagnostics);
        }
        lines(theme::danger, glyph::warning, L"Не удалось подключиться", c.vpnError, right);
        if (c.proxyHint) {
            w::primaryButton(c.ui, D2D1::RectF(r.right - p.dp(22.f) - proxyButton, cy - p.dp(21.f), r.right - p.dp(22.f), cy + p.dp(21.f)),
                             L"Режим прокси", glyph::shield, ActUseProxyMode);
        }
        return true;
    }
    return false;
}
