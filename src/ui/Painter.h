#pragma once

#include <windows.h>
#include <d2d1_3.h>
#include <d3d11.h>
#include <dwrite.h>
#include <dxgi1_3.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <cstdint>
#include <string>
#include <list>
#include <unordered_map>
#include <vector>

using Microsoft::WRL::ComPtr;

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

// Спрайт — одна из заготовленных картинок: мягкая точка, свечение, снежинка-кристалл.
enum class Sprite { Dot, Glow, Crystal, Petal };
struct SpriteDraw {
    D2D1_POINT_2F center;
    float width = 0.f;     // полный размер, а не радиус
    float height = 0.f;
    float angle = 0.f;     // градусы, вокруг центра
    D2D1_COLOR_F color{};  // у свечения прозрачность — его сила
};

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
    // Окно есть, но его не видно: экран заблокирован, погас или окно целиком закрыто.
    // Рисовать туда незачем.
    bool occluded() const;

    // Кадры по развёрткам монитора: окно выводит их через swap chain DXGI и само
    // выбирает, через сколько развёрток показать кадр. false — старая цель Direct2D
    // (удалённый стол со старым драйвером): там темп держит таймер окна.
    bool paced() const { return swapChain_ != nullptr; }
    // Чем рисуем — для журнала и отчёта: видеокарта, процессор (WARP) или старая цель.
    enum class Backend { None, Hardware, Software, Legacy };
    Backend backend() const { return backend_; }
    // Следующий кадр покажется через столько развёрток (1–4): 1 — частота монитора,
    // 2 — половина и так далее. Ровный темп без таймера Windows.
    void setSyncInterval(UINT interval) { syncInterval_ = interval < 1 ? 1 : interval > 4 ? 4 : interval; }
    // Ждём, пока в очереди освободится место под кадр: не больше одного кадра вперёд,
    // иначе отклик на мышь отстаёт на несколько кадров.
    void waitFrame();
    // То же, но не дольше timeout мс; true — место есть (или ждать нечего).
    bool tryFrame(DWORD timeout);
    // Объект ожидания swap chain: сигналит, когда под кадр освободилось место.
    // Его ждёт главный цикл программы вместе с вводом.
    HANDLE frameWaitable() const { return frameWait_; }

    void begin(const D2D1_COLOR_F& clear);
    // false значит цель потерялась и надо пересоздать
    bool end();
    bool presentDeferred() const { return presentDeferred_; }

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
    // Замкнутая плавная фигура: между точками — кривые через середины сторон, углов нет.
    // Заливка сверху вниз от from к to. Снежные шапки и сугробы: стоят на месте, поэтому
    // геометрия берётся из кеша, а не строится каждый кадр.
    void smoothShape(const std::vector<D2D1_POINT_2F>& points, const D2D1_COLOR_F& from, const D2D1_COLOR_F& to);
    // Сотни одинаковых мелочей — снежинки, звёзды, угольки — одним вызовом видеокарты,
    // а не сотней фигур. На старых Windows без пакетов спрайтов рисуем по одному.
    void sprites(Sprite kind, const std::vector<SpriteDraw>& items);
    bool artwork(int resource, D2D1_RECT_F bounds, float opacity = 1.f);
    // Кеш почти неподвижного слоя: холмы, дерево, сугробы. Рисуем его в отдельную
    // картинку один раз и дальше кладём одним вызовом. key — от чего слой зависит
    // (размер, масштаб); пока он тот же, перерисовывать не надо.
    // cacheBegin: true — рисуйте слой сейчас и закончите cacheEnd(); false — он готов.
    bool cacheBegin(int slot, uint64_t key);
    void cacheEnd();
    void cacheDraw(int slot);
    // Локальная плоскость объёмного объекта. Дуги и дорожки остаются кешируемыми.
    void pushTransform(const D2D1_MATRIX_3X2_F& transform);
    void popTransform();

    // текст
    void text(const std::wstring& s, Font font, D2D1_RECT_F r, const D2D1_COLOR_F& color,
              Align align = Align::Left, VAlign valign = VAlign::Top);
    void text(const std::string& utf8, Font font, D2D1_RECT_F r, const D2D1_COLOR_F& color,
              Align align = Align::Left, VAlign valign = VAlign::Top);
    // Абзац с переносом по словам: объяснения ошибок и диалоги в одну строку не влезают.
    // Возвращает высоту, которую текст занял.
    float paragraph(const std::wstring& s, Font font, D2D1_RECT_F r, const D2D1_COLOR_F& color,
                    Align align = Align::Left);
    float paragraphHeight(const std::wstring& s, Font font, float width);
    // цветные эмодзи, размер подбираем под высоту
    void emoji(const std::string& utf8, D2D1_POINT_2F center, float size);
    // QR-код квадратом внутри r: модуль целого числа пикселей, без сглаживания,
    // с белой тихой зоной в четыре модуля. Возвращает занятый квадрат.
    D2D1_RECT_F qrCode(const std::vector<uint8_t>& modules, int size, D2D1_RECT_F r);
    D2D1_SIZE_F measure(const std::wstring& s, Font font, float maxWidth);
    size_t textPosition(const std::wstring& s, Font font, float x);

    // полупрозрачный слой: им гасим содержимое при смене вкладки
    // bounds ограничивает область слоя: на весь экран d2d каждый кадр заводит целую копию
    // поверхности, и на переходе между вкладками из-за этого терялись кадры
    void pushOpacity(float opacity, D2D1_RECT_F bounds, float radius = 0.f);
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
        bool wrap = false;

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
    struct Shape {
        std::vector<D2D1_POINT_2F> points;
        ComPtr<ID2D1PathGeometry> path;
        float top = 0.f, bottom = 0.f;
    };

    struct Cache {
        uint64_t key = 0;
        D2D1_SIZE_F size{};
        ComPtr<ID2D1BitmapRenderTarget> target;
        ComPtr<ID2D1Bitmap> bitmap;
        bool valid = false;
    };
    static constexpr int kCaches = 4;

    IDWriteTextFormat* format(Font font) const;
    bool prepare(UINT dpi);
    bool makeFonts();
    bool createSwapChain(HWND hwnd);
    bool bindTarget();
    bool makeSpriteSheet();
    D2D1_RECT_U spriteCell(Sprite kind, float size) const;
    LayoutEntry* layout(const std::wstring& s, Font font, float width, float height,
                        Align align, VAlign valign, bool trim, float fontSize = 0.f, bool wrap = false);
    ID2D1LinearGradientBrush* gradient(const D2D1_COLOR_F& from, const D2D1_COLOR_F& to);

    ComPtr<ID2D1Factory1> d2d_;
    ComPtr<IDWriteFactory> dwrite_;
    ComPtr<ID2D1RenderTarget> rt_;
    ComPtr<ID2D1HwndRenderTarget> windowTarget_;   // запасной путь без DXGI
    // основной путь: Direct3D 11, swap chain с переворотом буферов и контекст Direct2D
    ComPtr<ID3D11Device> d3d_;
    ComPtr<IDXGISwapChain1> swapChain_;
    ComPtr<ID2D1Device> device_;
    ComPtr<ID2D1DeviceContext> context_;
    ComPtr<ID2D1DeviceContext3> context3_;         // пакеты спрайтов, Windows 10 1703+
    ComPtr<ID2D1Bitmap1> target_;
    HANDLE frameWait_ = nullptr;
    UINT syncInterval_ = 1;
    Backend backend_ = Backend::None;
    mutable bool occludedNow_ = false;
    bool presentDeferred_ = false;
    // спрайты: один лист заготовок и пакет под него
    ComPtr<ID2D1Bitmap> spriteSheet_;
    ComPtr<ID2D1SpriteBatch> spriteBatch_;
    std::vector<D2D1_RECT_F> spriteRects_;
    std::vector<D2D1_RECT_U> spriteSources_;
    std::vector<D2D1_COLOR_F> spriteColors_;
    std::vector<D2D1_MATRIX_3X2_F> spriteTransforms_;
    // кеши неподвижных слоёв и цель, куда вернуться после рисования в кеш
    Cache caches_[kCaches];
    ComPtr<ID2D1RenderTarget> cacheParent_;
    int cacheSlot_ = -1;
    ComPtr<ID2D1SolidColorBrush> brush_;
    ComPtr<IDWriteTextFormat> fonts_[(int)Font::Count];
    ComPtr<IDWriteInlineObject> ellipsis_[(int)Font::Count];
    ComPtr<ID2D1StrokeStyle> roundStroke_;
    std::vector<ComPtr<ID2D1Layer>> layers_;
    std::list<LayoutKey> recentLayouts_;
    std::unordered_map<LayoutKey, LayoutEntry, LayoutHash> layouts_;
    std::vector<Gradient> gradients_;
    std::vector<Glow> glows_;
    std::vector<Arc> arcs_;
    std::vector<Shape> shapes_;
    std::vector<D2D1_RECT_F> clips_;
    std::vector<D2D1_MATRIX_3X2_F> transforms_;
    std::unordered_map<int, ComPtr<ID2D1Bitmap>> artwork_;
    ComPtr<IWICImagingFactory> wic_;
    // последний нарисованный QR: в окне он один, и строить картинку каждый кадр незачем
    std::vector<uint8_t> qrModules_;
    ComPtr<ID2D1Bitmap> qrBitmap_;

    HWND hwnd_ = nullptr;
    bool fontsReady_ = false;
    float scale_ = 1.0f;
    int clipDepth_ = 0;
    int layerDepth_ = 0;
    float dx_ = 0.f;
    float dy_ = 0.f;
};
