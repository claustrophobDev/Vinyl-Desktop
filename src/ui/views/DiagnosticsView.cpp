#include "ui/views/DiagnosticsView.h"

#include <algorithm>

#include "ui/Format.h"
#include "ui/Theme.h"
#include "ui/views/ViewContext.h"

namespace {

using diagnostics::Report;
using diagnostics::Stage;
using diagnostics::State;
using diagnostics::VpnProbe;

struct Summary {
    const wchar_t* title;
    const wchar_t* detail;
    D2D1_COLOR_F color;
};

Summary scanSummary(const Report& r, bool stale) {
    switch (r.state) {
    case State::Idle: return {L"Проверьте связь", L"Быстрая проверка или замер в течение минуты.", theme::accent};
    case State::Cancelled: return {L"Проверка остановлена", L"Ниже показаны собранные результаты.", theme::textMuted};
    case State::Failed: return {L"Проверка прервалась", L"Запустите её ещё раз.", theme::danger};
    case State::Running:
        switch (r.stage) {
        case Stage::Computer: return {L"Снимаем показатели Windows", L"Измеряем нагрузку и читаем сетевые настройки.", theme::accent};
        case Stage::Network: return {L"Проверяем сеть", L"Разрешаем имя и ждём первый ответ HTTPS.", theme::accent};
        case Stage::Vpn: return {L"Проверяем VPN", L"Проверяем локальное ядро и выход через сервер.", theme::accent};
        case Stage::Monitoring: return {L"Замеряем связь", L"Повторяем запросы, чтобы заметить пропуски.", theme::accent};
        }
        break;
    case State::Finished: break;
    }
    const bool blocker = std::any_of(r.checks.begin(), r.checks.end(), [](const auto& check) {
        return check.severity == env::Severity::Error;
    });
    if (blocker) return {L"Есть препятствие для подключения", L"Откройте карточку VPN для подробностей.", theme::danger};
    if (!r.https.replies) return {L"Сайт проверки не ответил", L"Проверьте DNS и состояние сети в карточке «Сеть».", theme::danger};
    if (stale) return {L"Сеанс VPN изменился", L"Повторите проверку для текущего подключения.", theme::warning};
    if (r.vpn == VpnProbe::TimedOut || r.vpn == VpnProbe::OutboundUnavailable) {
        return {L"VPN требует внимания", L"Откройте карточку VPN для подробностей.", theme::warning};
    }
    if (r.https.replies < r.https.attempts)
        return {L"Часть запросов осталась без ответа", L"Посмотрите результаты замеров в карточке «Сеть».", theme::warning};
    if (!r.dns.value_or(false))
        return {L"Windows не разрешила имя сайта", L"HTTPS ответил. В сети может использоваться прокси со своим DNS.", theme::warning};
    if (!r.checks.empty()) return {L"Проверка завершена с замечаниями", L"Посмотрите предупреждения в карточке VPN.", theme::warning};
    return r.vpn == VpnProbe::Available
        ? Summary{L"Сеть и сервер отвечают", L"Проверка HTTPS через сервер VPN прошла.", theme::success}
        : Summary{L"Сеть отвечает", L"Подключитесь, чтобы измерить выход через сервер VPN.", theme::success};
}

std::wstring percent(const std::optional<unsigned>& value) {
    return value ? std::to_wstring(*value) + L"%" : L"—";
}

std::wstring samples(const diagnostics::Samples& value) {
    if (!value.attempts) return L"—";
    std::wstring text = std::to_wstring(value.replies) + L" из " + std::to_wstring(value.attempts);
    if (value.replies) text += L" · в среднем " + std::to_wstring(value.averageMs()) + L" мс";
    return text;
}

const wchar_t* dnsStatus(const Report& r) {
    if (!r.dns) return L"—";
    return *r.dns ? L"Имя разрешено" : L"Имя не разрешилось";
}

const wchar_t* vpnStatus(const Report& r, bool stale) {
    if (stale) return L"Сеанс сменился";
    switch (r.vpn) {
    case VpnProbe::Pending: return L"Ожидает проверки";
    case VpnProbe::Offline: return L"VPN был отключён";
    case VpnProbe::TimedOut: return L"Замер VPN не завершился";
    case VpnProbe::OutboundUnavailable: return L"Сервер не прошёл проверку";
    case VpnProbe::Available: return L"Сервер отвечает";
    }
    return L"—";
}

using Lines = std::vector<std::pair<std::wstring, std::wstring>>;

Lines computerLines(const Report& r) {
    Lines lines = {
        {L"Windows", r.windows.empty() ? L"—" : r.windows},
        {L"Архитектура", r.architecture.empty() ? L"—" : r.architecture},
        {L"Нагрузка CPU при замере", percent(r.cpuPercent)},
        {L"Занято памяти", percent(r.memoryPercent)},
        {L"С запуска Windows", r.windows.empty() ? L"—" : fmt::duration(static_cast<long long>(r.uptimeSeconds))},
    };
    if (r.extended) {
        lines.emplace_back(L"Пиковая нагрузка CPU", percent(r.peakCpuPercent));
        lines.emplace_back(L"Пиковое использование памяти", percent(r.peakMemoryPercent));
    }
    return lines;
}

Lines networkLines(const Report& r) {
    std::wstring addresses;
    if (r.ipv4) addresses = L"IPv4";
    if (r.ipv6) addresses += r.ipv4 ? L" и IPv6" : L"IPv6";
    if (addresses.empty()) addresses = L"—";
    return {
        {L"Интерфейс при старте", r.adapter.empty() ? L"—" :
             r.adapter + (r.adapterUp && !*r.adapterUp ? L" · отключён" : L"")},
        {L"Маршрут по умолчанию", r.windows.empty() ? L"—" : r.defaultRoute ? L"Найден" : L"Не найден"},
        {L"Адреса", addresses},
        {L"DNS Windows · www.gstatic.com", dnsStatus(r)},
        {L"Ответы HTTPS · www.gstatic.com", samples(r.https)},
        {L"Ответы ICMP от шлюза IPv4", r.gatewayAvailable ? samples(r.gateway) : L"Замер недоступен"},
    };
}

Lines vpnLines(const Report& r, const connection::Snapshot& c, bool stale) {
    Lines lines = {
        {L"Сейчас", statusText(c.vpn)},
        {L"Проверка сервера", vpnStatus(r, stale)},
    };
    if (r.vpn == VpnProbe::Available && !stale) lines.emplace_back(L"HTTPS через VPN", std::to_wstring(r.vpnMs) + L" мс");
    if (r.vpn == VpnProbe::TimedOut && !stale) {
        lines.emplace_back(L"Что проверить", L"Повторите замер. Если он снова зависнет, откройте журнал ядра в настройках.");
    }
    if (r.vpn == VpnProbe::OutboundUnavailable && !stale) {
        lines.emplace_back(L"Что проверить", L"Проверьте, отвечает ли сайт в карточке «Сеть», затем попробуйте другой сервер.");
    }
    if (c.guardHeld) lines.emplace_back(L"Защита трафика", c.guardHealthy ? L"Фильтры активны" : L"Фильтры требуют проверки");
    return lines;
}

float drawLines(Ui& ui, D2D1_RECT_F area, const wchar_t* title, const Lines& lines) {
    Painter& p = *ui.p;
    const float left = area.left + p.dp(20.f);
    const float right = area.right - p.dp(20.f);
    const float valueLeft = left + (right - left) * .47f;
    std::vector<float> heights;
    float height = p.dp(50.f);
    for (const auto& [name, value] : lines) {
        const float labelHeight = p.paragraphHeight(name, Font::LabelMedium, valueLeft - left - p.dp(12.f));
        const float valueHeight = p.paragraphHeight(value, Font::BodyMedium, right - valueLeft);
        const float row = std::max(p.dp(32.f), std::max(labelHeight, valueHeight) + p.dp(12.f));
        heights.push_back(row);
        height += row;
    }
    area.bottom = area.top + height + p.dp(10.f);
    w::card(ui, area);
    p.text(title, Font::TitleMedium, D2D1::RectF(left, area.top + p.dp(16.f), right, area.top + p.dp(42.f)), theme::text);
    float y = area.top + p.dp(44.f);
    for (size_t i = 0; i < lines.size(); ++i) {
        w::divider(ui, D2D1::RectF(left, y, right, y + p.dp(1.f)));
        const float labelTop = y + (heights[i] - p.paragraphHeight(lines[i].first, Font::LabelMedium,
                                                                  valueLeft - left - p.dp(12.f))) * .5f;
        const float valueTop = y + (heights[i] - p.paragraphHeight(lines[i].second, Font::BodyMedium,
                                                                  right - valueLeft)) * .5f;
        p.paragraph(lines[i].first, Font::LabelMedium, D2D1::RectF(left, labelTop, valueLeft - p.dp(12.f), y + heights[i]),
                    theme::textMuted);
        p.paragraph(lines[i].second, Font::BodyMedium, D2D1::RectF(valueLeft, valueTop, right, y + heights[i]),
                    theme::textSecond);
        y += heights[i];
    }
    return area.bottom + p.dp(12.f);
}

Lines issueLines(const std::vector<env::Check>& checks) {
    Lines lines;
    for (const auto& check : checks) {
        const wchar_t* severity = check.severity == env::Severity::Error ? L"Ошибка · " : L"Предупреждение · ";
        lines.emplace_back(severity + check.title, check.detail);
    }
    return lines;
}

void drawTile(Ui& ui, D2D1_RECT_F box, int action, int selected, const wchar_t* icon,
              const wchar_t* title, const std::wstring& headline, const std::wstring& detail, const D2D1_COLOR_F& color) {
    Painter& p = *ui.p;
    w::cardButton(ui, box, action, action == selected);
    const float left = box.left + p.dp(14.f);
    const float right = box.right - p.dp(12.f);
    p.text(icon, Font::Icon, D2D1::RectF(left, box.top + p.dp(8.f), left + p.dp(24.f), box.top + p.dp(34.f)),
           color, Align::Center, VAlign::Middle);
    p.text(title, Font::TitleMedium, D2D1::RectF(left + p.dp(32.f), box.top + p.dp(8.f), right, box.top + p.dp(34.f)),
           theme::text, Align::Left, VAlign::Middle);
    p.text(headline, Font::BodyMedium, D2D1::RectF(left, box.top + p.dp(38.f), right, box.top + p.dp(59.f)), color);
    p.text(detail, Font::LabelMedium, D2D1::RectF(left, box.top + p.dp(61.f), right, box.bottom - p.dp(4.f)),
           theme::textMuted);
}

void drawProgress(Painter& p, D2D1_RECT_F track, float progress) {
    p.round(track, p.dp(3.f), theme::strokeStrong());
    track.right = track.left + (track.right - track.left) * std::clamp(progress, 0.f, 1.f);
    if (track.right > track.left) p.roundGradient(track, p.dp(3.f), theme::accentDeep, theme::accentBright);
}

} // namespace

void DiagnosticsView::select(int action) { section_ = section_ == action ? ActNone : action; }

float DiagnosticsView::draw(Ui& ui, D2D1_RECT_F area, float scroll, const Report& r,
                            const connection::Snapshot& c, bool stale, const std::vector<DiagnosticEvent>& events) const {
    Painter& p = *ui.p;
    w::screenHeader(ui, D2D1::RectF(area.left, area.top, area.right, area.top + p.dp(52.f)),
                    L"Vinyl Diagnostics", L"Windows, сеть и подключение VPN");

    const auto viewport = D2D1::RectF(area.left, area.top + p.dp(62.f), area.right, area.bottom);
    p.pushClip(viewport);
    p.offset(0.f, -scroll);
    ui.offsetY = -scroll;
    const float contentRight = viewport.right - p.dp(12.f);
    float detailLeft = viewport.left;
    const auto line = [&](float top, float bottom) { return D2D1::RectF(detailLeft, top, contentRight, bottom); };
    const float left = viewport.left + p.dp(22.f);
    const float right = contentRight - p.dp(22.f);
    const float top = viewport.top;
    float y = top + p.dp(152.f);
    const auto summary = scanSummary(r, stale);
    w::card(ui, line(top, y));
    p.round(D2D1::RectF(viewport.left, top + p.dp(18.f), viewport.left + p.dp(3.f), top + p.dp(75.f)),
            p.dp(1.5f), summary.color);
    p.text(summary.title, Font::TitleLarge, D2D1::RectF(left, top + p.dp(15.f), right, top + p.dp(48.f)), theme::text);
    p.text(summary.detail, Font::BodyMedium, D2D1::RectF(left, top + p.dp(50.f), right, top + p.dp(76.f)),
           theme::textSecond, Align::Left, VAlign::Middle);

    const bool running = r.state == State::Running;
    const float buttonHeight = p.dp(36.f);
    const float buttonTop = top + p.dp(93.f);
    float x = left;
    const auto button = [&](const wchar_t* label, const wchar_t* icon, int action, bool primary) {
        const float width = w::buttonWidth(p, label, icon, buttonHeight);
        const auto box = D2D1::RectF(x, buttonTop, x + width, buttonTop + buttonHeight);
        if (primary) w::primaryButton(ui, box, label, icon, action);
        else w::secondaryButton(ui, box, label, icon, action);
        x = box.right + p.dp(8.f);
    };
    if (running) {
        button(L"Остановить", glyph::close, ActDiagCancel, false);
        const int expected = r.extended ? diagnostics::kMonitorSamples : diagnostics::kQuickSamples;
        const std::wstring progress = std::to_wstring(r.https.attempts) + L" из " + std::to_wstring(expected) + L" замеров";
        p.text(progress, Font::LabelMedium, D2D1::RectF(x + p.dp(8.f), buttonTop, right, buttonTop + buttonHeight),
               theme::textMuted, Align::Right, VAlign::Middle);
        drawProgress(p, D2D1::RectF(x + p.dp(9.f), buttonTop + p.dp(15.f), right - p.dp(112.f), buttonTop + p.dp(21.f)),
                     static_cast<float>(r.https.attempts) / expected);
    } else {
        button(L"Проверить", glyph::play, ActDiagQuick, true);
        button(L"Замер на минуту", glyph::stopwatch, ActDiagMonitor, false);
        if (r.state != State::Idle || !c.checks.empty() || !c.error.empty() || !events.empty()) {
            button(L"Копировать отчёт", glyph::copy, ActDiagCopy, false);
        }
    }

    y += p.dp(12.f);
    const float gap = p.dp(9.f);
    const bool split = contentRight - viewport.left >= p.dp(740.f);
    const float width = split ? p.dp(207.f) : (contentRight - viewport.left - 2.f * gap) / 3.f;
    const float tileHeight = p.dp(85.f);
    const float rowEnd = y + (split ? tileHeight * 3.f + gap * 2.f : tileHeight);
    const auto tile = [&](int index) {
        const float left = viewport.left + (split ? 0.f : index * (width + gap));
        const float top = y + (split ? index * (tileHeight + gap) : 0.f);
        return D2D1::RectF(left, top, left + width, top + tileHeight);
    };
    const bool loadHigh = r.peakCpuPercent.value_or(0) >= 90 || r.peakMemoryPercent.value_or(0) >= 90;
    drawTile(ui, tile(0), ActDiagComputer, section_, glyph::computer, L"Компьютер",
             L"CPU " + percent(r.cpuPercent) + L" · RAM " + percent(r.memoryPercent),
             loadHigh ? L"Была высокая нагрузка" : L"Нагрузка при замере",
             loadHigh ? theme::warning : theme::accentBright);
    const bool missed = r.https.attempts > r.https.replies;
    const std::wstring replies = r.https.attempts
        ? std::to_wstring(r.https.replies) + L" из " + std::to_wstring(r.https.attempts) + L" ответов HTTPS" : L"Ожидает проверки";
    drawTile(ui, tile(1), ActDiagNetwork, section_, glyph::globe, L"Сеть", replies,
             r.adapter.empty() ? L"DNS, HTTPS и шлюз" : r.adapter, missed ? theme::warning : theme::accentBright);
    const bool vpnIssue = !stale && (r.vpn == VpnProbe::TimedOut || r.vpn == VpnProbe::OutboundUnavailable);
    drawTile(ui, tile(2), ActDiagVpn, section_, glyph::shield, L"VPN", vpnStatus(r, stale),
             r.vpn == VpnProbe::Available && !stale ? std::to_wstring(r.vpnMs) + L" мс через сервер" : statusText(c.vpn),
             vpnIssue ? theme::warning : theme::accentBright);
    if (split) {
        detailLeft += width + p.dp(17.f);
        p.line(D2D1::Point2F(detailLeft - p.dp(8.f), y), D2D1::Point2F(detailLeft - p.dp(8.f), rowEnd), theme::stroke());
    } else {
        y = rowEnd + p.dp(12.f);
    }

    if (section_ == ActDiagComputer) y = drawLines(ui, line(y, y), L"Показатели Windows", computerLines(r));
    if (section_ == ActDiagNetwork) {
        auto rows = networkLines(r);
        if (r.gateway.attempts > r.gateway.replies) {
            rows.emplace_back(L"Пропуски ICMP", L"Некоторые шлюзы не отвечают на ping. Сравните с ответами HTTPS.");
        }
        y = drawLines(ui, line(y, y), L"Проверка сети", rows);
    }
    if (section_ == ActDiagVpn) {
        auto rows = vpnLines(r, c, stale);
        if (!c.error.empty()) rows.emplace_back(L"Последнее подключение", c.error);
        y = drawLines(ui, line(y, y), L"Состояние VPN", rows);
        if (!r.checks.empty()) y = drawLines(ui, line(y, y), L"Проверка при запуске диагностики", issueLines(r.checks));
        if (!c.checks.empty()) y = drawLines(ui, line(y, y), L"Последняя проверка перед подключением", issueLines(c.checks));
        const float height = p.dp(38.f);
        float actionX = detailLeft;
        if (c.proxyHint && !c.busy) {
            const float proxyWidth = w::buttonWidth(p, L"Подключиться в режиме прокси", glyph::shield, height);
            w::secondaryButton(ui, D2D1::RectF(actionX, y, actionX + proxyWidth, y + height),
                               L"Подключиться в режиме прокси", glyph::shield, ActUseProxyMode);
            actionX += proxyWidth + p.dp(8.f);
        }
        const float reportWidth = w::buttonWidth(p, L"Отчёт для поддержки", glyph::copy, height);
        if (actionX + reportWidth > contentRight && actionX != detailLeft) {
            y += height + p.dp(8.f);
            actionX = detailLeft;
        }
        w::secondaryButton(ui, D2D1::RectF(actionX, y, std::min(contentRight, actionX + reportWidth), y + height),
                           L"Отчёт для поддержки", glyph::copy, ActCopyReport);
        y += height + p.dp(12.f);
    }
    if (!events.empty()) {
        Lines history;
        for (auto it = events.rbegin(); it != events.rend(); ++it) history.emplace_back(it->time, it->text);
        y = drawLines(ui, line(y, y), L"События сеанса", history);
    }
    const float height = std::max(y, rowEnd) - viewport.top;
    p.resetOffset();
    ui.offsetY = 0.f;
    p.popClip();
    w::scrollbar(ui, viewport, height, scroll);
    return height;
}

void DiagnosticsView::drawPreflight(Ui& ui, D2D1_RECT_F area, const connection::Snapshot& c, bool tunnel) const {
    Painter& p = *ui.p;
    std::erase_if(ui.zones, [&](const Zone& zone) {
        const auto& r = zone.rect;
        return r.left < area.right && r.right > area.left && r.top < area.bottom && r.bottom > area.top;
    });
    p.rect(area, theme::rgb(0x07060C, .74f));
    const bool running = c.checking;
    const float width = std::min(area.right - area.left - p.dp(36.f), p.dp(610.f));
    const float centerX = (area.left + area.right) * .5f;
    const float left = centerX - width * .5f;
    const auto blocker = std::find_if(c.checks.begin(), c.checks.end(), [&](const auto& check) {
        return check.severity == env::Severity::Error && check.title == c.error;
    });
    const std::wstring title = running ? L"Проверка перед подключением" : L"Подключение требует внимания";
    const std::wstring detail = running
        ? L"Vinyl проверяет файлы ядра, сетевой интерфейс и настройки Windows."
        : blocker != c.checks.end() ? blocker->detail : c.error;
    const float textWidth = width - p.dp(48.f);
    const float textHeight = std::clamp(p.paragraphHeight(detail, Font::BodyLarge, textWidth) + p.dp(6.f),
                                        p.dp(26.f), p.dp(128.f));
    const float height = p.dp(running ? 214.f : 241.f) + textHeight;
    const float top = (area.top + area.bottom - height) * .5f;
    const auto box = D2D1::RectF(left, top, left + width, top + height);
    const auto tint = running ? theme::accentBright : theme::warning;
    const auto iconCenter = D2D1::Point2F(left + p.dp(53.f), top + p.dp(54.f));
    w::surface(p, box, p.dp(24.f), theme::heroTop, theme::surface,
               w::alpha(tint, .32f), p.dp(20.f), .6f);
    p.glow(iconCenter, p.dp(50.f), tint, .18f);
    p.ring(iconCenter, p.dp(31.f), w::alpha(tint, .27f));
    p.ring(iconCenter, p.dp(24.f), w::alpha(tint, .47f));
    p.text(glyph::diagnostics, Font::Icon, D2D1::RectF(iconCenter.x - p.dp(22.f), iconCenter.y - p.dp(22.f),
                                                    iconCenter.x + p.dp(22.f), iconCenter.y + p.dp(22.f)),
           tint, Align::Center, VAlign::Middle);
    const float textLeft = left + p.dp(24.f);
    const float right = box.right - p.dp(24.f);
    p.text(tunnel ? L"ТУННЕЛЬ" : L"СИСТЕМНЫЙ ПРОКСИ", Font::LabelSmall,
           D2D1::RectF(left + p.dp(99.f), top + p.dp(27.f), right, top + p.dp(47.f)), tint);
    p.text(title, Font::TitleLarge, D2D1::RectF(left + p.dp(99.f), top + p.dp(48.f), right, top + p.dp(80.f)), theme::text);
    float y = top + p.dp(103.f);
    if (!running && blocker != c.checks.end()) {
        p.text(c.error, Font::TitleMedium, D2D1::RectF(textLeft, y, right, y + p.dp(27.f)), tint);
        y += p.dp(29.f);
    }
    p.paragraph(detail, Font::BodyLarge, D2D1::RectF(textLeft, y, right, y + textHeight), theme::textSecond);
    y += textHeight + p.dp(14.f);
    const wchar_t* checks[] = {L"Windows", L"Интерфейс", L"Ядро VPN"};
    const float cell = textWidth / 3.f;
    if (running) {
        for (int i = 0; i < 3; ++i) {
            const float x = textLeft + i * cell;
            const auto segment = D2D1::RectF(x, y, x + cell - p.dp(8.f), y + p.dp(29.f));
            p.round(segment, p.dp(7.f), theme::accentSoft());
            p.text(checks[i], Font::LabelMedium, segment, tint, Align::Center, VAlign::Middle);
        }
    }
    const float buttonHeight = p.dp(38.f);
    const float bottom = box.bottom - p.dp(18.f);
    const wchar_t* close = running ? L"Скрыть" : L"Закрыть";
    const float closeWidth = w::buttonWidth(p, close, nullptr, buttonHeight);
    w::secondaryButton(ui, D2D1::RectF(right - closeWidth, bottom - buttonHeight, right, bottom),
                       close, nullptr, ActPreflightClose);
    if (!running) {
        const wchar_t* label = L"Открыть диагностику";
        const float openWidth = w::buttonWidth(p, label, glyph::diagnostics, buttonHeight);
        w::primaryButton(ui, D2D1::RectF(textLeft, bottom - buttonHeight, textLeft + openWidth, bottom),
                         label, glyph::diagnostics, ActDiagnostics);
    }
}

std::wstring DiagnosticsView::copyText(const Report& r, const connection::Snapshot& c,
                                       bool stale, const std::vector<DiagnosticEvent>& events) {
    std::wstring text = std::wstring(L"Vinyl Diagnostics\r\n") + scanSummary(r, stale).title + L"\r\n";
    const auto append = [&](const wchar_t* title, const Lines& lines) {
        text += std::wstring(L"\r\n") + title + L"\r\n";
        for (const auto& [name, value] : lines) text += name + L" — " + value + L"\r\n";
    };
    append(L"Компьютер", computerLines(r));
    append(L"Сеть", networkLines(r));
    append(L"VPN", vpnLines(r, c, stale));
    if (!r.checks.empty()) append(L"Проверка при запуске диагностики", issueLines(r.checks));
    if (!c.checks.empty()) append(L"Последняя проверка перед подключением", issueLines(c.checks));
    if (!events.empty()) {
        Lines history;
        for (const auto& event : events) history.emplace_back(event.time, event.text);
        append(L"События сеанса", history);
    }
    return text;
}
