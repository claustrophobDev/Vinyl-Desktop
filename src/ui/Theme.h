#pragma once
#include <d2d1.h>

// темная палитра Vinyl
namespace theme {

inline D2D1_COLOR_F rgb(UINT32 hex, float a = 1.0f) {
    return D2D1::ColorF(hex, a);
}

// Фон почти черный с уходом в фиолетовый. Ступеней больше чем было: без них карточка
// на карточке сливались в одно пятно и окно выглядело плоским.
const D2D1_COLOR_F background   = D2D1::ColorF(0x08070F);
const D2D1_COLOR_F backgroundDeep = D2D1::ColorF(0x050409);
const D2D1_COLOR_F sidebar      = D2D1::ColorF(0x0A0912);

const D2D1_COLOR_F surface      = D2D1::ColorF(0x151327);
const D2D1_COLOR_F surfaceTop   = D2D1::ColorF(0x1C1932);   // верх карточки, к низу темнеет
const D2D1_COLOR_F surfaceHigh  = D2D1::ColorF(0x232038);
const D2D1_COLOR_F surfaceHover = D2D1::ColorF(0x2B2745);

const D2D1_COLOR_F accent       = D2D1::ColorF(0x8B6CFF);
const D2D1_COLOR_F accentBright = D2D1::ColorF(0xC3B2FF);
const D2D1_COLOR_F accentDeep   = D2D1::ColorF(0x5B3DF5);
// вторые концы градиентов: с одним фиолетовым кнопки выходят плоскими
const D2D1_COLOR_F accentWarm   = D2D1::ColorF(0xC96CFF);
const D2D1_COLOR_F accentCool   = D2D1::ColorF(0x5B7CFF);

const D2D1_COLOR_F text         = D2D1::ColorF(0xF7F5FF);
const D2D1_COLOR_F textSecond   = D2D1::ColorF(0xBEB8D6);
const D2D1_COLOR_F textMuted    = D2D1::ColorF(0x8B85A6);

const D2D1_COLOR_F success      = D2D1::ColorF(0x34D99C);
const D2D1_COLOR_F warning      = D2D1::ColorF(0xFFB340);
const D2D1_COLOR_F danger       = D2D1::ColorF(0xFF5C7A);

// полупрозрачные, как Stroke/AccentSoft на телефоне
inline D2D1_COLOR_F stroke()       { return D2D1::ColorF(0xFFFFFF, 0.07f); }
inline D2D1_COLOR_F strokeStrong() { return D2D1::ColorF(0xFFFFFF, 0.15f); }
inline D2D1_COLOR_F accentSoft()   { return D2D1::ColorF(0x8B6CFF, 0.15f); }
inline D2D1_COLOR_F hover()        { return D2D1::ColorF(0xFFFFFF, 0.045f); }

// Блик по верхнему краю и тень под низом. Вдвоем они и дают ощущение, что карточка
// лежит над фоном, а не нарисована на нем.
inline D2D1_COLOR_F sheen()        { return D2D1::ColorF(0xFFFFFF, 0.11f); }
inline D2D1_COLOR_F sheenFade()    { return D2D1::ColorF(0xFFFFFF, 0.f); }
inline D2D1_COLOR_F shadow()       { return D2D1::ColorF(0x000000, 0.55f); }

} // namespace theme
