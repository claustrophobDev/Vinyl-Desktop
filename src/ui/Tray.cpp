#include "ui/Tray.h"

#include <shellapi.h>
#include <utility>

#include "core/Text.h"

namespace tray {
namespace {

constexpr UINT kIconId = 1;
constexpr UINT kOpen = 100, kToggle = 101, kServers = 102, kExit = 103, kServerBase = 200;

UINT taskbarCreated() {
    static const UINT message = RegisterWindowMessageW(L"TaskbarCreated");
    return message;
}

} // namespace

Menu makeMenu(const AppState& state, const std::map<std::string, int>& pings,
              bool on, bool busy, const Server* picked) {
    Menu out;
    out.toggleLabel = busy ? L"Подождите…" : on ? L"Отключить" : L"Подключить";
    out.toggleEnabled = (picked != nullptr || on) && !busy;
    if (picked) out.fallbackServer = L"Сервер: " + text::wide(picked->name);
    out.servers.push_back({ kAutoServerId, L"Автовыбор", state.selectedId == kAutoServerId });
    std::vector<size_t> indexes(state.servers.size());
    for (size_t i = 0; i < indexes.size(); ++i) indexes[i] = i;
    sortServers(state.servers, indexes, ServerSort::Ping, pings, state.favorites);
    for (size_t i : indexes) {
        if (out.servers.size() >= 9) break;
        const Server& server = state.servers[i];
        if (!server.unsupported.empty()) continue;
        std::wstring label = text::wide(server.flag.empty() ? server.name : server.flag + " " + server.name);
        const auto ping = pings.find(server.id);
        if (ping != pings.end() && ping->second > 0) label += L"   " + std::to_wstring(ping->second) + L" мс";
        out.servers.push_back({ server.id, std::move(label), state.selectedId == server.id });
    }
    return out;
}

Icon::~Icon() { remove(); }

void Icon::install(HWND owner, HINSTANCE instance, UINT callbackMessage,
                   MenuProvider menu, CommandHandler command) {
    remove();
    owner_ = owner;
    instance_ = instance;
    callbackMessage_ = callbackMessage;
    menu_ = std::move(menu);
    command_ = std::move(command);
    add();
}

void Icon::add() {
    if (added_ || !owner_) return;
    NOTIFYICONDATAW data = {};
    data.cbSize = sizeof(data);
    data.hWnd = owner_;
    data.uID = kIconId;
    data.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    data.uCallbackMessage = callbackMessage_;
    data.hIcon = LoadIconW(instance_, MAKEINTRESOURCEW(1));
    wcsncpy_s(data.szTip, tip_.c_str(), _TRUNCATE);
    added_ = Shell_NotifyIconW(NIM_ADD, &data) == TRUE;
}

void Icon::remove() {
    if (!added_) return;
    NOTIFYICONDATAW data = {};
    data.cbSize = sizeof(data);
    data.hWnd = owner_;
    data.uID = kIconId;
    Shell_NotifyIconW(NIM_DELETE, &data);
    added_ = false;
}

void Icon::setTip(const std::wstring& text) {
    tip_ = text;
    if (!added_) return;
    NOTIFYICONDATAW data = {};
    data.cbSize = sizeof(data);
    data.hWnd = owner_;
    data.uID = kIconId;
    data.uFlags = NIF_TIP;
    wcsncpy_s(data.szTip, tip_.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &data);
}

void Icon::notify(const std::wstring& title, const std::wstring& text) {
    // Видимое окно уже показывает состояние: вторая подсказка только отвлекает.
    if (!added_ || (IsWindowVisible(owner_) && !IsIconic(owner_))) return;
    NOTIFYICONDATAW data = {};
    data.cbSize = sizeof(data);
    data.hWnd = owner_;
    data.uID = kIconId;
    data.uFlags = NIF_INFO;
    data.dwInfoFlags = NIIF_NONE;
    wcsncpy_s(data.szInfoTitle, title.c_str(), _TRUNCATE);
    wcsncpy_s(data.szInfo, text.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &data);
}

bool Icon::handleMessage(UINT message, LPARAM parameter) {
    if (!owner_) return false;
    if (message == taskbarCreated()) {
        // Explorer теряет все иконки после перезапуска; состояние окна при этом живо.
        added_ = false;
        add();
        return true;
    }
    if (message != callbackMessage_) return false;
    const UINT event = LOWORD(parameter);
    if ((event == WM_LBUTTONUP || event == WM_LBUTTONDBLCLK) && command_) command_({ Action::Open, {} });
    else if (event == WM_RBUTTONUP) showMenu();
    return true;
}

void Icon::showMenu() {
    if (!menu_ || !command_) return;
    const Menu state = menu_();
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, kOpen, L"Открыть Vinyl");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (state.toggleEnabled ? 0 : MF_GRAYED), kToggle, state.toggleLabel.c_str());

    HMENU servers = state.servers.size() > 1 ? CreatePopupMenu() : nullptr;
    if (servers) {
        for (size_t i = 0; i < state.servers.size(); ++i) {
            const ServerItem& server = state.servers[i];
            AppendMenuW(servers, MF_STRING | (server.selected ? MF_CHECKED : 0), kServerBase + i, server.label.c_str());
        }
        AppendMenuW(servers, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(servers, MF_STRING, kServers, L"Весь список…");
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(servers), L"Сервер");
    } else if (!state.fallbackServer.empty()) {
        AppendMenuW(menu, MF_STRING, kServers, state.fallbackServer.c_str());
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kExit, L"Выход");
    POINT point = {};
    GetCursorPos(&point);
    SetForegroundWindow(owner_);
    // Команду сопоставляем со снимком открытого меню: фоновое обновление подписки
    // не должно подменить сервер между показом строки и кликом по ней.
    const UINT selected = TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY,
                                        point.x, point.y, 0, owner_, nullptr);
    DestroyMenu(menu);
    PostMessageW(owner_, WM_NULL, 0, 0);
    switch (selected) {
    case kOpen: command_({ Action::Open, {} }); break;
    case kToggle: if (state.toggleEnabled) command_({ Action::Toggle, {} }); break;
    case kServers: command_({ Action::Servers, {} }); break;
    case kExit: command_({ Action::Exit, {} }); break;
    default:
        if (selected >= kServerBase && selected - kServerBase < state.servers.size()) {
            command_({ Action::SelectServer, state.servers[selected - kServerBase].id });
        }
        break;
    }
}

} // namespace tray
