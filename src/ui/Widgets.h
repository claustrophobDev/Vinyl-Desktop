#pragma once

#include <string>
#include <vector>
#include <unordered_map>

#include "ui/Painter.h"

// дерева виджетов нет, рисуем все заново каждый кадр и попутно запоминаем куда можно кликнуть
struct Zone {
    D2D1_RECT_F rect;
    int id;
};

struct Ui {
    Painter* p = nullptr;
    std::vector<Zone> zones;
    int hot = -1;        // под мышкой
    int pressed = -1;    // зажата кнопка мыши
    float offsetY = 0.f; // сдвиг прокрутки, чтобы зоны считались по экрану
    bool needsFrame = false;

    bool animate(float dt, bool enabled);
    float hoverAmount(int id) const;
    float transition(int id, float target);

    void reset() { zones.clear(); }
    void zone(D2D1_RECT_F r, int id);
    bool isHot(int id) const { return hot == id && id >= 0; }
    bool isPressed(int id) const { return pressed == id && id >= 0; }
    // последняя подходящая зона выигрывает: то что нарисовано позже, лежит сверху
    int hitTest(float x, float y) const;
private:
    std::unordered_map<int, float> hover_;
    std::unordered_map<int, float> values_;
    float dt_ = 0.f;
    bool animations_ = true;
};

// иконки из системного шрифта Segoe MDL2 Assets
namespace glyph {
inline const wchar_t* add        = L"\xE710";
inline const wchar_t* close      = L"\xE711";
inline const wchar_t* settings   = L"\xE713";
inline const wchar_t* more       = L"\xE712";
inline const wchar_t* search     = L"\xE721";
inline const wchar_t* refresh    = L"\xE72C";
inline const wchar_t* check      = L"\xE73E";
inline const wchar_t* trash      = L"\xE74D";
inline const wchar_t* globe      = L"\xE774";
inline const wchar_t* power      = L"\xE7E8";
inline const wchar_t* chevron    = L"\xE76C";
inline const wchar_t* down       = L"\xE70D";
inline const wchar_t* up         = L"\xE70E";
inline const wchar_t* copy       = L"\xE8C8";
inline const wchar_t* routes     = L"\xE8AB";
inline const wchar_t* list       = L"\xE968";
inline const wchar_t* play       = L"\xE768";
inline const wchar_t* bolt       = L"\xE945";
inline const wchar_t* download   = L"\xE896";
inline const wchar_t* upload     = L"\xE898";
inline const wchar_t* shield     = L"\xE83D";
inline const wchar_t* bank       = L"\xE825";
inline const wchar_t* apps       = L"\xECAA";
inline const wchar_t* folder     = L"\xE838";
inline const wchar_t* terminal   = L"\xE756";
inline const wchar_t* paste      = L"\xE77F";
inline const wchar_t* minimize   = L"\xE921";
inline const wchar_t* maximize   = L"\xE922";
inline const wchar_t* restore    = L"\xE923";
inline const wchar_t* pin        = L"\xE718";
inline const wchar_t* stopwatch  = L"\xE916";
inline const wchar_t* diagnostics = L"\xE9D9";
inline const wchar_t* computer   = L"\xE7F4";
inline const wchar_t* star       = L"\xE734";
inline const wchar_t* starFill   = L"\xE735";
inline const wchar_t* info       = L"\xE946";
inline const wchar_t* help       = L"\xE897";
inline const wchar_t* heart      = L"\xEB51";
inline const wchar_t* edit       = L"\xE70F";
inline const wchar_t* link       = L"\xE71B";
inline const wchar_t* warning    = L"\xE7BA";
} // namespace glyph

namespace w {

// размеры как в мобильной верстке
const float kCardRadius = 12.f;
const float kRowRadius = 10.f;
const float kFieldHeight = 48.f;
const float kAvatar = 44.f;

D2D1_COLOR_F alpha(const D2D1_COLOR_F& color, float a);
D2D1_RECT_F inset(D2D1_RECT_F r, float dx, float dy);
// t = 0 отдает первый цвет, 1 второй
D2D1_COLOR_F mix(const D2D1_COLOR_F& a, const D2D1_COLOR_F& b, float t);
// тень, заливка сверху вниз и светлая кромка - из этого собраны все карточки и кнопки
void surface(Painter& p, D2D1_RECT_F r, float radius, const D2D1_COLOR_F& top, const D2D1_COLOR_F& bottom,
             const D2D1_COLOR_F& edge, float shadowSpread, float shadowAlpha);

void card(Ui& ui, D2D1_RECT_F r);
// карточка на которую можно нажать, подсвечивается под мышкой
void cardButton(Ui& ui, D2D1_RECT_F r, int id, bool selected = false);

void screenHeader(Ui& ui, D2D1_RECT_F r, const std::wstring& title, const std::wstring& subtitle);
void sectionLabel(Ui& ui, D2D1_RECT_F r, const std::wstring& text);

bool circleButton(Ui& ui, D2D1_POINT_2F center, float radius, const wchar_t* icon, int id,
                  const D2D1_COLOR_F& tint, const D2D1_COLOR_F& background);
// Ширина кнопки под её содержимое. Раньше ширины стояли числами в разметке, и при
// длинном слове текст резался многоточием, а при коротком болтался в пустой таблетке.
float buttonWidth(Painter& p, const std::wstring& text, const wchar_t* icon, float height);
void primaryButton(Ui& ui, D2D1_RECT_F r, const std::wstring& text, const wchar_t* icon, int id, bool enabled = true);
void secondaryButton(Ui& ui, D2D1_RECT_F r, const std::wstring& text, const wchar_t* icon, int id);

void iconTile(Ui& ui, D2D1_RECT_F r, const wchar_t* icon, const D2D1_COLOR_F& tint);
void flagAvatar(Ui& ui, D2D1_POINT_2F center, float radius, const std::string& flag, bool dimmed);

float pingWidth(Painter& p, int ms);
void pingBadge(Ui& ui, D2D1_POINT_2F rightCenter, int ms);
float chipWidth(Painter& p, const std::wstring& text);
void chip(Ui& ui, D2D1_POINT_2F leftCenter, const std::wstring& text, const D2D1_COLOR_F& color);

void toggle(Ui& ui, D2D1_POINT_2F rightCenter, bool on, int id);
void checkCircle(Ui& ui, D2D1_POINT_2F center, bool checked);
void divider(Ui& ui, D2D1_RECT_F r);

// возвращает индекс на который нажали, или -1
void segmented(Ui& ui, D2D1_RECT_F r, const std::vector<std::wstring>& options, int selected, int baseId);

// Состояние ввода. Системный EDIT не используем: он рисуется мимо Direct2D,
// дерется с перерисовкой и лезет черным прямоугольником в скругленное поле.
struct FieldEdit {
    size_t caret = 0;
    size_t selFrom = 0;
    size_t selTo = 0;
    bool caretOn = true;
    float scrollX = 0.f;   // сдвиг текста, когда он не влезает
};

// edit не пустой - поле в фокусе, рисуем каретку и выделение
void field(Ui& ui, D2D1_RECT_F r, const std::wstring& placeholder, const std::wstring& value,
           int id, const FieldEdit* edit = nullptr);

// куда встанет каретка, если ткнуть мышью в точку x
size_t caretAt(Painter& p, D2D1_RECT_F r, const std::wstring& value, float scrollX, float x);

// полоска прокрутки справа
void scrollbar(Ui& ui, D2D1_RECT_F area, float contentHeight, float scroll);

} // namespace w
