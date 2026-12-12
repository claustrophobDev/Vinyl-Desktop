#pragma once

#include "ui/Widgets.h"

class SupportView {
public:
    static constexpr int assetCount = 3;

    static bool isAction(int id);
    static void drawButton(Ui& ui, D2D1_RECT_F bounds, bool compact = false);

    bool visible() const { return visible_; }
    void open();
    void close() { visible_ = false; }
    void click(int id, HWND owner);
    void draw(Ui& ui, D2D1_RECT_F area) const;

private:
    enum class Copy { Ready, Done, Failed };
    int selected_ = 0;
    bool visible_ = false;
    Copy copy_ = Copy::Ready;
};
