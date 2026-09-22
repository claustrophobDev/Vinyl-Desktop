#pragma once
#include <d2d1.h>

// Vinyl 2 — графит, матовое стекло и фирменный фиолетовый из иконки.
namespace theme {

inline D2D1_COLOR_F rgb(UINT32 hex, float a = 1.0f) {
    return D2D1::ColorF(hex, a);
}

// Нейтральные поверхности отделяются яркостью, акцент остаётся у важных действий.
const D2D1_COLOR_F background   = D2D1::ColorF(0x0B0A10);
const D2D1_COLOR_F backgroundDeep = D2D1::ColorF(0x07060C);
const D2D1_COLOR_F sidebar      = D2D1::ColorF(0x0E0C15);

const D2D1_COLOR_F surface      = D2D1::ColorF(0x16131F);
const D2D1_COLOR_F surfaceTop   = D2D1::ColorF(0x1D1929);
const D2D1_COLOR_F surfaceHigh  = D2D1::ColorF(0x292236);
const D2D1_COLOR_F surfaceHover = D2D1::ColorF(0x332A43);

const D2D1_COLOR_F accent       = D2D1::ColorF(0xA17CFF);
const D2D1_COLOR_F accentBright = D2D1::ColorF(0xD9C8FF);
const D2D1_COLOR_F accentDeep   = D2D1::ColorF(0x602AE0);
// Насыщенная заливка и светлый текст сохраняют контраст кнопок.
const D2D1_COLOR_F primary     = D2D1::ColorF(0x7C3AFF);
const D2D1_COLOR_F onPrimary   = D2D1::ColorF(0xFFFFFF);
// Отражения на виниле и второстепенные показатели.
const D2D1_COLOR_F accentWarm   = D2D1::ColorF(0xBF94FF);
const D2D1_COLOR_F accentCool   = D2D1::ColorF(0x8E70FF);

const D2D1_COLOR_F text         = D2D1::ColorF(0xF5F2FC);
const D2D1_COLOR_F textSecond   = D2D1::ColorF(0xBDB5D0);
const D2D1_COLOR_F textMuted    = D2D1::ColorF(0x91879F);
const D2D1_COLOR_F heroTop      = D2D1::ColorF(0x261D38);
const D2D1_COLOR_F heroBottom   = D2D1::ColorF(0x13101D);
const D2D1_COLOR_F recordLabelTop = D2D1::ColorF(0x8B56E8);
const D2D1_COLOR_F recordLabelBottom = D2D1::ColorF(0x33195F);

const D2D1_COLOR_F success      = D2D1::ColorF(0x34D99C);
const D2D1_COLOR_F warning      = D2D1::ColorF(0xFFB340);
const D2D1_COLOR_F danger       = D2D1::ColorF(0xFF5C7A);

// полупрозрачные, как Stroke/AccentSoft на телефоне
inline D2D1_COLOR_F stroke()       { return D2D1::ColorF(0xFFFFFF, 0.07f); }
inline D2D1_COLOR_F strokeStrong() { return D2D1::ColorF(0xFFFFFF, 0.15f); }
inline D2D1_COLOR_F accentSoft()   { return D2D1::ColorF(accent.r, accent.g, accent.b, 0.10f); }
inline D2D1_COLOR_F hover()        { return D2D1::ColorF(0xFFFFFF, 0.045f); }

// Блик по верхнему краю и тень под низом. Вдвоем они и дают ощущение, что карточка
// лежит над фоном, а не нарисована на нем.
inline D2D1_COLOR_F sheen()        { return D2D1::ColorF(0xFFFFFF, 0.11f); }
inline D2D1_COLOR_F sheenFade()    { return D2D1::ColorF(0xFFFFFF, 0.f); }
inline D2D1_COLOR_F shadow()       { return D2D1::ColorF(0x000000, 0.55f); }

} // namespace theme
