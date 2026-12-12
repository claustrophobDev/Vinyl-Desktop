#pragma once

#include "data/Models.h"
#include "ui/TextInput.h"

struct SearchCommand {
    int action;
    std::string serverId;
    std::wstring title;
    std::wstring kind;
};

class CommandPalette {
public:
    static constexpr int kVisible = 6;

    bool visible() const { return input_.active(); }
    void open();
    void close();
    void rebuild(const AppState& state, bool stream);
    void draw(Ui& ui, D2D1_RECT_F area);
    void mouse(Painter& painter, float x);
    void move(int delta);
    TextInput& input() { return input_; }
    const SearchCommand* result(int index) const;
    int selected() const { return selected_; }

private:
    TextInput input_;
    D2D1_RECT_F field_{};
    std::vector<SearchCommand> items_;
    int selected_ = 0;
};
