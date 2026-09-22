#pragma once

#include "ui/views/ViewContext.h"

// Живые соединения: что куда идет прямо сейчас и мимо ли туннеля.
// Данные берем из того же опроса ядра, что и счетчики скорости.
class ConnectionsView {
public:
    float draw(ViewContext& c, D2D1_RECT_F area);

private:
    float drawSummary(ViewContext& c, D2D1_RECT_F list, float y, float width);
    float drawList(ViewContext& c, D2D1_RECT_F list, float y, float width);
    float drawEmpty(ViewContext& c, D2D1_RECT_F list, float y, float width, const wchar_t* text);
};
