#pragma once

#include "ui/Atmosphere.h"

namespace sakura {

class Scene final : public atmosphere::Scene {
public:
    void update(float dt, D2D1_SIZE_F size, float scale, float pointerX, bool motion) override;
    void drawBack(Painter& p, D2D1_SIZE_F size, const D2D1_COLOR_F& state, float glow, bool live) const override;
    void drawFront(Painter& p, D2D1_SIZE_F size, bool live) const override;
    void drawTitle(Painter& p, float left, float right, float top, float scale) const override;
    float time() const override { return time_; }

private:
    float time_ = 0.f;
    float breeze_ = 0.f;
    mutable std::vector<SpriteDraw> sprites_;
};

void garden(Painter& p, D2D1_RECT_F bounds, float opacity, float anchor = 1.f);
void label(Painter& p, D2D1_POINT_2F center, float radius, float angle);
void blossom(Painter& p, D2D1_POINT_2F center, float radius, D2D1_COLOR_F color);
void previewBack(Painter& p, D2D1_RECT_F bounds);
void previewFront(Painter& p, D2D1_RECT_F bounds, float time);

} // namespace sakura
