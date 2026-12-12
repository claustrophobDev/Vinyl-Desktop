#pragma once

#include "ui/Widgets.h"

struct MiniStatus {
    std::wstring status;
    std::wstring server;
    std::wstring session;
    D2D1_COLOR_F tint;
    int latency = 0;
    float angle = 0.f;
    bool busy = false;
    bool connected = false;
    bool canLaunch = true;
};

void drawMini(Ui& ui, D2D1_RECT_F area, const MiniStatus& status);
