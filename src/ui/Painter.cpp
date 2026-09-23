#include "ui/Painter.h"

#include <dwrite_1.h>
#include <wincodec.h>

#include "core/Text.h"

#include <cmath>
#include <algorithm>

namespace {

// На одиннадцатой винде есть вариативные Segoe и новые иконки, на десятой их нет.
// Спрашиваем у системы что стоит, и подставляем то что нашлось.
enum class Family { Display, Text, Icon, Emoji, Mono, Count };

struct FontSpec {
    Family family;
    float size;
    DWRITE_FONT_WEIGHT weight;
    float tracking;   // межбуквенный интервал: крупному тексту нужен минус, мелким подписям плюс
};

// размеры один в один с мобильной типографикой
const FontSpec kFonts[(int)Font::Count] = {
    { Family::Display, 42.f, DWRITE_FONT_WEIGHT_LIGHT,      -1.2f },   // Display
    { Family::Display, 28.f, DWRITE_FONT_WEIGHT_SEMI_BOLD,  -0.6f },   // Headline
    { Family::Display, 20.f, DWRITE_FONT_WEIGHT_SEMI_BOLD,  -0.3f },   // TitleLarge
    { Family::Text,    16.f, DWRITE_FONT_WEIGHT_SEMI_BOLD,  -0.1f },   // TitleMedium
    { Family::Text,    15.f, DWRITE_FONT_WEIGHT_NORMAL,      0.0f },   // BodyLarge
    { Family::Text,    13.f, DWRITE_FONT_WEIGHT_NORMAL,      0.0f },   // BodyMedium
    { Family::Text,    15.f, DWRITE_FONT_WEIGHT_SEMI_BOLD,   0.1f },   // LabelLarge
    { Family::Text,    12.f, DWRITE_FONT_WEIGHT_MEDIUM,      0.2f },   // LabelMedium
    { Family::Text,    11.f, DWRITE_FONT_WEIGHT_BOLD,        1.5f },   // LabelSmall
    { Family::Icon,    16.f, DWRITE_FONT_WEIGHT_NORMAL,      0.0f },   // Icon
    { Family::Emoji,   20.f, DWRITE_FONT_WEIGHT_NORMAL,      0.0f },   // Emoji
    { Family::Mono,    11.f, DWRITE_FONT_WEIGHT_NORMAL,      0.0f },   // Mono
    { Family::Display, 52.f, DWRITE_FONT_WEIGHT_SEMI_BOLD,  -1.9f },   // Hero
};

struct FamilyChoice {
    const wchar_t* wanted;
    const wchar_t* fallback;
};

const FamilyChoice kFamilies[(int)Family::Count] = {
    { L"Segoe UI Variable Display", L"Segoe UI" },
    { L"Segoe UI Variable Text",    L"Segoe UI" },
    { L"Segoe Fluent Icons",        L"Segoe MDL2 Assets" },
    { L"Segoe UI Emoji",            L"Segoe UI Symbol" },
    { L"Cascadia Mono",             L"Consolas" },
};

bool hasFamily(IDWriteFactory* dwrite, const wchar_t* name) {
    ComPtr<IDWriteFontCollection> collection;
    if (!dwrite || FAILED(dwrite->GetSystemFontCollection(collection.GetAddressOf(), FALSE))) return false;
    UINT32 index = 0;
    BOOL exists = FALSE;
    return SUCCEEDED(collection->FindFamilyName(name, &index, &exists)) && exists;
}

bool sameColor(const D2D1_COLOR_F& a, const D2D1_COLOR_F& b) {
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

D2D1_RECT_F intersect(D2D1_RECT_F a, D2D1_RECT_F b) {
    return D2D1::RectF(std::max(a.left, b.left), std::max(a.top, b.top),
                       std::min(a.right, b.right), std::min(a.bottom, b.bottom));
}

} // namespace

bool Painter::prepare(UINT dpi) {
    discard();
    float scale = (dpi ? dpi : 96) / 96.0f;
    bool fontsChanged = scale_ != scale || !fontsReady_;
    scale_ = scale;

    if (!d2d_ && FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d_.GetAddressOf()))) {
        return false;
    }
    if (!dwrite_ && FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                               reinterpret_cast<IUnknown**>(dwrite_.GetAddressOf())))) {
        return false;
    }
    return !fontsChanged || makeFonts();
}

bool Painter::create(HWND hwnd, UINT dpi) {
    if (!prepare(dpi)) return false;
    hwnd_ = hwnd;
    RECT rc;
    GetClientRect(hwnd, &rc);
    D2D1_SIZE_U px = D2D1::SizeU(rc.right - rc.left, rc.bottom - rc.top);
    if (px.width == 0 || px.height == 0) px = D2D1::SizeU(1, 1);

    if (FAILED(d2d_->CreateHwndRenderTarget(
            D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
                D2D1::PixelFormat(), 96.f, 96.f),
            D2D1::HwndRenderTargetProperties(hwnd, px, D2D1_PRESENT_OPTIONS_NONE),
            windowTarget_.ReleaseAndGetAddressOf()))) {
        return false;
    }
    rt_ = windowTarget_;

    // Геометрия и шрифты уже переведены в пиксели через dp().
    if (FAILED(rt_->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), brush_.ReleaseAndGetAddressOf()))) {
        discard();
        return false;
    }
    return true;
}

bool Painter::createBitmap(IWICBitmap* bitmap, UINT dpi) {
    if (!prepare(dpi) || !bitmap) return false;
    if (FAILED(d2d_->CreateWicBitmapRenderTarget(bitmap,
            D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.f, 96.f),
            rt_.ReleaseAndGetAddressOf())) ||
        FAILED(rt_->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), brush_.ReleaseAndGetAddressOf()))) {
        discard();
        return false;
    }
    return true;
}

bool Painter::makeFonts() {
    fontsReady_ = false;
    layouts_.clear();
    recentLayouts_.clear();

    const wchar_t* chosen[(int)Family::Count];
    for (int i = 0; i < (int)Family::Count; i++) {
        chosen[i] = hasFamily(dwrite_.Get(), kFamilies[i].wanted) ? kFamilies[i].wanted : kFamilies[i].fallback;
    }

    for (int i = 0; i < (int)Font::Count; i++) {
        const FontSpec& spec = kFonts[i];
        if (FAILED(dwrite_->CreateTextFormat(chosen[(int)spec.family], nullptr, spec.weight,
                                  DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                  dp(spec.size), L"ru-ru", fonts_[i].ReleaseAndGetAddressOf()))) return false;
        fonts_[i]->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        if (FAILED(dwrite_->CreateEllipsisTrimmingSign(fonts_[i].Get(),
                         ellipsis_[i].ReleaseAndGetAddressOf()))) return false;
    }
    fontsReady_ = true;
    return true;
}

void Painter::discard() {
    gradients_.clear();
    glows_.clear();
    transforms_.clear();
    clips_.clear();
    clipDepth_ = 0;
    layerDepth_ = 0;
    layer_.Reset();
    brush_.Reset();
    rt_.Reset();
    windowTarget_.Reset();
}

void Painter::resize(UINT width, UINT height) {
    if (windowTarget_ && width && height && FAILED(windowTarget_->Resize(D2D1::SizeU(width, height)))) discard();
}

void Painter::setDpi(UINT dpi) {
    float scale = (dpi ? dpi : 96) / 96.0f;
    if (scale_ == scale) return;
    scale_ = scale;
    arcs_.clear();
    if (dwrite_ && !makeFonts()) discard();
}

D2D1_SIZE_F Painter::size() const {
    if (!rt_) return D2D1::SizeF(0, 0);
    return rt_->GetSize();
}

void Painter::begin(const D2D1_COLOR_F& clear) {
    if (!rt_) return;
    rt_->BeginDraw();
    rt_->SetTransform(D2D1::Matrix3x2F::Identity());
    rt_->Clear(clear);
    clips_.clear();
    clipDepth_ = 0;
    layerDepth_ = 0;
    dx_ = 0.f;
    dy_ = 0.f;
    transforms_.clear();
}

bool Painter::end() {
    if (!rt_) return true;
    while (clipDepth_ > 0) popClip();
    while (layerDepth_ > 0) popOpacity();
    resetOffset();
    HRESULT hr = rt_->EndDraw();
    if (FAILED(hr)) discard();
    return SUCCEEDED(hr);
}

IDWriteTextFormat* Painter::format(Font font) const {
    int index = (int)font;
    if (index < 0 || index >= (int)Font::Count) return nullptr;
    return fonts_[index].Get();
}

size_t Painter::LayoutHash::operator()(const LayoutKey& key) const {
    size_t hash = std::hash<std::wstring>{}(key.text);
    auto add = [&hash](size_t value) { hash ^= value + 0x9e3779b9 + (hash << 6) + (hash >> 2); };
    add((size_t)key.font);
    add(std::hash<float>{}(key.width));
    add(std::hash<float>{}(key.height));
    add((size_t)key.align);
    add((size_t)key.valign);
    add(std::hash<float>{}(key.fontSize));
    add(key.trim);
    return hash;
}

Painter::LayoutEntry* Painter::layout(const std::wstring& s, Font font, float width, float height,
                                     Align align, VAlign valign, bool trim, float fontSize) {
    if (!dwrite_ || !fontsReady_ || width <= 0.f || height <= 0.f ||
        !std::isfinite(width) || !std::isfinite(height)) return nullptr;
    IDWriteTextFormat* f = format(font);
    if (!f) return nullptr;

    LayoutKey key{ s, font, width, height, align, valign, fontSize, trim };
    auto found = layouts_.find(key);
    if (found != layouts_.end()) {
        recentLayouts_.splice(recentLayouts_.begin(), recentLayouts_, found->second.recent);
        return &found->second;
    }

    ComPtr<IDWriteTextLayout> result;
    if (FAILED(dwrite_->CreateTextLayout(s.c_str(), (UINT32)s.size(), f, width, height,
                                         result.GetAddressOf()))) return nullptr;
    result->SetTextAlignment(align == Align::Left ? DWRITE_TEXT_ALIGNMENT_LEADING
                            : align == Align::Center ? DWRITE_TEXT_ALIGNMENT_CENTER
                            : DWRITE_TEXT_ALIGNMENT_TRAILING);
    result->SetParagraphAlignment(valign == VAlign::Top ? DWRITE_PARAGRAPH_ALIGNMENT_NEAR
                                 : valign == VAlign::Middle ? DWRITE_PARAGRAPH_ALIGNMENT_CENTER
                                 : DWRITE_PARAGRAPH_ALIGNMENT_FAR);
    if (fontSize > 0.f) result->SetFontSize(fontSize, DWRITE_TEXT_RANGE{ 0, (UINT32)s.size() });

    // Разрядка подписей раньше делалась вставкой пробелов между буквами, от этого
    // ломался поиск и переносы. Теперь просим у dwrite настоящий интервал.
    const float tracking = kFonts[(int)font].tracking;
    if (tracking != 0.f) {
        ComPtr<IDWriteTextLayout1> spaced;
        if (SUCCEEDED(result.As(&spaced))) {
            spaced->SetCharacterSpacing(0.f, dp(tracking), 0.f, DWRITE_TEXT_RANGE{ 0, (UINT32)s.size() });
        }
    }
    if (trim) {
        DWRITE_TRIMMING trimming = { DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
        result->SetTrimming(&trimming, ellipsis_[(int)font].Get());
    }

    DWRITE_TEXT_METRICS metrics = {};
    if (FAILED(result->GetMetrics(&metrics))) return nullptr;
    // Ограничение важно для журнала и таймеров: их строки постоянно меняются.
    if (layouts_.size() >= 512) {
        layouts_.erase(recentLayouts_.back());
        recentLayouts_.pop_back();
    }
    recentLayouts_.push_front(key);
    auto added = layouts_.emplace(std::move(key), LayoutEntry{ result,
        D2D1::SizeF(metrics.widthIncludingTrailingWhitespace, metrics.height), recentLayouts_.begin() });
    return &added.first->second;
}

ID2D1LinearGradientBrush* Painter::gradient(const D2D1_COLOR_F& from, const D2D1_COLOR_F& to) {
    for (auto& item : gradients_) {
        if (sameColor(item.from, from) && sameColor(item.to, to)) return item.brush.Get();
    }
    D2D1_GRADIENT_STOP stops[] = { { 0.f, from }, { 1.f, to } };
    ComPtr<ID2D1GradientStopCollection> collection;
    if (FAILED(rt_->CreateGradientStopCollection(stops, 2, collection.GetAddressOf()))) return nullptr;
    Gradient item{ from, to, {} };
    if (FAILED(rt_->CreateLinearGradientBrush(
        D2D1::LinearGradientBrushProperties(D2D1::Point2F(), D2D1::Point2F(1.f, 0.f)),
        collection.Get(), item.brush.GetAddressOf()))) return nullptr;
    if (gradients_.size() >= 96) gradients_.erase(gradients_.begin());
    gradients_.push_back(std::move(item));
    return gradients_.back().brush.Get();
}

void Painter::rect(D2D1_RECT_F r, const D2D1_COLOR_F& color) {
    if (!rt_) return;
    brush_->SetColor(color);
    rt_->FillRectangle(r, brush_.Get());
}

void Painter::round(D2D1_RECT_F r, float radius, const D2D1_COLOR_F& color) {
    if (!rt_) return;
    brush_->SetColor(color);
    rt_->FillRoundedRectangle(D2D1::RoundedRect(r, radius, radius), brush_.Get());
}

void Painter::roundBorder(D2D1_RECT_F r, float radius, const D2D1_COLOR_F& color, float width) {
    if (!rt_) return;
    brush_->SetColor(color);
    // рисуем по середине линии, иначе рамка съезжает на полпикселя и мылит
    D2D1_RECT_F inner = D2D1::RectF(r.left + width / 2, r.top + width / 2,
                                    r.right - width / 2, r.bottom - width / 2);
    rt_->DrawRoundedRectangle(D2D1::RoundedRect(inner, radius, radius), brush_.Get(), width);
}

namespace {

void aimGradient(ID2D1LinearGradientBrush* brush, D2D1_RECT_F r, Grad dir) {
    switch (dir) {
    case Grad::Vertical:
        brush->SetStartPoint(D2D1::Point2F(r.left, r.top));
        brush->SetEndPoint(D2D1::Point2F(r.left, r.bottom));
        break;
    case Grad::Diagonal:
        brush->SetStartPoint(D2D1::Point2F(r.left, r.top));
        brush->SetEndPoint(D2D1::Point2F(r.right, r.bottom));
        break;
    default:
        brush->SetStartPoint(D2D1::Point2F(r.left, r.top));
        brush->SetEndPoint(D2D1::Point2F(r.right, r.top));
        break;
    }
}

} // namespace

void Painter::roundGradient(D2D1_RECT_F r, float radius, const D2D1_COLOR_F& from, const D2D1_COLOR_F& to,
                            Grad dir) {
    if (!rt_ || !visible(r)) return;
    ID2D1LinearGradientBrush* brush = gradient(from, to);
    if (!brush) return;
    aimGradient(brush, r, dir);
    rt_->FillRoundedRectangle(D2D1::RoundedRect(r, radius, radius), brush);
}

void Painter::roundBorderGradient(D2D1_RECT_F r, float radius, const D2D1_COLOR_F& from, const D2D1_COLOR_F& to,
                                  float width, Grad dir) {
    if (!rt_ || !visible(r)) return;
    ID2D1LinearGradientBrush* brush = gradient(from, to);
    if (!brush) return;
    D2D1_RECT_F inner = D2D1::RectF(r.left + width / 2, r.top + width / 2,
                                    r.right - width / 2, r.bottom - width / 2);
    if (inner.right <= inner.left || inner.bottom <= inner.top) return;
    aimGradient(brush, inner, dir);
    rt_->DrawRoundedRectangle(D2D1::RoundedRect(inner, radius, radius), brush, width);
}

void Painter::shadow(D2D1_RECT_F r, float radius, float spread, float opacity, float dy) {
    if (!rt_ || spread <= 0.f || opacity <= 0.004f) return;
    D2D1_RECT_F base = D2D1::RectF(r.left, r.top + dy, r.right, r.bottom + dy);
    if (!visible(D2D1::RectF(base.left - spread, base.top - spread,
                             base.right + spread, base.bottom + spread))) return;

    // у мелких теней три слоя уже не отличить от пяти, а списку из сотни строк это заметно
    const int steps = spread > dp(14.f) ? 5 : 3;
    // идем от самого широкого и бледного слоя к узкому: так край получается плавным
    for (int i = steps; i >= 1; i--) {
        const float t = (float)i / (float)steps;
        const float grow = spread * t;
        const float a = opacity * (1.f - t) * (1.f - t) * 0.55f + opacity * 0.05f;
        brush_->SetColor(D2D1::ColorF(0.f, 0.f, 0.f, a));
        D2D1_RECT_F layer = D2D1::RectF(base.left - grow, base.top - grow,
                                        base.right + grow, base.bottom + grow);
        rt_->FillRoundedRectangle(D2D1::RoundedRect(layer, radius + grow, radius + grow), brush_.Get());
    }
}

void Painter::circle(D2D1_POINT_2F center, float radius, const D2D1_COLOR_F& color) {
    if (!rt_) return;
    brush_->SetColor(color);
    rt_->FillEllipse(D2D1::Ellipse(center, radius, radius), brush_.Get());
}

void Painter::circleGradient(D2D1_POINT_2F center, float radius, const D2D1_COLOR_F& from, const D2D1_COLOR_F& to) {
    if (!rt_ || radius <= 0.f || !visible(D2D1::RectF(center.x - radius, center.y - radius,
                                                     center.x + radius, center.y + radius))) return;
    ID2D1LinearGradientBrush* brush = gradient(from, to);
    if (!brush) return;
    brush->SetStartPoint(D2D1::Point2F(center.x - radius, center.y - radius));
    brush->SetEndPoint(D2D1::Point2F(center.x + radius, center.y + radius));
    rt_->FillEllipse(D2D1::Ellipse(center, radius, radius), brush);
}

void Painter::ring(D2D1_POINT_2F center, float radius, const D2D1_COLOR_F& color, float width) {
    if (!rt_) return;
    brush_->SetColor(color);
    rt_->DrawEllipse(D2D1::Ellipse(center, radius, radius), brush_.Get(), width);
}

void Painter::arc(D2D1_POINT_2F center, float radius, float startDegrees, float sweepDegrees,
                  const D2D1_COLOR_F& color, float width) {
    if (!rt_ || !d2d_ || radius <= 0.f || width <= 0.f || fabsf(sweepDegrees) < 0.01f ||
        !std::isfinite(startDegrees) || !std::isfinite(sweepDegrees)) return;
    if (fabsf(sweepDegrees) >= 360.f) {
        ring(center, radius, color, width);
        return;
    }

    // Путь строим единичного радиуса и растягиваем матрицей. Раньше радиус входил в ключ
    // кеша, и при наведении на пластинку он менялся каждый кадр: геометрия собиралась
    // заново по десятку раз за кадр и вымывала весь кеш.
    ID2D1PathGeometry* path = nullptr;
    for (const auto& item : arcs_) {
        if (item.sweep == sweepDegrees) {
            path = item.path.Get();
            break;
        }
    }
    if (!path) {
        Arc item{ sweepDegrees, {} };
        if (FAILED(d2d_->CreatePathGeometry(item.path.GetAddressOf()))) return;
        ComPtr<ID2D1GeometrySink> sink;
        if (FAILED(item.path->Open(sink.GetAddressOf()))) return;
        const float angle = sweepDegrees * 3.14159265f / 180.f;
        sink->BeginFigure(D2D1::Point2F(1.f, 0.f), D2D1_FIGURE_BEGIN_HOLLOW);
        sink->AddArc(D2D1::ArcSegment(
            D2D1::Point2F(cosf(angle), sinf(angle)), D2D1::SizeF(1.f, 1.f), 0.f,
            sweepDegrees > 0.f ? D2D1_SWEEP_DIRECTION_CLOCKWISE : D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE,
            fabsf(sweepDegrees) > 180.f ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL));
        sink->EndFigure(D2D1_FIGURE_END_OPEN);
        if (FAILED(sink->Close())) return;
        if (arcs_.size() >= 32) arcs_.erase(arcs_.begin());
        arcs_.push_back(std::move(item));
        path = arcs_.back().path.Get();
    }
    if (!roundStroke_) {
        if (FAILED(d2d_->CreateStrokeStyle(
            D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND),
            nullptr, 0, roundStroke_.GetAddressOf()))) return;
    }

    D2D1_MATRIX_3X2_F transform;
    rt_->GetTransform(&transform);
    rt_->SetTransform(D2D1::Matrix3x2F::Scale(radius, radius) *
                      D2D1::Matrix3x2F::Rotation(startDegrees) *
                      D2D1::Matrix3x2F::Translation(center.x, center.y) * transform);
    brush_->SetColor(color);
    // толщину делим на масштаб, иначе матрица растянет и линию
    rt_->DrawGeometry(path, brush_.Get(), width / radius, roundStroke_.Get());
    rt_->SetTransform(transform);
}

void Painter::line(D2D1_POINT_2F a, D2D1_POINT_2F b, const D2D1_COLOR_F& color, float width) {
    if (!rt_) return;
    brush_->SetColor(color);
    rt_->DrawLine(a, b, brush_.Get(), width);
}

void Painter::pushTransform(const D2D1_MATRIX_3X2_F& transform) {
    if (!rt_) return;
    D2D1_MATRIX_3X2_F current;
    rt_->GetTransform(&current);
    transforms_.push_back(current);
    rt_->SetTransform(transform * current);
}

void Painter::popTransform() {
    if (!rt_ || transforms_.empty()) return;
    rt_->SetTransform(transforms_.back());
    transforms_.pop_back();
}

void Painter::glow(D2D1_POINT_2F center, float radius, const D2D1_COLOR_F& color, float strength) {
    if (!rt_ || strength <= 0.01f || radius <= 0.f) return;
    ID2D1RadialGradientBrush* brush = nullptr;
    for (auto& item : glows_) {
        if (sameColor(item.color, color)) {
            brush = item.brush.Get();
            break;
        }
    }
    if (!brush) {
        D2D1_GRADIENT_STOP stops[] = {
            { 0.55f, D2D1::ColorF(color.r, color.g, color.b, 0.40f * color.a) },
            { 0.78f, D2D1::ColorF(color.r, color.g, color.b, 0.12f * color.a) },
            { 1.0f, D2D1::ColorF(color.r, color.g, color.b, 0.f) }
        };
        ComPtr<ID2D1GradientStopCollection> collection;
        if (FAILED(rt_->CreateGradientStopCollection(stops, 3, collection.GetAddressOf()))) return;
        Glow item{ color, {} };
        if (FAILED(rt_->CreateRadialGradientBrush(
            D2D1::RadialGradientBrushProperties(center, D2D1::Point2F(), radius, radius),
            collection.Get(), item.brush.GetAddressOf()))) return;
        if (glows_.size() >= 8) glows_.erase(glows_.begin());
        glows_.push_back(std::move(item));
        brush = glows_.back().brush.Get();
    }
    brush->SetCenter(center);
    brush->SetRadiusX(radius);
    brush->SetRadiusY(radius);
    brush->SetOpacity(std::clamp(strength, 0.f, 1.f));
    rt_->FillEllipse(D2D1::Ellipse(center, radius, radius), brush);
}

void Painter::text(const std::wstring& s, Font font, D2D1_RECT_F r, const D2D1_COLOR_F& color,
                   Align align, VAlign valign) {
    if (!rt_ || s.empty() || !visible(r)) return;
    LayoutEntry* item = layout(s, font, r.right - r.left, r.bottom - r.top, align, valign, true);
    if (!item) return;
    brush_->SetColor(color);
    rt_->DrawTextLayout(D2D1::Point2F(r.left, r.top), item->layout.Get(), brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void Painter::text(const std::string& utf8, Font font, D2D1_RECT_F r, const D2D1_COLOR_F& color,
                   Align align, VAlign valign) {
    if (!rt_ || utf8.empty() || !visible(r)) return;
    text(text::wide(utf8), font, r, color, align, valign);
}

void Painter::emoji(const std::string& utf8, D2D1_POINT_2F center, float size) {
    if (!rt_ || utf8.empty() || size <= 0.f) return;
    D2D1_RECT_F box = D2D1::RectF(center.x - size, center.y - size, center.x + size, center.y + size);
    if (!visible(box)) return;
    LayoutEntry* item = layout(text::wide(utf8), Font::Emoji, size * 2.f, size * 2.f,
                               Align::Center, VAlign::Middle, false, size);
    if (!item) return;
    brush_->SetColor(D2D1::ColorF(D2D1::ColorF::White));
    rt_->DrawTextLayout(D2D1::Point2F(box.left, box.top), item->layout.Get(), brush_.Get(),
                       D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
}

D2D1_SIZE_F Painter::measure(const std::wstring& s, Font font, float maxWidth) {
    if (s.empty()) return D2D1::SizeF(0, 0);
    LayoutEntry* item = layout(s, font, maxWidth, 10000.f, Align::Left, VAlign::Top, false);
    return item ? item->size : D2D1::SizeF(0, 0);
}

void Painter::pushOpacity(float opacity, D2D1_RECT_F bounds) {
    if (!rt_) return;
    // слой создаем один раз и переиспользуем: на ID2D1RenderTarget без него PushLayer не умеет
    if (!layer_ && FAILED(rt_->CreateLayer(nullptr, layer_.GetAddressOf()))) return;
    rt_->PushLayer(D2D1::LayerParameters(bounds, nullptr,
                                         D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(),
                                         std::clamp(opacity, 0.f, 1.f)),
                   layer_.Get());
    layerDepth_++;
}

void Painter::popOpacity() {
    if (!rt_ || layerDepth_ <= 0) return;
    rt_->PopLayer();
    layerDepth_--;
}

void Painter::pushClip(D2D1_RECT_F r) {
    if (!rt_) return;
    rt_->PushAxisAlignedClip(r, D2D1_ANTIALIAS_MODE_ALIASED);
    D2D1_RECT_F shifted = D2D1::RectF(r.left + dx_, r.top + dy_, r.right + dx_, r.bottom + dy_);
    clips_.push_back(intersect(clipBounds(), shifted));
    clipDepth_++;
}

void Painter::popClip() {
    if (!rt_ || clipDepth_ <= 0) return;
    rt_->PopAxisAlignedClip();
    clips_.pop_back();
    clipDepth_--;
}

void Painter::offset(float dx, float dy) {
    if (!rt_) return;
    dx_ = dx;
    dy_ = dy;
    rt_->SetTransform(D2D1::Matrix3x2F::Translation(dx, dy));
}

void Painter::resetOffset() {
    if (!rt_) return;
    dx_ = 0.f;
    dy_ = 0.f;
    rt_->SetTransform(D2D1::Matrix3x2F::Identity());
}

D2D1_RECT_F Painter::clipBounds() const {
    if (!clips_.empty()) return clips_.back();
    D2D1_SIZE_F view = size();
    return D2D1::RectF(0.f, 0.f, view.width, view.height);
}

bool Painter::visible(D2D1_RECT_F r) const {
    D2D1_RECT_F shifted = D2D1::RectF(r.left + dx_, r.top + dy_, r.right + dx_, r.bottom + dy_);
    D2D1_RECT_F clipped = intersect(clipBounds(), shifted);
    return clipped.right > clipped.left && clipped.bottom > clipped.top;
}
