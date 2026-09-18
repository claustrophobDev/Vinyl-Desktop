#include "ui/Widgets.h"

#include "core/Flags.h"
#include "net/Ping.h"
#include "ui/FlagPainter.h"
#include "ui/Theme.h"

#include <algorithm>

void Ui::zone(D2D1_RECT_F r, int id) {
    if (id < 0) return;
    D2D1_RECT_F shifted = D2D1::RectF(r.left, r.top + offsetY, r.right, r.bottom + offsetY);
    if (p) {
        D2D1_RECT_F clip = p->clipBounds();
        shifted = D2D1::RectF(std::max(shifted.left, clip.left), std::max(shifted.top, clip.top),
                              std::min(shifted.right, clip.right), std::min(shifted.bottom, clip.bottom));
    }
    if (shifted.right <= shifted.left || shifted.bottom <= shifted.top) return;
    zones.push_back({ shifted, id });
}

int Ui::hitTest(float x, float y) const {
    for (size_t i = zones.size(); i > 0; i--) {
        const Zone& z = zones[i - 1];
        if (x >= z.rect.left && x < z.rect.right && y >= z.rect.top && y < z.rect.bottom) {
            return z.id;
        }
    }
    return -1;
}

namespace w {

D2D1_COLOR_F alpha(const D2D1_COLOR_F& color, float a) {
    return D2D1::ColorF(color.r, color.g, color.b, a);
}

D2D1_RECT_F inset(D2D1_RECT_F r, float dx, float dy) {
    return D2D1::RectF(r.left + dx, r.top + dy, r.right - dx, r.bottom - dy);
}

D2D1_COLOR_F mix(const D2D1_COLOR_F& a, const D2D1_COLOR_F& b, float t) {
    t = std::clamp(t, 0.f, 1.f);
    return D2D1::ColorF(a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t,
                        a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t);
}

// Общая заготовка всех поверхностей: тень снизу, заливка с уходом в темное к низу
// и светлая рамка, которая ярче всего сверху. Без нее карточки выглядели наклейками.
void surface(Painter& p, D2D1_RECT_F r, float radius, const D2D1_COLOR_F& top, const D2D1_COLOR_F& bottom,
             const D2D1_COLOR_F& edge, float shadowSpread, float shadowAlpha) {
    if (shadowSpread > 0.f) p.shadow(r, radius, shadowSpread, shadowAlpha, p.dp(3.f));
    p.roundGradient(r, radius, top, bottom, Grad::Vertical);
    p.roundBorderGradient(r, radius, edge, alpha(edge, edge.a * 0.22f), 1.f, Grad::Vertical);
}

void card(Ui& ui, D2D1_RECT_F r) {
    Painter& p = *ui.p;
    const float radius = p.dp(kCardRadius);
    surface(p, r, radius, theme::surfaceTop, theme::surface, theme::sheen(), p.dp(16.f), 0.40f);
}

void cardButton(Ui& ui, D2D1_RECT_F r, int id, bool selected) {
    Painter& p = *ui.p;
    const float radius = p.dp(kRowRadius);
    const bool hot = ui.isHot(id);
    const bool down = ui.isPressed(id);
    const D2D1_RECT_F clickable = r;
    // Под мышкой строка приподнимается на пиксель, а нажатая уходит вглубь. Зона клика
    // при этом не двигается, иначе у края строки подсветка начинала моргать.
    if (down) r = inset(r, p.dp(1.f), p.dp(1.f));
    else if (hot) r = D2D1::RectF(r.left, r.top - p.dp(1.f), r.right, r.bottom - p.dp(1.f));

    if (selected) {
        p.shadow(r, radius, p.dp(18.f), 0.34f, p.dp(4.f));
        p.roundGradient(r, radius, alpha(theme::accent, hot ? 0.26f : 0.20f),
                        alpha(theme::accentDeep, 0.10f), Grad::Vertical);
        p.roundBorderGradient(r, radius, alpha(theme::accentBright, 0.55f),
                              alpha(theme::accent, 0.18f), 1.f, Grad::Vertical);
        // засечка слева: сразу видно какая строка выбрана, даже если смотреть краем глаза
        const float barTop = r.top + p.dp(14.f);
        const float barBottom = r.bottom - p.dp(14.f);
        p.roundGradient(D2D1::RectF(r.left + p.dp(1.f), barTop, r.left + p.dp(4.f), barBottom),
                        p.dp(2.f), theme::accentBright, theme::accent, Grad::Vertical);
    } else {
        D2D1_COLOR_F top = hot ? theme::surfaceHover : theme::surfaceTop;
        D2D1_COLOR_F bottom = hot ? theme::surfaceHigh : theme::surface;
        surface(p, r, radius, top, bottom,
                hot ? theme::strokeStrong() : theme::sheen(),
                hot ? p.dp(20.f) : p.dp(12.f), hot ? 0.45f : 0.30f);
    }
    ui.zone(clickable, id);
}

void screenHeader(Ui& ui, D2D1_RECT_F r, const std::wstring& title, const std::wstring& subtitle) {
    Painter& p = *ui.p;
    // короткая цветная черта слева: заголовок перестает висеть в пустоте
    const float barH = p.dp(subtitle.empty() ? 26.f : 34.f);
    const float cy = (r.top + r.bottom) / 2.f;
    p.roundGradient(D2D1::RectF(r.left, cy - barH / 2.f, r.left + p.dp(3.f), cy + barH / 2.f),
                    p.dp(1.5f), theme::accentBright, theme::accentDeep, Grad::Vertical);
    const float left = r.left + p.dp(16.f);

    if (subtitle.empty()) {
        p.text(title, Font::Headline, D2D1::RectF(left, r.top, r.right, r.bottom),
               theme::text, Align::Left, VAlign::Middle);
        return;
    }
    float half = (r.bottom - r.top) / 2.f;
    p.text(title, Font::Headline,
           D2D1::RectF(left, r.top, r.right, r.top + half + p.dp(5.f)),
           theme::text, Align::Left, VAlign::Bottom);
    p.text(subtitle, Font::BodyMedium,
           D2D1::RectF(left, r.top + half + p.dp(6.f), r.right, r.bottom),
           theme::textMuted, Align::Left, VAlign::Top);
}

void sectionLabel(Ui& ui, D2D1_RECT_F r, const std::wstring& text) {
    Painter& p = *ui.p;
    // разрядку делает сам шрифт, руками пробелы между буквами больше не вставляем
    std::wstring upper = text;
    CharUpperBuffW(upper.data(), (DWORD)upper.size());

    const float cy = (r.top + r.bottom) / 2.f;
    p.round(D2D1::RectF(r.left, cy - p.dp(1.5f), r.left + p.dp(12.f), cy + p.dp(1.5f)),
            p.dp(1.5f), alpha(theme::accent, 0.55f));
    p.text(upper, Font::LabelSmall,
           D2D1::RectF(r.left + p.dp(20.f), r.top, r.right, r.bottom),
           theme::textMuted, Align::Left, VAlign::Middle);
}

bool circleButton(Ui& ui, D2D1_POINT_2F center, float radius, const wchar_t* icon, int id,
                  const D2D1_COLOR_F& tint, const D2D1_COLOR_F& background) {
    Painter& p = *ui.p;
    const bool hot = ui.isHot(id);
    const bool down = ui.isPressed(id);
    float rr = radius - (down ? p.dp(1.f) : 0.f);

    // яркая кнопка светится под мышкой, серая просто подсвечивается
    const bool bright = background.r + background.g + background.b > 1.2f;
    if (hot) p.glow(center, rr * 2.4f, bright ? background : theme::accent, bright ? 0.30f : 0.16f);

    D2D1_RECT_F box = D2D1::RectF(center.x - rr, center.y - rr, center.x + rr, center.y + rr);
    if (bright) {
        p.circleGradient(center, rr, mix(background, D2D1::ColorF(0xFFFFFF), hot ? 0.22f : 0.10f),
                         mix(background, theme::accentDeep, 0.45f));
        p.ring(center, rr - 0.5f, alpha(D2D1::ColorF(0xFFFFFF), hot ? 0.34f : 0.20f));
    } else {
        p.circleGradient(center, rr, hot ? theme::surfaceHover : theme::surfaceHigh,
                         hot ? theme::surfaceHigh : theme::surface);
        p.ring(center, rr - 0.5f, hot ? theme::strokeStrong() : theme::stroke());
    }
    p.text(icon, Font::Icon, box, hot && !bright ? theme::text : tint, Align::Center, VAlign::Middle);

    ui.zone(D2D1::RectF(center.x - radius, center.y - radius, center.x + radius, center.y + radius), id);
    return hot;
}

namespace {

void buttonContent(Painter& p, D2D1_RECT_F r, const std::wstring& text, const wchar_t* icon,
                   const D2D1_COLOR_F& color) {
    if (icon == nullptr) {
        p.text(text, Font::LabelLarge, r, color, Align::Center, VAlign::Middle);
        return;
    }
    // иконка и текст вместе по центру
    float iconWidth = p.dp(20.f);
    float gap = p.dp(10.f);
    float available = std::max(0.f, r.right - r.left - iconWidth - gap - p.dp(24.f));
    float textWidth = std::min(available, p.measure(text, Font::LabelLarge, available).width);
    float total = textWidth + iconWidth + gap;
    float left = (r.left + r.right) / 2.f - total / 2.f;

    p.text(icon, Font::Icon, D2D1::RectF(left, r.top, left + iconWidth, r.bottom), color, Align::Center, VAlign::Middle);
    p.text(text, Font::LabelLarge,
           D2D1::RectF(left + iconWidth + gap, r.top, r.right, r.bottom), color, Align::Left, VAlign::Middle);
}

} // namespace

void primaryButton(Ui& ui, D2D1_RECT_F r, const std::wstring& text, const wchar_t* icon, int id, bool enabled) {
    Painter& p = *ui.p;
    const float radius = p.dp(kButtonRadius);

    if (!enabled) {
        p.round(r, radius, theme::surfaceHigh);
        p.roundBorder(r, radius, theme::stroke());
        buttonContent(p, r, text, icon, theme::textMuted);
        return;
    }

    const bool hot = ui.isHot(id);
    const bool down = ui.isPressed(id);
    D2D1_RECT_F box = down ? inset(r, p.dp(1.f), p.dp(1.f)) : r;

    // Цветное свечение под кнопкой. Именно оно делает кнопку главной на экране,
    // а не просто самой яркой плашкой.
    p.glow(D2D1::Point2F((box.left + box.right) / 2.f, box.bottom - p.dp(4.f)),
           (box.right - box.left) * 0.62f, theme::accent, hot ? 0.34f : 0.18f);
    p.shadow(box, radius, p.dp(14.f), hot ? 0.40f : 0.30f, p.dp(4.f));

    D2D1_COLOR_F from = theme::accentCool;
    D2D1_COLOR_F to = theme::accentWarm;
    if (hot) {
        from = mix(theme::accentCool, D2D1::ColorF(0xFFFFFF), 0.14f);
        to = mix(theme::accentWarm, D2D1::ColorF(0xFFFFFF), 0.14f);
    }
    if (down) {
        from = theme::accentDeep;
        to = theme::accent;
    }
    p.roundGradient(box, radius, from, to, Grad::Diagonal);
    // блик по верхней кромке, как будто свет падает сверху
    p.roundBorderGradient(box, radius, alpha(D2D1::ColorF(0xFFFFFF), hot ? 0.45f : 0.30f),
                          alpha(D2D1::ColorF(0xFFFFFF), 0.04f), 1.2f, Grad::Vertical);
    buttonContent(p, box, text, icon, D2D1::ColorF(D2D1::ColorF::White));
    ui.zone(r, id);
}

void secondaryButton(Ui& ui, D2D1_RECT_F r, const std::wstring& text, const wchar_t* icon, int id) {
    Painter& p = *ui.p;
    const float radius = p.dp(kButtonRadius);
    const bool hot = ui.isHot(id);
    const bool down = ui.isPressed(id);
    D2D1_RECT_F box = down ? inset(r, p.dp(1.f), p.dp(1.f)) : r;

    if (hot) p.shadow(box, radius, p.dp(14.f), 0.34f, p.dp(3.f));
    if (down) {
        p.roundGradient(box, radius, alpha(theme::accent, 0.26f), alpha(theme::accent, 0.14f), Grad::Vertical);
    } else if (hot) {
        p.roundGradient(box, radius, alpha(theme::accent, 0.20f), alpha(theme::accentDeep, 0.08f), Grad::Vertical);
    } else {
        p.roundGradient(box, radius, theme::surfaceHigh, theme::surface, Grad::Vertical);
    }
    p.roundBorderGradient(box, radius,
                          hot ? alpha(theme::accentBright, 0.50f) : theme::sheen(),
                          hot ? alpha(theme::accent, 0.16f) : alpha(theme::sheen(), 0.02f), 1.f, Grad::Vertical);
    buttonContent(p, box, text, icon, hot ? theme::text : theme::textSecond);
    ui.zone(r, id);
}

void iconTile(Ui& ui, D2D1_RECT_F r, const wchar_t* icon, const D2D1_COLOR_F& tint) {
    Painter& p = *ui.p;
    const float radius = p.dp(13.f);
    p.roundGradient(r, radius, alpha(tint, 0.22f), alpha(tint, 0.07f), Grad::Vertical);
    p.roundBorderGradient(r, radius, alpha(tint, 0.34f), alpha(tint, 0.05f), 1.f, Grad::Vertical);
    p.text(icon, Font::Icon, r, tint, Align::Center, VAlign::Middle);
}

void flagAvatar(Ui& ui, D2D1_POINT_2F center, float radius, const std::string& flag, bool dimmed) {
    Painter& p = *ui.p;
    // пропорции примерно как у настоящего флага, 3 к 2
    float half = radius * 1.42f;
    D2D1_RECT_F box = D2D1::RectF(center.x - half, center.y - radius * 0.95f,
                                  center.x + half, center.y + radius * 0.95f);

    if (dimmed) {
        p.round(box, p.dp(5.f), theme::surfaceHigh);
        p.roundBorder(box, p.dp(5.f), theme::stroke());
        p.text(glyph::globe, Font::Icon, box, theme::textMuted, Align::Center, VAlign::Middle);
        return;
    }

    std::string code = Flags::codeOf(flag);
    if (!code.empty() && flags::draw(p, box, code)) {
        // тень под флагом и рамка сверху: иначе белые полосы сливаются с карточкой
        p.shadow(box, p.dp(3.f), p.dp(5.f), 0.45f, p.dp(2.f));
        flags::draw(p, box, code);
        p.roundBorderGradient(box, p.dp(3.f), alpha(D2D1::ColorF(0xFFFFFF), 0.38f),
                              alpha(D2D1::ColorF(0x000000), 0.28f), 1.f, Grad::Vertical);
        return;
    }

    // страну не угадали: код буквами, а если и его нет - глобус
    p.roundGradient(box, p.dp(5.f), theme::surfaceHover, theme::surfaceHigh, Grad::Vertical);
    p.roundBorder(box, p.dp(5.f), theme::stroke());
    std::wstring letters(code.begin(), code.end());
    if (letters.empty()) {
        p.text(glyph::globe, Font::Icon, box, theme::textMuted, Align::Center, VAlign::Middle);
    } else {
        p.text(letters, Font::LabelMedium, box, theme::textSecond, Align::Center, VAlign::Middle);
    }
}

namespace {

void pingLook(int ms, std::wstring& text, D2D1_COLOR_F& color) {
    if (ms == 0) {
        text = L"—";
        color = theme::textMuted;
    } else if (ms == ping::kUdp) {
        text = L"UDP";
        color = theme::textMuted;
    } else if (ms < 0) {
        text = L"нет ответа";
        color = theme::danger;
    } else if (ms < 150) {
        text = std::to_wstring(ms) + L" мс";
        color = theme::success;
    } else if (ms < 400) {
        text = std::to_wstring(ms) + L" мс";
        color = theme::warning;
    } else {
        text = std::to_wstring(ms) + L" мс";
        color = theme::danger;
    }
}

// точка слева от числа, по ней качество связи видно раньше чем прочитаешь цифры
const float kPingDot = 5.f;

} // namespace

float pingWidth(Painter& p, int ms) {
    std::wstring text;
    D2D1_COLOR_F color;
    pingLook(ms, text, color);
    return p.measure(text, Font::LabelMedium, 400.f).width + p.dp(24.f + kPingDot * 2.f);
}

void pingBadge(Ui& ui, D2D1_POINT_2F rightCenter, int ms) {
    Painter& p = *ui.p;
    std::wstring text;
    D2D1_COLOR_F color;
    pingLook(ms, text, color);

    const float width = pingWidth(p, ms);
    const float height = p.dp(26.f);
    D2D1_RECT_F r = D2D1::RectF(rightCenter.x - width, rightCenter.y - height / 2,
                                rightCenter.x, rightCenter.y + height / 2);
    p.roundGradient(r, height / 2, alpha(color, 0.18f), alpha(color, 0.07f), Grad::Vertical);
    p.roundBorder(r, height / 2, alpha(color, 0.22f));

    const float dot = p.dp(kPingDot) / 2.f;
    D2D1_POINT_2F dotAt = D2D1::Point2F(r.left + p.dp(10.f), rightCenter.y);
    if (ms > 0 && ms != ping::kUdp) p.glow(dotAt, dot * 4.f, color, 0.55f);
    p.circle(dotAt, dot, color);
    p.text(text, Font::LabelMedium,
           D2D1::RectF(r.left + p.dp(10.f) + dot + p.dp(6.f), r.top, r.right - p.dp(9.f), r.bottom),
           color, Align::Center, VAlign::Middle);
}

float chipWidth(Painter& p, const std::wstring& text) {
    return p.measure(text, Font::LabelMedium, 400.f).width + p.dp(16.f);
}

void chip(Ui& ui, D2D1_POINT_2F leftCenter, const std::wstring& text, const D2D1_COLOR_F& color) {
    Painter& p = *ui.p;
    float width = chipWidth(p, text);
    float height = p.dp(21.f);
    D2D1_RECT_F r = D2D1::RectF(leftCenter.x, leftCenter.y - height / 2,
                                leftCenter.x + width, leftCenter.y + height / 2);
    p.roundGradient(r, p.dp(7.f), alpha(color, 0.20f), alpha(color, 0.09f), Grad::Vertical);
    p.roundBorder(r, p.dp(7.f), alpha(color, 0.20f));
    p.text(text, Font::LabelMedium, r, color, Align::Center, VAlign::Middle);
}

void toggle(Ui& ui, D2D1_POINT_2F rightCenter, bool on, int id) {
    Painter& p = *ui.p;
    const float width = p.dp(48.f);
    const float height = p.dp(28.f);
    D2D1_RECT_F r = D2D1::RectF(rightCenter.x - width, rightCenter.y - height / 2,
                                rightCenter.x, rightCenter.y + height / 2);
    const bool hot = ui.isHot(id);
    const float radius = height / 2;

    if (on) {
        p.glow(rightCenter, width * 0.85f, theme::accent, hot ? 0.34f : 0.20f);
        p.roundGradient(r, radius, theme::accentCool, theme::accentWarm, Grad::Horizontal);
        p.roundBorderGradient(r, radius, alpha(D2D1::ColorF(0xFFFFFF), 0.38f),
                              alpha(D2D1::ColorF(0xFFFFFF), 0.06f), 1.f, Grad::Vertical);
    } else {
        p.roundGradient(r, radius, theme::backgroundDeep, theme::surface, Grad::Vertical);
        p.roundBorder(r, radius, hot ? theme::strokeStrong() : theme::stroke());
    }

    const float knob = radius - p.dp(4.f);
    const float x = on ? (r.right - p.dp(4.f) - knob) : (r.left + p.dp(4.f) + knob);
    D2D1_POINT_2F at = D2D1::Point2F(x, rightCenter.y);
    p.shadow(D2D1::RectF(at.x - knob, at.y - knob, at.x + knob, at.y + knob), knob, p.dp(5.f), 0.45f, p.dp(1.5f));
    p.circleGradient(at, knob, D2D1::ColorF(0xFFFFFF), on ? D2D1::ColorF(0xE6DEFF) : D2D1::ColorF(0xB8B2CC));

    ui.zone(r, id);
}

void checkCircle(Ui& ui, D2D1_POINT_2F center, bool checked) {
    Painter& p = *ui.p;
    const float radius = p.dp(12.f);
    if (checked) {
        p.glow(center, radius * 2.6f, theme::accent, 0.26f);
        p.circleGradient(center, radius, theme::accentCool, theme::accentWarm);
        p.ring(center, radius - 0.5f, alpha(D2D1::ColorF(0xFFFFFF), 0.30f));
        p.text(glyph::check, Font::Icon,
               D2D1::RectF(center.x - radius, center.y - radius, center.x + radius, center.y + radius),
               D2D1::ColorF(D2D1::ColorF::White), Align::Center, VAlign::Middle);
    } else {
        p.ring(center, radius - 0.75f, theme::strokeStrong(), 1.5f);
    }
}

void divider(Ui& ui, D2D1_RECT_F r) {
    Painter& p = *ui.p;
    // линия гаснет к правому краю: ровная черта от края до края смотрится грубо
    p.roundGradient(D2D1::RectF(r.left, r.top, r.right, r.top + 1.f), 0.f,
                    theme::stroke(), alpha(theme::stroke(), 0.f), Grad::Horizontal);
}

void segmented(Ui& ui, D2D1_RECT_F r, const std::vector<std::wstring>& options, int selected, int baseId) {
    Painter& p = *ui.p;
    if (options.empty()) return;

    const float radius = p.dp(16.f);
    p.roundGradient(r, radius, theme::backgroundDeep, theme::background, Grad::Vertical);
    p.roundBorder(r, radius, theme::stroke());

    D2D1_RECT_F inner = inset(r, p.dp(4.f), p.dp(4.f));
    const float itemWidth = (inner.right - inner.left) / options.size();

    // подложка под выбранным
    if (selected >= 0 && selected < (int)options.size()) {
        D2D1_RECT_F slider = D2D1::RectF(inner.left + itemWidth * selected, inner.top,
                                         inner.left + itemWidth * (selected + 1), inner.bottom);
        const float sliderRadius = p.dp(12.f);
        p.shadow(slider, sliderRadius, p.dp(10.f), 0.40f, p.dp(2.f));
        p.roundGradient(slider, sliderRadius, alpha(theme::accent, 0.34f),
                        alpha(theme::accentDeep, 0.16f), Grad::Vertical);
        p.roundBorderGradient(slider, sliderRadius, alpha(theme::accentBright, 0.55f),
                              alpha(theme::accent, 0.14f), 1.f, Grad::Vertical);
    }

    for (size_t i = 0; i < options.size(); i++) {
        D2D1_RECT_F item = D2D1::RectF(inner.left + itemWidth * i, inner.top,
                                       inner.left + itemWidth * (i + 1), inner.bottom);
        int id = baseId + (int)i;
        bool active = (int)i == selected;
        D2D1_COLOR_F color = active ? theme::text : (ui.isHot(id) ? theme::textSecond : theme::textMuted);
        p.text(options[i], Font::LabelLarge, item, color, Align::Center, VAlign::Middle);
        ui.zone(item, id);
    }
}

namespace {

// ширина куска строки, ею же считаем и позицию каретки
float widthOf(Painter& p, const std::wstring& value, size_t count) {
    if (count == 0 || value.empty()) return 0.f;
    return p.measure(value.substr(0, std::min(count, value.size())), Font::BodyLarge, 100000.f).width;
}

} // namespace

size_t caretAt(Painter& p, D2D1_RECT_F r, const std::wstring& value, float scrollX, float x) {
    const float left = r.left + p.dp(16.f) - scrollX;
    // идем по символам и берем тот, к чьей середине ткнули ближе
    for (size_t i = 0; i < value.size(); i++) {
        const float a = left + widthOf(p, value, i);
        const float b = left + widthOf(p, value, i + 1);
        if (x < (a + b) / 2.f) return i;
    }
    return value.size();
}

void field(Ui& ui, D2D1_RECT_F r, const std::wstring& placeholder, const std::wstring& value,
           int id, const FieldEdit* edit) {
    Painter& p = *ui.p;
    const float radius = p.dp(15.f);
    const bool focused = edit != nullptr;
    const bool hot = ui.isHot(id);

    // Поле утоплено: сверху темнее, снизу светлее. Обратный градиент относительно
    // карточек, поэтому читается именно как углубление.
    if (focused) p.glow(D2D1::Point2F((r.left + r.right) / 2.f, (r.top + r.bottom) / 2.f),
                        (r.right - r.left) * 0.55f, theme::accent, 0.12f);
    p.roundGradient(r, radius, theme::backgroundDeep, D2D1::ColorF(0x100E1C), Grad::Vertical);
    p.roundBorderGradient(r, radius,
                          focused ? alpha(theme::accent, 0.75f) : (hot ? theme::strokeStrong() : theme::stroke()),
                          focused ? alpha(theme::accentDeep, 0.35f) : alpha(theme::stroke(), 0.04f),
                          focused ? 1.4f : 1.f, Grad::Vertical);
    ui.zone(r, id);

    const float padding = p.dp(16.f);
    D2D1_RECT_F inner = D2D1::RectF(r.left + padding, r.top, r.right - p.dp(12.f), r.bottom);
    if (inner.right <= inner.left) return;

    if (value.empty() && !focused) {
        if (!placeholder.empty()) {
            p.text(placeholder, Font::BodyLarge, inner, theme::textMuted, Align::Left, VAlign::Middle);
        }
        return;
    }

    // длинную строку сдвигаем, чтобы каретка оставалась на виду
    const float shift = focused ? edit->scrollX : 0.f;
    p.pushClip(D2D1::RectF(inner.left, r.top + 1.f, inner.right, r.bottom - 1.f));

    if (focused && edit->selTo > edit->selFrom) {
        const float from = inner.left - shift + widthOf(p, value, edit->selFrom);
        const float to = inner.left - shift + widthOf(p, value, edit->selTo);
        p.round(D2D1::RectF(from, r.top + p.dp(9.f), to, r.bottom - p.dp(9.f)),
                p.dp(4.f), alpha(theme::accent, 0.35f));
    }

    if (value.empty()) {
        if (!placeholder.empty()) {
            p.text(placeholder, Font::BodyLarge, inner, theme::textMuted, Align::Left, VAlign::Middle);
        }
    } else {
        p.text(value, Font::BodyLarge,
               D2D1::RectF(inner.left - shift, r.top, inner.left - shift + 100000.f, r.bottom),
               theme::text, Align::Left, VAlign::Middle);
    }

    if (focused && edit->caretOn) {
        const float x = inner.left - shift + widthOf(p, value, edit->caret);
        D2D1_RECT_F caret = D2D1::RectF(x, r.top + p.dp(11.f), x + p.dp(2.f), r.bottom - p.dp(11.f));
        p.round(caret, p.dp(1.f), theme::accentBright);
    }
    p.popClip();
}

void scrollbar(Ui& ui, D2D1_RECT_F area, float contentHeight, float scroll) {
    Painter& p = *ui.p;
    const float viewHeight = area.bottom - area.top;
    if (viewHeight <= 0.f || contentHeight <= viewHeight + 1.f) return;

    const float trackWidth = p.dp(5.f);
    const float x = area.right - trackWidth - p.dp(1.f);
    // бледная дорожка на весь ход: сразу понятно, сколько списка осталось
    p.round(D2D1::RectF(x, area.top + p.dp(4.f), x + trackWidth, area.bottom - p.dp(4.f)),
            trackWidth / 2, D2D1::ColorF(0xFFFFFF, 0.04f));

    float thumbHeight = viewHeight * (viewHeight / contentHeight);
    if (thumbHeight < p.dp(44.f)) thumbHeight = p.dp(44.f);
    thumbHeight = std::min(thumbHeight, viewHeight - p.dp(8.f));

    const float maxScroll = contentHeight - viewHeight;
    float part = maxScroll > 0 ? (scroll / maxScroll) : 0.f;
    part = std::clamp(part, 0.f, 1.f);
    const float y = area.top + p.dp(4.f) + (viewHeight - p.dp(8.f) - thumbHeight) * part;

    D2D1_RECT_F thumb = D2D1::RectF(x, y, x + trackWidth, y + thumbHeight);
    p.roundGradient(thumb, trackWidth / 2, alpha(theme::accentBright, 0.55f),
                    alpha(theme::accent, 0.30f), Grad::Vertical);
}

} // namespace w
