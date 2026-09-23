#pragma once

#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <string>
#include <list>
#include <unordered_map>
#include <vector>

using Microsoft::WRL::ComPtr;
struct IWICBitmap;

// шрифты те же по размерам что и в мобильной типографике
enum class Font {
    Display,      // большой таймер
    Headline,     // заголовок экрана
    TitleLarge,
    TitleMedium,
    BodyLarge,
    BodyMedium,
    LabelLarge,
    LabelMedium,
    LabelSmall,   // заглавными, подписи секций
    Icon,         // Segoe MDL2 Assets
    Emoji,        // флаги
    Mono,         // журнал
    Hero,         // главный экран
    Count
};

enum class Align { Left, Center, Right };
enum class VAlign { Top, Middle, Bottom };
// куда льется градиент внутри фигуры
enum class Grad { Horizontal, Vertical, Diagonal };

// обертка над Direct2D: держит цель отрисовки, кисти и шрифты
class Painter {
public:
    bool create(HWND hwnd, UINT dpi);
    // Те же экраны можно отрисовать в память для документации и визуальных тестов.
    bool createBitmap(IWICBitmap* bitmap, UINT dpi);
    void discard();
    void resize(UINT width, UINT height);
    void setDpi(UINT dpi);
    bool ready() const { return rt_ != nullptr; }
    // Окно есть, но его не видно: экран заблокирован или погас. Рисовать туда незачем.
    bool occluded() const {
        return windowTarget_ && (windowTarget_->CheckWindowState() & D2D1_WINDOW_STATE_OCCLUDED) != 0;
    }

    void begin(const D2D1_COLOR_F& clear);
    // false значит цель потерялась и надо пересоздать
    bool end();

    D2D1_SIZE_F size() const;
    float dp(float value) const { return value * scale_; }

    // фигуры
    void rect(D2D1_RECT_F r, const D2D1_COLOR_F& color);
    void round(D2D1_RECT_F r, float radius, const D2D1_COLOR_F& color);
    void roundBorder(D2D1_RECT_F r, float radius, const D2D1_COLOR_F& color, float width = 1.0f);
    void roundGradient(D2D1_RECT_F r, float radius, const D2D1_COLOR_F& from, const D2D1_COLOR_F& to,
                       Grad dir = Grad::Horizontal);
    // рамка с переливом: светлая сверху и растворяется книзу, от этого край выглядит стеклянным
    void roundBorderGradient(D2D1_RECT_F r, float radius, const D2D1_COLOR_F& from, const D2D1_COLOR_F& to,
                             float width = 1.0f, Grad dir = Grad::Vertical);
    // Мягкая тень под фигурой. Настоящего размытия у ID2D1HwndRenderTarget нет, поэтому
    // складываем несколько скругленных прямоугольников с убывающей прозрачностью.
    void shadow(D2D1_RECT_F r, float radius, float spread, float opacity, float dy = 0.f);
    void circle(D2D1_POINT_2F center, float radius, const D2D1_COLOR_F& color);
    void circleGradient(D2D1_POINT_2F center, float radius, const D2D1_COLOR_F& from, const D2D1_COLOR_F& to);
    void ring(D2D1_POINT_2F center, float radius, const D2D1_COLOR_F& color, float width = 1.0f);
    void arc(D2D1_POINT_2F center, float radius, float startDegrees, float sweepDegrees,
             const D2D1_COLOR_F& color, float width);
    void line(D2D1_POINT_2F a, D2D1_POINT_2F b, const D2D1_COLOR_F& color, float width = 1.0f);
    void glow(D2D1_POINT_2F center, float radius, const D2D1_COLOR_F& color, float strength);
    // Локальная плоскость объёмного объекта. Дуги и дорожки остаются кешируемыми.
    void pushTransform(const D2D1_MATRIX_3X2_F& transform);
    void popTransform();

    // текст
    void text(const std::wstring& s, Font font, D2D1_RECT_F r, const D2D1_COLOR_F& color,
              Align align = Align::Left, VAlign valign = VAlign::Top);
    void text(const std::string& utf8, Font font, D2D1_RECT_F r, const D2D1_COLOR_F& color,
              Align align = Align::Left, VAlign valign = VAlign::Top);
    // цветные эмодзи, размер подбираем под высоту
    void emoji(const std::string& utf8, D2D1_POINT_2F center, float size);
    D2D1_SIZE_F measure(const std::wstring& s, Font font, float maxWidth);

    // полупрозрачный слой: им гасим содержимое при смене вкладки
    // bounds ограничивает область слоя: на весь экран d2d каждый кадр заводит целую копию
    // поверхности, и на переходе между вкладками из-за этого терялись кадры
    void pushOpacity(float opacity, D2D1_RECT_F bounds);
    void popOpacity();

    // прокрутка и обрезка
    void pushClip(D2D1_RECT_F r);
    void popClip();
    void offset(float dx, float dy);
    void resetOffset();
    bool visible(D2D1_RECT_F r) const;
    D2D1_RECT_F clipBounds() const;

private:
    struct LayoutKey {
        std::wstring text;
        Font font;
        float width;
        float height;
        Align align;
        VAlign valign;
        float fontSize = 0.f;
        bool trim = true;

        bool operator==(const LayoutKey&) const = default;
    };
    struct LayoutHash {
        size_t operator()(const LayoutKey& key) const;
    };
    struct LayoutEntry {
        ComPtr<IDWriteTextLayout> layout;
        D2D1_SIZE_F size;
        std::list<LayoutKey>::iterator recent;
    };
    struct Gradient {
        D2D1_COLOR_F from;
        D2D1_COLOR_F to;
        ComPtr<ID2D1LinearGradientBrush> brush;
    };
    struct Glow {
        D2D1_COLOR_F color;
        ComPtr<ID2D1RadialGradientBrush> brush;
    };
    struct Arc {
        float sweep;   // радиус в ключ не входит: путь единичный, размер задает матрица
        ComPtr<ID2D1PathGeometry> path;
    };

    IDWriteTextFormat* format(Font font) const;
    bool prepare(UINT dpi);
    bool makeFonts();
    LayoutEntry* layout(const std::wstring& s, Font font, float width, float height,
                        Align align, VAlign valign, bool trim, float fontSize = 0.f);
    ID2D1LinearGradientBrush* gradient(const D2D1_COLOR_F& from, const D2D1_COLOR_F& to);

    ComPtr<ID2D1Factory> d2d_;
    ComPtr<IDWriteFactory> dwrite_;
    ComPtr<ID2D1RenderTarget> rt_;
    ComPtr<ID2D1HwndRenderTarget> windowTarget_;
    ComPtr<ID2D1SolidColorBrush> brush_;
    ComPtr<IDWriteTextFormat> fonts_[(int)Font::Count];
    ComPtr<IDWriteInlineObject> ellipsis_[(int)Font::Count];
    ComPtr<ID2D1StrokeStyle> roundStroke_;
    ComPtr<ID2D1Layer> layer_;
    std::list<LayoutKey> recentLayouts_;
    std::unordered_map<LayoutKey, LayoutEntry, LayoutHash> layouts_;
    std::vector<Gradient> gradients_;
    std::vector<Glow> glows_;
    std::vector<Arc> arcs_;
    std::vector<D2D1_RECT_F> clips_;
    std::vector<D2D1_MATRIX_3X2_F> transforms_;

    HWND hwnd_ = nullptr;
    bool fontsReady_ = false;
    float scale_ = 1.0f;
    int clipDepth_ = 0;
    int layerDepth_ = 0;
    float dx_ = 0.f;
    float dy_ = 0.f;
};
