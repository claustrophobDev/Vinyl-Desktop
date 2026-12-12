#include "ui/CommandPalette.h"

#include <algorithm>

#include "core/Text.h"
#include "ui/Actions.h"
#include "ui/DesktopShell.h"
#include "ui/Theme.h"

namespace {

std::wstring lowered(std::wstring value) {
    if (!value.empty()) CharLowerBuffW(value.data(), static_cast<DWORD>(value.size()));
    return value;
}

} // namespace

void CommandPalette::open() {
    input_.open(L"", 128, true);
    input_.wake(GetTickCount64());
    selected_ = 0;
}

void CommandPalette::close() {
    input_.close();
    items_.clear();
}

void CommandPalette::rebuild(const AppState& state, bool stream) {
    const auto query = lowered(text::wide(text::trim(text::narrow(input_.value()))));
    const auto previous = selected_ >= 0 && selected_ < static_cast<int>(items_.size())
        ? items_[selected_].title : std::wstring();
    items_.clear();
    const auto add = [&](int action, const std::wstring& title, const wchar_t* kind,
                         const wchar_t* aliases, const std::string& serverId = {}) {
        if (items_.size() >= kVisible) return;
        if (!query.empty() && lowered(title + L" " + aliases).find(query) == std::wstring::npos) return;
        items_.push_back({action, serverId, title, kind});
    };
    add(ActConnect, L"Подключить или отключить VPN", L"Действие", L"сеть vpn соединение");
    add(ActMiniMode, L"Открыть мини-плеер", L"Окно", L"мини mini");
    add(ActStreamToggle, stream ? L"Выключить режим стрима" : L"Включить режим стрима", L"Приватность", L"стрим stream");
    add(ActToolsWifi, L"Автоподключение по Wi-Fi", L"Сеть", L"вайфай wifi");
    if (!stream) add(ActRunOnce, L"Запуск с VPN", L"Действие", L"приложение программа exe");
    if (!query.empty()) {
        add(ActAutoSelect, L"Автовыбор сервера", L"Сервер", L"auto");
        for (const auto& server : state.servers) {
            if (items_.size() >= kVisible) break;
            if (!server.unsupported.empty()) continue;
            add(ActNone, text::wide(server.name.empty() ? server.host : server.name), L"Сервер", L"", server.id);
        }
        for (int i = 0; i < theme::paletteCount(); ++i)
            add(ActThemeBase + i, theme::palette(i).title, L"Тема", L"тема темы оформление theme");
        add(ActDiagnostics, L"Диагностика", L"Вкладка", L"diagnostics");
        add(tabAction(Tab::Servers), L"Серверы", L"Вкладка", L"servers");
        add(tabAction(Tab::Routes), L"Маршруты", L"Вкладка", L"routes");
        add(tabAction(Tab::Connections), L"Трафик", L"Вкладка", L"traffic");
        add(tabAction(Tab::Tools), L"Инструменты", L"Вкладка", L"tools");
        add(tabAction(Tab::Settings), L"Настройки", L"Вкладка", L"settings");
    }
    const auto match = std::find_if(items_.begin(), items_.end(), [&](const auto& item) { return item.title == previous; });
    selected_ = match == items_.end() ? 0 : static_cast<int>(match - items_.begin());
}

void CommandPalette::move(int delta) {
    if (!items_.empty()) {
        const int count = static_cast<int>(items_.size());
        selected_ = (selected_ + count + delta) % count;
    }
}

const SearchCommand* CommandPalette::result(int index) const {
    return index >= 0 && index < static_cast<int>(items_.size()) ? &items_[index] : nullptr;
}

void CommandPalette::mouse(Painter& painter, float x) {
    input_.placeCaret(w::caretAt(painter, field_, input_.value(), input_.state().scrollX, x));
    input_.wake(GetTickCount64());
}

void CommandPalette::draw(Ui& ui, D2D1_RECT_F area) {
    auto& p = *ui.p;
    ui.reset();
    p.rect(area, w::alpha(theme::shade, .72f));
    ui.zone(area, ActCommandBackdrop);

    const float width = std::min(area.right - area.left - p.dp(32.f), p.dp(590.f));
    const float left = (area.left + area.right - width) * .5f;
    const float top = area.top + p.dp(25.f);
    const float row = p.dp(43.f);
    const float pad = p.dp(15.f);
    const float height = p.dp(115.f) + row * std::max<size_t>(items_.size(), 1);
    const auto box = D2D1::RectF(left, top, left + width, top + height);
    w::surface(p, box, p.dp(21.f), theme::surfaceHigh, theme::surface,
               w::alpha(theme::accentBright, .25f), p.dp(18.f), .45f);
    field_ = D2D1::RectF(box.left + pad, box.top + pad, box.right - pad, box.top + p.dp(62.f));
    const float room = field_.right - field_.left - p.dp(32.f);
    const float caret = p.measure(input_.value().substr(0, input_.state().caret), Font::BodyLarge, 10000.f).width;
    input_.setScrollX(std::max(0.f, caret - room));
    w::field(ui, field_, L"Команда или имя сервера", input_.value(), ActCommandField, &input_.state());
    float y = field_.bottom + p.dp(10.f);
    for (int i = 0; i < static_cast<int>(items_.size()); ++i) {
        const auto r = D2D1::RectF(field_.left, y, field_.right, y + row - p.dp(3.f));
        const bool hot = i == selected_ || ui.isHot(ActCommandResult + i);
        if (hot) p.round(r, p.dp(9.f), theme::accentSoft());
        p.text(items_[i].title, Font::BodyLarge,
               D2D1::RectF(r.left + p.dp(10.f), r.top, r.right - p.dp(100.f), r.bottom),
               theme::text, Align::Left, VAlign::Middle);
        p.text(items_[i].kind, Font::LabelMedium,
               D2D1::RectF(r.right - p.dp(91.f), r.top, r.right - p.dp(10.f), r.bottom),
               theme::textMuted, Align::Right, VAlign::Middle);
        ui.zone(r, ActCommandResult + i);
        y += row;
    }
    if (items_.empty()) {
        p.text(L"Ничего не найдено", Font::BodyMedium, D2D1::RectF(field_.left, y, field_.right, y + row),
               theme::textMuted, Align::Center, VAlign::Middle);
    }
    p.text(L"↑ ↓  Выбор     Enter  Выполнить     Esc  Закрыть", Font::LabelSmall,
           D2D1::RectF(field_.left, box.bottom - p.dp(34.f), field_.right, box.bottom - p.dp(10.f)), theme::textMuted,
           Align::Left, VAlign::Middle);
}
