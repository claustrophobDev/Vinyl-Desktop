#include "ui/Painter.h"

#include <dwrite_1.h>
#include <wincodec.h>

#include "core/Text.h"

#include <cmath>
#include <cstring>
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
    { Family::Display, 32.f, DWRITE_FONT_WEIGHT_SEMI_BOLD,  -0.7f },   // Headline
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
    if (!createSwapChain(hwnd)) {
        // Запасной путь: старая цель Direct2D. Она показывает кадр копированием и сама
        // ждёт развёртку в EndDraw — рывков у неё больше, но работает она везде.
        discard();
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
        backend_ = Backend::Legacy;
    }

    // Геометрия и шрифты уже переведены в пиксели через dp().
    if (FAILED(rt_->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), brush_.ReleaseAndGetAddressOf()))) {
        discard();
        return false;
    }
    return true;
}

// Кадр уходит в swap chain с переворотом буферов: Windows показывает его без лишней
// копии и в свою развёртку, ничего не теряя и не дублируя. Старая цель Direct2D копировала
// кадр в окно, и на переходах и вращении это давало мелкое дёргание.
bool Painter::createSwapChain(HWND hwnd) {
    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
                                         D3D_FEATURE_LEVEL_10_0, D3D_FEATURE_LEVEL_9_3, D3D_FEATURE_LEVEL_9_2,
                                         D3D_FEATURE_LEVEL_9_1 };
    const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels, ARRAYSIZE(levels),
                                   D3D11_SDK_VERSION, d3d_.ReleaseAndGetAddressOf(), nullptr, nullptr);
    // Windows 8.1 без обновлений не знает уровня 11_1
    if (hr == E_INVALIDARG) {
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels + 1, ARRAYSIZE(levels) - 1,
                               D3D11_SDK_VERSION, d3d_.ReleaseAndGetAddressOf(), nullptr, nullptr);
    }
    Backend backend = Backend::Hardware;
    // нет видеокарты, что умеет Direct3D 11, — рисует процессор
    if (FAILED(hr)) {
        backend = Backend::Software;
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, levels + 1, ARRAYSIZE(levels) - 1,
                               D3D11_SDK_VERSION, d3d_.ReleaseAndGetAddressOf(), nullptr, nullptr);
    }
    if (FAILED(hr)) return false;
    backend_ = backend;

    ComPtr<IDXGIDevice1> dxgiDevice;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(d3d_.As(&dxgiDevice)) || FAILED(dxgiDevice->GetAdapter(adapter.GetAddressOf())) ||
        FAILED(adapter->GetParent(IID_PPV_ARGS(factory.GetAddressOf())))) return false;

    RECT rc;
    GetClientRect(hwnd, &rc);
    DXGI_SWAP_CHAIN_DESC1 desc = {};
    desc.Width = std::max<LONG>(1, rc.right - rc.left);
    desc.Height = std::max<LONG>(1, rc.bottom - rc.top);
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    // пока тянут край окна, Windows растягивает прошлый кадр, а не показывает чёрное
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    desc.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    hr = factory->CreateSwapChainForHwnd(d3d_.Get(), hwnd, &desc, nullptr, nullptr, swapChain_.ReleaseAndGetAddressOf());
    if (FAILED(hr)) {
        // FLIP_DISCARD — с десятки, на 8.1 только последовательный переворот
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        hr = factory->CreateSwapChainForHwnd(d3d_.Get(), hwnd, &desc, nullptr, nullptr, swapChain_.ReleaseAndGetAddressOf());
    }
    if (FAILED(hr)) return false;
    factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);

    ComPtr<IDXGISwapChain2> chain2;
    if (SUCCEEDED(swapChain_.As(&chain2))) {
        chain2->SetMaximumFrameLatency(1);
        frameWait_ = chain2->GetFrameLatencyWaitableObject();
    }
    if (FAILED(d2d_->CreateDevice(dxgiDevice.Get(), device_.ReleaseAndGetAddressOf())) ||
        FAILED(device_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, context_.ReleaseAndGetAddressOf()))) {
        return false;
    }
    context_.As(&context3_);   // нет — значит спрайты по одному
    if (!bindTarget()) return false;
    rt_ = context_;
    return true;
}

bool Painter::bindTarget() {
    ComPtr<IDXGISurface> surface;
    if (FAILED(swapChain_->GetBuffer(0, IID_PPV_ARGS(surface.GetAddressOf())))) return false;
    // Прозрачность окну не нужна: непрозрачная цель оставляет тексту ClearType.
    const D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96.f, 96.f);
    if (FAILED(context_->CreateBitmapFromDxgiSurface(surface.Get(), &props, target_.ReleaseAndGetAddressOf()))) return false;
    context_->SetTarget(target_.Get());
    context_->SetDpi(96.f, 96.f);
    return true;
}

bool Painter::occluded() const {
    if (swapChain_) {
        // Present сообщает, что окно не видно; вернулось ли оно — спрашиваем пробным показом
        if (occludedNow_) occludedNow_ = swapChain_->Present(0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED;
        return occludedNow_;
    }
    return windowTarget_ && (windowTarget_->CheckWindowState() & D2D1_WINDOW_STATE_OCCLUDED) != 0;
}

void Painter::waitFrame() {
    // Таймаут — страховка: если драйвер не отпустит кадр, окно не должно повиснуть.
    if (frameWait_) WaitForSingleObjectEx(frameWait_, 100, TRUE);
}

bool Painter::tryFrame(DWORD timeout) {
    return !frameWait_ || WaitForSingleObjectEx(frameWait_, timeout, FALSE) == WAIT_OBJECT_0;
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
    artwork_.clear();
    qrBitmap_.Reset();
    qrModules_.clear();
    gradients_.clear();
    glows_.clear();
    transforms_.clear();
    clips_.clear();
    clipDepth_ = 0;
    layerDepth_ = 0;
    layers_.clear();
    brush_.Reset();
    spriteBatch_.Reset();
    spriteSheet_.Reset();
    for (Cache& cache : caches_) cache = Cache{};
    cacheParent_.Reset();
    cacheSlot_ = -1;
    rt_.Reset();
    windowTarget_.Reset();
    if (context_) context_->SetTarget(nullptr);
    target_.Reset();
    context3_.Reset();
    context_.Reset();
    device_.Reset();
    if (frameWait_) {
        CloseHandle(frameWait_);
        frameWait_ = nullptr;
    }
    swapChain_.Reset();
    d3d_.Reset();
    occludedNow_ = false;
    presentDeferred_ = false;
    backend_ = Backend::None;
}

void Painter::resize(UINT width, UINT height) {
    if (!width || !height) return;
    if (swapChain_) {
        // буферы держат ссылки из Direct2D: сначала отпускаем цель, потом меняем размер
        context_->SetTarget(nullptr);
        target_.Reset();
        for (Cache& cache : caches_) cache = Cache{};
        if (FAILED(swapChain_->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN,
                                             DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT)) || !bindTarget()) {
            discard();
        }
        return;
    }
    if (windowTarget_ && FAILED(windowTarget_->Resize(D2D1::SizeU(width, height)))) discard();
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
    if (cacheSlot_ >= 0) cacheEnd();
    while (clipDepth_ > 0) popClip();
    while (layerDepth_ > 0) popOpacity();
    resetOffset();
    HRESULT hr = rt_->EndDraw();
    presentDeferred_ = false;
    if (SUCCEEDED(hr) && swapChain_) {
        hr = swapChain_->Present(syncInterval_, DXGI_PRESENT_DO_NOT_WAIT);
        if (hr == DXGI_ERROR_WAS_STILL_DRAWING) {
            presentDeferred_ = true;
            return true;
        }
        // окно закрыто или экран погас: кадр не нужен, но это не ошибка
        occludedNow_ = hr == DXGI_STATUS_OCCLUDED;
        if (occludedNow_) hr = S_OK;
    }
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
    add(key.wrap);
    return hash;
}

Painter::LayoutEntry* Painter::layout(const std::wstring& s, Font font, float width, float height,
                                     Align align, VAlign valign, bool trim, float fontSize, bool wrap) {
    if (!dwrite_ || !fontsReady_ || width <= 0.f || height <= 0.f ||
        !std::isfinite(width) || !std::isfinite(height)) return nullptr;
    IDWriteTextFormat* f = format(font);
    if (!f) return nullptr;

    LayoutKey key{ s, font, width, height, align, valign, fontSize, trim, wrap };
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
    if (wrap) result->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);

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
        // зимняя тема держит в кадре десяток своих цветов свечения: огни гирлянды,
        // ленты сияния, снег; при меньшем кеше кисти пересоздавались бы каждый кадр
        if (glows_.size() >= 32) glows_.erase(glows_.begin());
        glows_.push_back(std::move(item));
        brush = glows_.back().brush.Get();
    }
    brush->SetCenter(center);
    brush->SetRadiusX(radius);
    brush->SetRadiusY(radius);
    brush->SetOpacity(std::clamp(strength, 0.f, 1.f));
    rt_->FillEllipse(D2D1::Ellipse(center, radius, radius), brush);
}

void Painter::smoothShape(const std::vector<D2D1_POINT_2F>& points, const D2D1_COLOR_F& from, const D2D1_COLOR_F& to) {
    if (!rt_ || !d2d_ || points.size() < 3) return;
    const Shape* shape = nullptr;
    for (auto it = shapes_.begin(); it != shapes_.end(); ++it) {
        if (it->points.size() == points.size() &&
            std::memcmp(it->points.data(), points.data(), points.size() * sizeof(D2D1_POINT_2F)) == 0) {
            shape = &*it;
            break;
        }
    }
    if (!shape) {
        // Видимость тут не проверяем: фигуру часто рисуют в локальной плоскости под
        // матрицей, и её координаты ничего не говорят о месте на экране.
        Shape item{ points, {}, points.front().y, points.front().y };
        for (const auto& point : points) {
            // одна NaN-точка молча гасит всю фигуру; лучше не рисовать и не кешировать
            if (!std::isfinite(point.x) || !std::isfinite(point.y)) return;
            item.top = std::min(item.top, point.y);
            item.bottom = std::max(item.bottom, point.y);
        }
        if (FAILED(d2d_->CreatePathGeometry(item.path.GetAddressOf()))) return;
        ComPtr<ID2D1GeometrySink> sink;
        if (FAILED(item.path->Open(sink.GetAddressOf()))) return;
        auto middle = [](D2D1_POINT_2F a, D2D1_POINT_2F b) { return D2D1::Point2F((a.x + b.x) * .5f, (a.y + b.y) * .5f); };
        const size_t n = points.size();
        sink->BeginFigure(middle(points[n - 1], points[0]), D2D1_FIGURE_BEGIN_FILLED);
        for (size_t i = 0; i < n; ++i) {
            sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(points[i], middle(points[i], points[(i + 1) % n])));
        }
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        if (FAILED(sink->Close())) return;
        // у хеллоуина своих фигур с десяток: крылья, облака, надгробия, лицо тыквы
        if (shapes_.size() >= 48) shapes_.erase(shapes_.begin());
        shapes_.push_back(std::move(item));
        shape = &shapes_.back();
    }
    ID2D1LinearGradientBrush* brush = gradient(from, to);
    if (!brush) return;
    brush->SetStartPoint(D2D1::Point2F(0.f, shape->top));
    brush->SetEndPoint(D2D1::Point2F(0.f, std::max(shape->bottom, shape->top + 1.f)));
    rt_->FillGeometry(shape->path.Get(), brush);
}

// Лист заготовок, ячейки разного размера: спрайт рисуем из той, что ближе к нужному
// размеру, тогда уменьшение почти один к одному и края не рябят.
//   точки 8, 16, 32 · свечение 64 · кристаллы 16, 24, 32
namespace {
struct Cell { Sprite kind; UINT x; UINT size; };
const Cell kCells[] = {
    { Sprite::Dot, 0, 8 }, { Sprite::Dot, 10, 16 }, { Sprite::Dot, 28, 32 },
    { Sprite::Glow, 62, 64 },
    { Sprite::Crystal, 128, 16 }, { Sprite::Crystal, 146, 24 }, { Sprite::Crystal, 172, 32 },
    { Sprite::Petal, 206, 32 },
};
constexpr UINT kSheetWidth = 240;
constexpr UINT kSheetHeight = 64;

// шестилучевой кристалл с двумя парами веточек на каждом луче
void drawCrystal(ID2D1RenderTarget* rt, ID2D1Brush* brush, D2D1_POINT_2F c, float size, float width,
                 ID2D1StrokeStyle* round) {
    constexpr float kPi = 3.14159265f;
    for (int k = 0; k < 6; ++k) {
        const float a = float(k) * kPi / 3.f - kPi / 2.f;
        const auto dir = D2D1::Point2F(std::cos(a), std::sin(a));
        rt->DrawLine(c, D2D1::Point2F(c.x + dir.x * size, c.y + dir.y * size), brush, width, round);
        for (float at : { .5f, .78f }) {
            const auto mid = D2D1::Point2F(c.x + dir.x * size * at, c.y + dir.y * size * at);
            const float branch = size * (at < .6f ? .32f : .2f);
            for (float side : { -1.f, 1.f }) {
                const float b = a + side * .8f;
                rt->DrawLine(mid, D2D1::Point2F(mid.x + std::cos(b) * branch, mid.y + std::sin(b) * branch), brush,
                             width * .8f, round);
            }
        }
    }
}
} // namespace

bool Painter::artwork(int resource, D2D1_RECT_F bounds, float opacity) {
    if (!rt_ || bounds.right <= bounds.left || bounds.bottom <= bounds.top) return false;
    auto [it, fresh] = artwork_.try_emplace(resource);
    auto& bitmap = it->second;
    if (fresh) {
        const HMODULE module = GetModuleHandleW(nullptr);
        const HRSRC info = FindResourceW(module, MAKEINTRESOURCEW(resource), RT_RCDATA);
        const HGLOBAL data = info ? LoadResource(module, info) : nullptr;
        auto* bytes = data ? static_cast<BYTE*>(LockResource(data)) : nullptr;
        if (bytes) {
            if (!wic_) CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic_));
            ComPtr<IWICStream> stream;
            ComPtr<IWICBitmapDecoder> decoder;
            ComPtr<IWICBitmapFrameDecode> frame;
            ComPtr<IWICFormatConverter> converter;
            if (wic_ && SUCCEEDED(wic_->CreateStream(&stream)) &&
                SUCCEEDED(stream->InitializeFromMemory(bytes, SizeofResource(module, info))) &&
                SUCCEEDED(wic_->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder)) &&
                SUCCEEDED(decoder->GetFrame(0, &frame)) &&
                SUCCEEDED(wic_->CreateFormatConverter(&converter)) &&
                SUCCEEDED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA,
                                                WICBitmapDitherTypeNone, nullptr, 0.f, WICBitmapPaletteTypeCustom))) {
                auto* target = cacheParent_ ? cacheParent_.Get() : rt_.Get();
                target->CreateBitmapFromWicBitmap(converter.Get(), nullptr, bitmap.GetAddressOf());
            }
        }
    }
    if (!bitmap) return false;
    rt_->DrawBitmap(bitmap.Get(), bounds, opacity, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    return true;
}

bool Painter::makeSpriteSheet() {
    if (spriteSheet_) return true;
    if (!rt_ || !d2d_) return false;
    // Лист рисуем той же цели, которой потом его кладём: картинка должна жить
    // на том же устройстве. Прозрачность нужна, поэтому формат указываем явно.
    const D2D1_SIZE_F size = D2D1::SizeF(float(kSheetWidth), float(kSheetHeight));
    const D2D1_PIXEL_FORMAT format = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
    ComPtr<ID2D1BitmapRenderTarget> sheet;
    if (FAILED(rt_->CreateCompatibleRenderTarget(&size, nullptr, &format, D2D1_COMPATIBLE_RENDER_TARGET_OPTIONS_NONE,
                                                 sheet.GetAddressOf()))) return false;
    ComPtr<ID2D1SolidColorBrush> white;
    if (FAILED(sheet->CreateSolidColorBrush(D2D1::ColorF(1.f, 1.f, 1.f, 1.f), white.GetAddressOf()))) return false;
    if (!roundStroke_ && FAILED(d2d_->CreateStrokeStyle(
            D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND), nullptr, 0,
            roundStroke_.GetAddressOf()))) return false;
    sheet->BeginDraw();
    sheet->Clear(D2D1::ColorF(0.f, 0.f, 0.f, 0.f));
    for (const Cell& cell : kCells) {
        const float half = float(cell.size) * .5f;
        const auto c = D2D1::Point2F(float(cell.x) + half, half);
        switch (cell.kind) {
        case Sprite::Dot:
            // край в пиксель мягкий: при движении на доли пикселя точка не мерцает
            sheet->FillEllipse(D2D1::Ellipse(c, half - 1.f, half - 1.f), white.Get());
            break;
        case Sprite::Glow: {
            // те же ступени, что у glow(): ровное ядро и мягкий спад
            const D2D1_GRADIENT_STOP stops[] = { { .55f, D2D1::ColorF(1.f, 1.f, 1.f, .40f) },
                                                 { .78f, D2D1::ColorF(1.f, 1.f, 1.f, .12f) },
                                                 { 1.f, D2D1::ColorF(1.f, 1.f, 1.f, 0.f) } };
            ComPtr<ID2D1GradientStopCollection> collection;
            ComPtr<ID2D1RadialGradientBrush> brush;
            if (SUCCEEDED(sheet->CreateGradientStopCollection(stops, 3, collection.GetAddressOf())) &&
                SUCCEEDED(sheet->CreateRadialGradientBrush(D2D1::RadialGradientBrushProperties(c, D2D1::Point2F(), half, half),
                                                           collection.Get(), brush.GetAddressOf()))) {
                sheet->FillEllipse(D2D1::Ellipse(c, half, half), brush.Get());
            }
            break;
        }
        case Sprite::Crystal:
            drawCrystal(sheet.Get(), white.Get(), c, half - 1.5f, std::max(1.f, float(cell.size) * .075f), roundStroke_.Get());
            break;
        case Sprite::Petal: {
            ComPtr<ID2D1PathGeometry> petal;
            ComPtr<ID2D1GeometrySink> sink;
            if (FAILED(d2d_->CreatePathGeometry(&petal)) || FAILED(petal->Open(&sink))) break;
            const auto at = [c](float x, float y) { return D2D1::Point2F(c.x + x, c.y + y); };
            sink->BeginFigure(at(-9.f, 12.f), D2D1_FIGURE_BEGIN_FILLED);
            sink->AddBezier(D2D1::BezierSegment(at(-13.f, 4.f), at(-12.f, -11.f), at(1.f, -12.f)));
            sink->AddLine(at(3.f, -9.f));
            sink->AddBezier(D2D1::BezierSegment(at(5.f, -13.f), at(13.f, -10.f), at(12.f, -5.f)));
            sink->AddBezier(D2D1::BezierSegment(at(11.f, 4.f), at(2.f, 9.f), at(-9.f, 12.f)));
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            if (FAILED(sink->Close())) break;
            white->SetColor(D2D1::ColorF(0xF1A2C0));
            sheet->FillGeometry(petal.Get(), white.Get());
            white->SetColor(D2D1::ColorF(0xFFE0DF, .62f));
            sheet->DrawLine(at(-6.f, 8.f), at(3.f, -4.f), white.Get(), 1.05f, roundStroke_.Get());
            white->SetColor(D2D1::ColorF(0xFFFFFF));
            break;
        }
        }
    }
    if (FAILED(sheet->EndDraw()) || FAILED(sheet->GetBitmap(spriteSheet_.GetAddressOf()))) {
        spriteSheet_.Reset();
        return false;
    }
    return true;
}

D2D1_RECT_U Painter::spriteCell(Sprite kind, float size) const {
    const Cell* best = nullptr;
    for (const Cell& cell : kCells) {
        if (cell.kind != kind) continue;
        best = &cell;
        // первая ячейка не меньше нужного размера, иначе самая крупная
        if (float(cell.size) >= size) break;
    }
    return best ? D2D1::RectU(best->x, 0, best->x + best->size, best->size) : D2D1::RectU(0, 0, 1, 1);
}

void Painter::sprites(Sprite kind, const std::vector<SpriteDraw>& items) {
    if (!rt_ || items.empty()) return;
    // Пакет спрайтов есть только у контекста Windows 10 1703+ и только когда рисуем
    // прямо в окно, а не в кеш слоя.
    const bool batch = context3_ && rt_.Get() == static_cast<ID2D1RenderTarget*>(context_.Get()) && makeSpriteSheet() &&
                       (spriteBatch_ || SUCCEEDED(context3_->CreateSpriteBatch(spriteBatch_.GetAddressOf())));
    if (batch) {
        spriteRects_.clear();
        spriteSources_.clear();
        spriteColors_.clear();
        spriteTransforms_.clear();
        for (const SpriteDraw& item : items) {
            if (item.width <= 0.f || item.height <= 0.f || item.color.a <= .003f) continue;
            const float hw = item.width * .5f, hh = item.height * .5f;
            spriteRects_.push_back(D2D1::RectF(item.center.x - hw, item.center.y - hh, item.center.x + hw, item.center.y + hh));
            spriteSources_.push_back(spriteCell(kind, std::max(item.width, item.height)));
            // заготовки белые с предумноженной прозрачностью: цвет тоже предумножаем
            const D2D1_COLOR_F& c = item.color;
            spriteColors_.push_back(D2D1::ColorF(c.r * c.a, c.g * c.a, c.b * c.a, c.a));
            spriteTransforms_.push_back(item.angle != 0.f ? D2D1::Matrix3x2F::Rotation(item.angle, item.center)
                                                          : D2D1::Matrix3x2F::Identity());
        }
        if (spriteRects_.empty()) return;
        spriteBatch_->Clear();
        if (SUCCEEDED(spriteBatch_->AddSprites(static_cast<UINT32>(spriteRects_.size()), spriteRects_.data(),
                                               spriteSources_.data(), spriteColors_.data(), spriteTransforms_.data()))) {
            // пакет рисуется только без сглаживания краёв; мягкость даёт сама заготовка
            context3_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
            context3_->DrawSpriteBatch(spriteBatch_.Get(), spriteSheet_.Get(), D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            context3_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        }
        return;
    }
    // Запасной путь без пакета: фигуры и картинки рисуются по одной.
    for (const SpriteDraw& item : items) {
        if (item.width <= 0.f || item.height <= 0.f || item.color.a <= .003f) continue;
        switch (kind) {
        case Sprite::Dot:
            circle(item.center, item.width * .5f, item.color);
            break;
        case Sprite::Glow: {
            const bool stretched = item.width != item.height;
            if (stretched || item.angle != 0.f) {
                pushTransform(D2D1::Matrix3x2F::Scale(D2D1::SizeF(item.width / item.height, 1.f), item.center) *
                              D2D1::Matrix3x2F::Rotation(item.angle, item.center));
            }
            glow(item.center, item.height * .5f, D2D1::ColorF(item.color.r, item.color.g, item.color.b), item.color.a);
            if (stretched || item.angle != 0.f) popTransform();
            break;
        }
        case Sprite::Crystal:
        case Sprite::Petal: {
            if (!makeSpriteSheet()) return;
            const D2D1_RECT_U cell = spriteCell(kind, item.width);
            const float hw = item.width * .5f, hh = item.height * .5f;
            pushTransform(D2D1::Matrix3x2F::Rotation(item.angle, item.center));
            rt_->DrawBitmap(spriteSheet_.Get(),
                            D2D1::RectF(item.center.x - hw, item.center.y - hh, item.center.x + hw, item.center.y + hh),
                            item.color.a, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR,
                            D2D1::RectF(float(cell.left), float(cell.top), float(cell.right), float(cell.bottom)));
            popTransform();
            break;
        }
        }
    }
}

bool Painter::cacheBegin(int slot, uint64_t key) {
    // без цели, с неправильным номером или уже внутри кеша — рисуем сразу на экран
    if (!rt_ || slot < 0 || slot >= kCaches || cacheSlot_ >= 0) return true;
    Cache& cache = caches_[slot];
    const D2D1_SIZE_F size = rt_->GetSize();
    const bool sameSize = cache.size.width == size.width && cache.size.height == size.height;
    if (cache.valid && cache.key == key && sameSize) return false;
    if (!cache.target || !sameSize) {
        cache = Cache{};
        const D2D1_PIXEL_FORMAT format = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
        if (FAILED(rt_->CreateCompatibleRenderTarget(&size, nullptr, &format, D2D1_COMPATIBLE_RENDER_TARGET_OPTIONS_NONE,
                                                     cache.target.GetAddressOf()))) {
            return true;
        }
    }
    cache.size = size;
    cache.key = key;
    cache.valid = false;
    cache.bitmap.Reset();
    // Всё рисование Painter идёт в rt_: подменяем его на цель кеша. Кисти и градиенты
    // общие с окном — у совместимой цели то же устройство.
    cacheParent_ = rt_;
    cacheSlot_ = slot;
    rt_ = cache.target;
    rt_->BeginDraw();
    rt_->SetTransform(D2D1::Matrix3x2F::Identity());
    rt_->Clear(D2D1::ColorF(0.f, 0.f, 0.f, 0.f));
    return true;
}

void Painter::cacheEnd() {
    if (cacheSlot_ < 0) return;
    Cache& cache = caches_[cacheSlot_];
    const HRESULT hr = rt_->EndDraw();
    rt_ = cacheParent_;
    cacheParent_.Reset();
    cacheSlot_ = -1;
    cache.valid = SUCCEEDED(hr) && SUCCEEDED(cache.target->GetBitmap(cache.bitmap.ReleaseAndGetAddressOf()));
}

void Painter::cacheDraw(int slot) {
    if (!rt_ || slot < 0 || slot >= kCaches) return;
    const Cache& cache = caches_[slot];
    if (!cache.valid || !cache.bitmap) return;
    rt_->DrawBitmap(cache.bitmap.Get(), D2D1::RectF(0.f, 0.f, cache.size.width, cache.size.height), 1.f,
                    D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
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

D2D1_RECT_F Painter::qrCode(const std::vector<uint8_t>& modules, int size, D2D1_RECT_F r) {
    if (!rt_ || size <= 0 || modules.size() != static_cast<size_t>(size) * size) return D2D1::RectF();
    const int quiet = 4;
    const int side = size + quiet * 2;
    if (!qrBitmap_ || qrModules_ != modules) {
        // Один пиксель на модуль: увеличивает уже GPU, ближайшим соседом и без мыла.
        std::vector<uint32_t> pixels(static_cast<size_t>(side) * side, 0xFFFFFFFFu);
        for (int y = 0; y < size; ++y) {
            for (int x = 0; x < size; ++x) {
                if (modules[static_cast<size_t>(y) * size + x]) pixels[static_cast<size_t>(y + quiet) * side + x + quiet] = 0xFF000000u;
            }
        }
        qrBitmap_.Reset();
        const auto props = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        if (FAILED(rt_->CreateBitmap(D2D1::SizeU(side, side), pixels.data(), side * 4, props, &qrBitmap_))) return D2D1::RectF();
        qrModules_ = modules;
    }
    // Целое число пикселей на модуль: дробное даёт модули разной ширины, и камера путается.
    const float available = std::min(r.right - r.left, r.bottom - r.top);
    const float module = std::max(1.f, std::floor(available / side));
    const float edge = module * side;
    const float left = std::floor(r.left + (r.right - r.left - edge) * .5f);
    const float top = std::floor(r.top + (r.bottom - r.top - edge) * .5f);
    const auto target = D2D1::RectF(left, top, left + edge, top + edge);
    rt_->DrawBitmap(qrBitmap_.Get(), target, 1.f, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
    return target;
}

float Painter::paragraph(const std::wstring& s, Font font, D2D1_RECT_F r, const D2D1_COLOR_F& color, Align align) {
    if (!rt_ || s.empty()) return 0.f;
    LayoutEntry* item = layout(s, font, r.right - r.left, std::max(1.f, r.bottom - r.top), align, VAlign::Top,
                               false, 0.f, true);
    if (!item) return 0.f;
    if (visible(r)) {
        brush_->SetColor(color);
        rt_->DrawTextLayout(D2D1::Point2F(r.left, r.top), item->layout.Get(), brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
    return item->size.height;
}

float Painter::paragraphHeight(const std::wstring& s, Font font, float width) {
    if (s.empty()) return 0.f;
    LayoutEntry* item = layout(s, font, width, 10000.f, Align::Left, VAlign::Top, false, 0.f, true);
    return item ? item->size.height : 0.f;
}

D2D1_SIZE_F Painter::measure(const std::wstring& s, Font font, float maxWidth) {
    if (s.empty()) return D2D1::SizeF(0, 0);
    LayoutEntry* item = layout(s, font, maxWidth, 10000.f, Align::Left, VAlign::Top, false);
    return item ? item->size : D2D1::SizeF(0, 0);
}

size_t Painter::textPosition(const std::wstring& s, Font font, float x) {
    if (s.empty() || x <= 0.f) return 0;
    const auto* item = layout(s, font, 100000.f, 10000.f, Align::Left, VAlign::Top, false);
    if (!item) return s.size();
    BOOL trailing = FALSE;
    BOOL inside = FALSE;
    DWRITE_HIT_TEST_METRICS hit{};
    if (FAILED(item->layout->HitTestPoint(x, item->size.height * .5f, &trailing, &inside, &hit)))
        return s.size();
    return std::min(s.size(), static_cast<size_t>(hit.textPosition) + (trailing ? hit.length : 0u));
}

void Painter::pushOpacity(float opacity, D2D1_RECT_F bounds, float radius) {
    if (!rt_) return;
    // У маски карточки свой слой, даже если вкладка сейчас проявляется целиком.
    const auto depth = static_cast<size_t>(layerDepth_);
    if (depth == layers_.size()) {
        ComPtr<ID2D1Layer> layer;
        if (FAILED(rt_->CreateLayer(nullptr, layer.GetAddressOf()))) return;
        layers_.push_back(std::move(layer));
    }
    ComPtr<ID2D1RoundedRectangleGeometry> mask;
    if (radius > 0.f) d2d_->CreateRoundedRectangleGeometry(D2D1::RoundedRect(bounds, radius, radius), &mask);
    rt_->PushLayer(D2D1::LayerParameters(bounds, mask.Get(),
                                         D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(),
                                         std::clamp(opacity, 0.f, 1.f)),
                   layers_[depth].Get());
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
