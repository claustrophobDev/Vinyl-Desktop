#pragma once

#include <array>

#include "ui/views/ViewContext.h"

class HomeView {
public:
    float draw(ViewContext& c, D2D1_RECT_F area);
    void sampleTraffic(long long down, long long up, unsigned long long second);
    void clearTraffic();

private:
    struct Status {
        D2D1_COLOR_F tint;
        std::wstring title;
        std::wstring detail;
    };

    static Status status(const ViewContext& c);
    void drawConnection(ViewContext& c, D2D1_RECT_F r);
    void drawServer(ViewContext& c, D2D1_RECT_F r, bool compact = false);
    void drawTraffic(ViewContext& c, D2D1_RECT_F r);
    bool drawBanner(ViewContext& c, D2D1_RECT_F r);

    static constexpr int kHistory = 46;
    std::array<long long, kHistory> down_{};
    std::array<long long, kHistory> up_{};
    unsigned long long second_ = 0;
};
