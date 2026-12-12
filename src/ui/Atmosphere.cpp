#include "ui/Atmosphere.h"

#include "ui/Sakura.h"

namespace atmosphere {

float hash(uint32_t n) {
    n = (n << 13) ^ n;
    n = n * (n * n * 15731u + 789221u) + 1376312589u;
    return float(n & 0x7fffffffu) / float(0x7fffffff);
}

std::unique_ptr<Scene> make(theme::Atmosphere kind) {
    switch (kind) {
    case theme::Atmosphere::Sakura: return std::make_unique<sakura::Scene>();
    case theme::Atmosphere::None: break;
    }
    return nullptr;
}

void previewBack(Painter& p, D2D1_RECT_F r, const theme::Palette& palette) {
    switch (palette.atmosphere) {
    case theme::Atmosphere::Sakura: sakura::previewBack(p, r); break;
    case theme::Atmosphere::None: break;
    }
}

void previewFront(Painter& p, D2D1_RECT_F r, const theme::Palette& palette, float time) {
    switch (palette.atmosphere) {
    case theme::Atmosphere::Sakura: sakura::previewFront(p, r, time); break;
    case theme::Atmosphere::None: break;
    }
}

} // namespace atmosphere
