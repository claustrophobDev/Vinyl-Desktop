#pragma once

#include "ui/views/ViewContext.h"

// Список серверов: автовыбор, группы по подпискам и добавленные руками.
class ServersView {
public:
    float draw(ViewContext& c, D2D1_RECT_F area);
    void invalidate() { dirty_ = true; }

private:
    void prepare(const ViewContext& c);
    bool dirty_ = true;
    ServerSort sort_ = ServerSort::Default;
    std::wstring search_;
    std::map<std::string, std::vector<size_t>> groups_;
    std::vector<size_t> manual_;
    size_t found_ = 0;
    void drawRow(ViewContext& c, D2D1_RECT_F r, const Server& server, int index, bool selected, int ping);
    void drawEmpty(ViewContext& c, D2D1_RECT_F area);
    // sub пустой у группы "добавлены вручную": у неё нет ни меню, ни обновления
    float drawGroupHeader(ViewContext& c, D2D1_RECT_F area, float y, const std::wstring& title,
                          const std::wstring& info, int subIndex, const Subscription* sub = nullptr,
                          D2D1_COLOR_F infoColor = theme::textMuted);
};
