#include "ui/Sakura.h"

#include <algorithm>
#include <cmath>

#include "sakura_art.h"

namespace sakura {
namespace {

using D2D1::Point2F;
using D2D1::RectF;
using theme::rgb;

float fraction(float value) { return value - std::floor(value); }

D2D1_RECT_F photoBounds(D2D1_RECT_F bounds, float anchor) {
    constexpr float aspect = 3.f;
    const float width = bounds.right - bounds.left;
    const float height = bounds.bottom - bounds.top;
    const float photoWidth = std::max(width, height * aspect);
    const float photoHeight = photoWidth / aspect;
    const float left = bounds.left - (photoWidth - width) * anchor;
    const float top = bounds.top - (photoHeight - height) * .59f;
    return RectF(left, top, left + photoWidth, top + photoHeight);
}

void petals(std::vector<SpriteDraw>& out, D2D1_RECT_F bounds, float time, float breeze, float scale,
            int count, bool foreground) {
    const float w = bounds.right - bounds.left;
    const float h = bounds.bottom - bounds.top;
    const float margin = 18.f * scale;
    out.clear();
    out.reserve(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i) {
        const uint32_t seed = uint32_t(i) * 17u + (foreground ? 921u : 133u);
        const float depth = atmosphere::hash(seed);
        const float phase = atmosphere::hash(seed + 1) * 6.283185f;
        const float y = fraction(atmosphere::hash(seed + 2) + time * (.033f + .043f * depth));
        const float x = fraction(atmosphere::hash(seed + 3) - time * (.014f + .012f * depth));
        const float gust = std::sin(time * (1.02f + depth * .37f) + phase);
        const float flutter = std::cos(time * (2.2f + .9f * depth) + phase);
        const float spread = foreground ? .46f : .84f;
        const float px = bounds.right - spread * (w + margin * 2.f) * (1.f - x) + margin +
                         (gust * (8.f + 12.f * depth) + breeze * 13.f) * scale;
        const float py = bounds.top - margin + y * (h + margin * 2.f);
        const float size = (foreground ? 9.f + 8.f * depth : 4.f + 8.f * depth) * scale;
        const float fade = std::min({1.f, y * 14.f, (1.f - y) * 14.f, x * 18.f, (1.f - x) * 18.f});
        const float opacity = fade * (foreground ? .44f + depth * .17f : .27f + depth * .30f);
        out.push_back({Point2F(px, py), size * (.24f + .76f * std::abs(flutter)), size,
                       phase * 57.2958f + gust * 55.f, rgb(0xFFFFFF, opacity)});
    }
}

} // namespace

void garden(Painter& p, D2D1_RECT_F bounds, float opacity, float anchor) {
    p.pushClip(bounds);
    p.artwork(IDR_SAKURA_NIGHT, photoBounds(bounds, anchor), opacity);
    p.popClip();
}

void blossom(Painter& p, D2D1_POINT_2F center, float radius, D2D1_COLOR_F color) {
    for (int i = 0; i < 5; ++i) {
        const float a = float(i) * 1.256637f - 1.570796f;
        const auto tip = Point2F(center.x + std::cos(a) * radius * .61f, center.y + std::sin(a) * radius * .61f);
        p.circle(tip, radius * .35f, color);
    }
    p.circle(center, radius * .18f, rgb(0xEDB479, color.a));
}

void label(Painter& p, D2D1_POINT_2F center, float radius, float angle) {
    p.pushTransform(D2D1::Matrix3x2F::Rotation(angle, center));
    const auto bounds = RectF(center.x - radius, center.y - radius, center.x + radius, center.y + radius);
    if (!p.artwork(IDR_SAKURA_LABEL, bounds)) {
        p.circleGradient(center, radius, rgb(0x8B3D64), rgb(0x35112C));
        p.ring(center, radius * .91f, rgb(0xD49B61), radius * .022f);
        blossom(p, Point2F(center.x - radius * .38f, center.y - radius * .29f), radius * .33f, rgb(0xFFC7D9));
        blossom(p, Point2F(center.x + radius * .41f, center.y + radius * .14f), radius * .24f, rgb(0xF1A3C1));
    }
    p.popTransform();
}

void Scene::update(float dt, D2D1_SIZE_F, float, float pointerX, bool motion) {
    if (!motion) return;
    time_ += dt;
    breeze_ += (pointerX - breeze_) * std::min(1.f, dt * 2.3f);
}

void Scene::drawBack(Painter& p, D2D1_SIZE_F size, const D2D1_COLOR_F&, float, bool live) const {
    const auto bounds = RectF(0.f, 0.f, size.width, size.height);
    const auto photo = photoBounds(bounds, .96f);
    p.pushClip(bounds);
    p.artwork(IDR_SAKURA_NIGHT, photo);
    if (live) {
        // Координаты воды и фонаря заданы на иллюстрации, поэтому при обрезке блики едут вместе с ними.
        const float w = photo.right - photo.left;
        const float h = photo.bottom - photo.top;
        const float lightX = photo.left + w * .893f;
        const float lightY = photo.top + h * .64f;
        p.glow(Point2F(lightX, lightY), h * .093f, rgb(0xFFBE83), .14f + .04f * std::sin(time_ * 1.7f));
        sprites_.clear();
        for (int i = 0; i < 13; ++i) {
            const float phase = float(i) * 2.39996f;
            const float ripple = std::sin(time_ * 1.85f + phase);
            const bool gate = i < 7;
            const float x = photo.left + w * (gate ? .771f : .889f);
            const float y = photo.top + h * (.792f + .015f * float(i % 7) + .002f * ripple);
            sprites_.push_back({Point2F(x + h * .027f * std::sin(phase) + h * .012f * ripple, y),
                                h * (.032f + .019f * ripple), std::max(1.f, h * .006f),
                                0.f, rgb(0xFFD39E, .20f + .13f * ripple)});
        }
        p.sprites(Sprite::Glow, sprites_);
        petals(sprites_, bounds, time_, breeze_, p.dp(1.f), 27, false);
        p.sprites(Sprite::Petal, sprites_);
    }
    p.popClip();
    p.roundGradient(bounds, 0.f, rgb(0x130D1E, .88f), rgb(0x130D1E, .11f), Grad::Horizontal);
    p.roundGradient(RectF(0.f, 0.f, size.width, size.height * .23f), 0.f,
                    rgb(0x100A18, .51f), rgb(0x100A18, 0.f), Grad::Vertical);
    p.roundGradient(RectF(0.f, size.height * .65f, size.width, size.height), 0.f,
                    rgb(0x140D1F, 0.f), rgb(0x140D1F, .60f), Grad::Vertical);
}

void Scene::drawFront(Painter& p, D2D1_SIZE_F size, bool live) const {
    if (!live) return;
    const auto bounds = RectF(0.f, p.dp(40.f), size.width, size.height);
    petals(sprites_, bounds, time_ + 2.f, breeze_, p.dp(1.f), 9, true);
    p.pushClip(bounds);
    p.sprites(Sprite::Petal, sprites_);
    p.popClip();
}

void Scene::drawTitle(Painter& p, float left, float right, float top, float scale) const {
    if (right - left < 44.f * scale) return;
    const float x = (left + right) * .5f;
    const float y = top + 16.f * scale;
    const auto twig = rgb(0xC9956C, .65f);
    p.line(Point2F(x - 18.f * scale, y + 7.f * scale), Point2F(x + 17.f * scale, y - 5.f * scale), twig, scale);
    p.line(Point2F(x + 2.f * scale, y), Point2F(x + 9.f * scale, y + 6.f * scale), twig, scale);
    blossom(p, Point2F(x - 4.f * scale, y - 1.f * scale), 5.6f * scale, rgb(0xF4ACCA, .91f));
    blossom(p, Point2F(x + 16.f * scale, y - 6.f * scale), 3.6f * scale, rgb(0xF4ACCA, .79f));
    p.circle(Point2F(x + 10.f * scale, y + 6.f * scale), 1.8f * scale, rgb(0xE681AA, .82f));
}

void previewBack(Painter& p, D2D1_RECT_F bounds) {
    garden(p, bounds, .88f);
    p.roundGradient(bounds, 0.f, rgb(0x1A1128, .57f), rgb(0x1A1128, .14f), Grad::Horizontal);
}

void previewFront(Painter& p, D2D1_RECT_F bounds, float time) {
    if (time <= 0.f) return;
    std::vector<SpriteDraw> sprites;
    petals(sprites, bounds, time, 0.f, (bounds.bottom - bounds.top) / 230.f, 6, false);
    p.sprites(Sprite::Petal, sprites);
}

} // namespace sakura
