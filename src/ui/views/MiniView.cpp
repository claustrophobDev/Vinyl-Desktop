#include "ui/views/MiniView.h"

#include <algorithm>

#include "ui/Actions.h"
#include "ui/Sakura.h"
#include "ui/Theme.h"

void drawMini(Ui& ui, D2D1_RECT_F area, const MiniStatus& status) {
    auto& p = *ui.p;
    const float pad = p.dp(16.f);
    const float cardHeight = std::min(p.dp(123.f), area.bottom - area.top - p.dp(48.f));
    const auto card = D2D1::RectF(area.left, area.top, area.right, area.top + cardHeight);
    p.round(card, p.dp(12.f), theme::heroTop);
    p.roundBorder(card, p.dp(12.f), theme::stroke());
    const bool sakuraTheme = theme::active().atmosphere == theme::Atmosphere::Sakura;
    if (sakuraTheme) {
        const auto inset = w::inset(card, p.dp(1.f), p.dp(1.f));
        p.pushOpacity(1.f, inset, p.dp(11.f));
        sakura::garden(p, inset, .77f);
        p.roundGradient(inset, 0.f, w::alpha(theme::backgroundDeep, .24f), w::alpha(theme::backgroundDeep, .76f),
                        Grad::Horizontal);
        p.popOpacity();
    }

    const auto axle = D2D1::Point2F(card.left + p.dp(65.f), (card.top + card.bottom) * .5f);
    const float radius = std::min(p.dp(38.f), (cardHeight - pad) * .5f);

    const auto disc = D2D1::RectF(axle.x - radius, axle.y - radius, axle.x + radius, axle.y + radius);
    p.circleGradient(axle, radius, theme::surfaceTop, theme::vinyl);
    for (int i = 0; i < 6; ++i) {
        p.ring(axle, radius * (.53f + .077f * i), w::alpha(theme::text, .09f), p.dp(.8f));
    }
    p.arc(axle, radius * .88f, status.angle, 69.f, w::alpha(status.tint, .55f), p.dp(1.5f));
    if (sakuraTheme) {
        p.ring(axle, radius * .97f, w::alpha(theme::accentWarm, .64f), p.dp(1.f));
        sakura::label(p, axle, radius * .60f, status.angle);
        p.circle(axle, radius * .27f, theme::backgroundDeep);
    } else {
        p.circleGradient(axle, radius * .44f, w::mix(status.tint, theme::surface, .20f), theme::recordLabelBottom);
    }
    p.text(glyph::power, Font::Icon, disc, status.busy ? theme::textMuted : theme::text, Align::Center, VAlign::Middle);
    if (!status.busy) {
        p.ring(axle, radius, w::alpha(status.tint, ui.isHot(ActConnect) ? .85f : .36f), p.dp(1.2f));
        ui.zone(disc, ActConnect);
    }

    const float left = card.left + p.dp(122.f);
    const float right = card.right - pad;
    const float headline = card.top + p.dp(17.f);
    p.circle(D2D1::Point2F(left + p.dp(3.f), headline + p.dp(11.f)), p.dp(3.f), status.tint);
    p.text(status.status, Font::LabelMedium,
           D2D1::RectF(left + p.dp(14.f), headline, right, headline + p.dp(22.f)), status.tint,
           Align::Left, VAlign::Middle);
    const auto picker = D2D1::RectF(left - p.dp(6.f), headline + p.dp(27.f), right, card.bottom - pad);
    const float pingRoom = status.latency > 0 ? p.dp(64.f) : 0.f;
    p.round(picker, p.dp(11.f), w::alpha(theme::text, ui.isHot(ActMiniServer) ? .10f : .04f));
    p.text(status.server, Font::BodyLarge, D2D1::RectF(left + p.dp(2.f), picker.top,
           right - p.dp(23.f) - pingRoom, picker.bottom), theme::text, Align::Left, VAlign::Middle);
    if (status.latency > 0) {
        p.text(std::to_wstring(status.latency) + L" мс", Font::LabelMedium,
               D2D1::RectF(right - pingRoom - p.dp(21.f), picker.top, right - p.dp(21.f), picker.bottom),
               theme::textSecond, Align::Right, VAlign::Middle);
    }
    p.text(glyph::down, Font::Icon, D2D1::RectF(right - p.dp(18.f), picker.top, right, picker.bottom),
           theme::textMuted, Align::Center, VAlign::Middle);
    if (!status.busy) ui.zone(picker, ActMiniServer);

    const float buttonTop = card.bottom + p.dp(10.f);
    const float buttonHeight = p.dp(34.f);
    if (!status.canLaunch) {
        p.text(status.session, Font::LabelMedium, D2D1::RectF(area.left, buttonTop, area.right, buttonTop + buttonHeight),
               theme::textMuted, Align::Left, VAlign::Middle);
        return;
    }
    const std::wstring button = status.session.empty() ? L"Запуск с VPN" : L"Сеанс приложения";
    const float width = w::buttonWidth(p, button, glyph::play, buttonHeight);
    w::secondaryButton(ui, D2D1::RectF(area.left, buttonTop, area.left + width, buttonTop + buttonHeight),
                       button, glyph::play, ActRunOnce);
    p.text(status.session, Font::LabelMedium, D2D1::RectF(area.left + width + p.dp(10.f), buttonTop,
           area.right, buttonTop + buttonHeight), theme::textMuted, Align::Left, VAlign::Middle);
}
