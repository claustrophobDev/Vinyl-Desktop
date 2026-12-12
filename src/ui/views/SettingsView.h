#pragma once

#include <array>

#include "ui/views/ViewContext.h"

// Настройки: подключение, оформление, DNS, журнал ядра и подвал.
class SettingsView {
public:
    float draw(ViewContext& c, D2D1_RECT_F area);
    // насколько далеко прокручивается журнал при текущем размере окна
    float logMax() const { return logMax_; }
    static constexpr int sectionCount = 6;
    float sectionOffset(int index) const { return sections_[index]; }

private:
    float logMax_ = 0.f;
    std::array<float, sectionCount> sections_{};
    float drawConnection(ViewContext& c, D2D1_RECT_F list, float y, float width);
    float drawAppearance(ViewContext& c, D2D1_RECT_F list, float y, float width);
    float drawDns(ViewContext& c, D2D1_RECT_F list, float y, float width);
    float drawBackup(ViewContext& c, D2D1_RECT_F list, float y, float width);
    float drawLog(ViewContext& c, D2D1_RECT_F list, float y, float width);
    float drawFooter(ViewContext& c, D2D1_RECT_F list, float y, float width);
};
