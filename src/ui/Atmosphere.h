#pragma once

#include <cstdint>
#include <memory>

#include "ui/Painter.h"
#include "ui/Theme.h"

// Живой фон темы вокруг экранов: небо, погода, украшение заголовка. Окно держит одну
// сцену на активную тему и рисует её слоями: фон — за панелью и карточками, передний
// план — поверх содержимого, но под диалогами и сообщениями. Ни одна часть не ловит мышь.
// Новая тема со своей атмосферой — новый наследник Scene и строчка в make().
namespace atmosphere {

class Scene {
public:
    virtual ~Scene() = default;
    // dt — секунды с прошлого кадра, pointerX — курсор от -1 до 1 по ширине окна.
    // motion=false — всё замирает на месте, часы сцены стоят.
    virtual void update(float dt, D2D1_SIZE_F size, float scale, float pointerX, bool motion) = 0;
    // За панелью и карточками. state — цвет состояния подключения, glow — насколько
    // разгорелось подключение (0..1). live — сцена движется: без движения то, что
    // имеет смысл только в полёте (падающий снег, летучие мыши), не рисуется.
    virtual void drawBack(Painter& p, D2D1_SIZE_F size, const D2D1_COLOR_F& state, float glow, bool live) const = 0;
    // Поверх содержимого: редкие ближние частицы.
    virtual void drawFront(Painter& p, D2D1_SIZE_F size, bool live) const = 0;
    // Украшение заголовка окна между подписью и кнопками.
    virtual void drawTitle(Painter& p, float left, float right, float top, float scale) const = 0;
    virtual float time() const = 0;
};

// Сцена для атмосферы темы; у темы без атмосферы — пусто.
std::unique_ptr<Scene> make(theme::Atmosphere kind);

// Атмосфера в миниатюре на плитке темы в настройках: back — под окном-образцом,
// front — поверх него. r — область миниатюры, time — часы живой сцены окна.
void previewBack(Painter& p, D2D1_RECT_F r, const theme::Palette& palette);
void previewFront(Painter& p, D2D1_RECT_F r, const theme::Palette& palette, float time);

// Детерминированный шум 0..1: звёзды, сугробы и надгробия стоят на своих местах
// от кадра к кадру и от запуска к запуску.
float hash(uint32_t n);

} // namespace atmosphere
