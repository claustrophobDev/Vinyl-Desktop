#pragma once

#include <windows.h>

#include <string>

#include "ui/Widgets.h"

// Своё поле ввода. Системный EDIT не используем: он рисуется мимо Direct2D, мигает
// при перерисовке и лезет прямоугольником поверх скругленного поля.
//
// Здесь только текст, каретка и выделение. Ни окна, ни модели: куда девать набранное,
// решает тот, кто поле открыл. Поэтому правки можно гонять тестами без окна.
class TextInput {
public:
    // Ignored - клавишу не наша, пускаем дальше по обработчикам окна.
    // Commit и Cancel окно разбирает само: enter и escape значат разное для разных полей.
    enum class Key { Ignored, Handled, Commit, Cancel };

    // limit бережет от вставки романа в однострочное поле,
    // singleLine заменяет переводы строк пробелами при вставке из буфера
    void open(const std::wstring& value, size_t limit, bool singleLine);
    void close();
    bool active() const { return active_; }

    const std::wstring& value() const { return value_; }
    const w::FieldEdit& state() const { return state_; }
    // текст не влезает в поле и уехал влево - считает разметка, ей видны ширины
    void setScrollX(float x) { state_.scrollX = x; }

    // Растет на каждую правку текста. Окну это нужно, чтобы отличить набор от
    // хождения кареткой: поиск применяется по мере набора, а от стрелок список дергаться
    // не должен.
    unsigned revision() const { return revision_; }

    // мигание каретки: true если картинка изменилась и надо перерисовать
    bool blink(ULONGLONG nowMs);
    // любая активность возвращает каретку в видимое состояние
    void wake(ULONGLONG nowMs);

    void insert(const std::wstring& piece);
    void moveCaret(int delta, bool select);
    void selectAll();
    // ткнули мышью: каретка туда, выделение снимаем
    void placeCaret(size_t position);

    // ctrl и shift передает вызывающий: поле не спрашивает состояние клавиатуры само,
    // иначе его не проверить. owner нужен только буферу обмена, в тестах сойдет nullptr.
    Key key(WPARAM virtualKey, bool ctrl, bool shift, HWND owner);

private:
    void deleteSelection();
    void dropSelection();

    std::wstring value_;
    w::FieldEdit state_;
    size_t limit_ = 512;
    bool singleLine_ = true;
    bool active_ = false;
    unsigned revision_ = 0;
    ULONGLONG caretSince_ = 0;
};
