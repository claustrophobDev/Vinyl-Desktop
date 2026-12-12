#include "ui/Tray.h"

#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>
#include <vector>

#include "core/Text.h"

namespace tray {
namespace {

constexpr UINT kIconId = 1;
constexpr UINT kOpen = 100, kToggle = 101, kServers = 102, kExit = 103, kServerBase = 200;
constexpr UINT kMini = 104, kRunOnce = 105, kWifi = 106, kStream = 107;

void appendServerItems(HMENU menu, const Menu& state) {
    for (size_t i = 0; i < state.servers.size(); ++i) {
        const auto& server = state.servers[i];
        AppendMenuW(menu, MF_STRING | (server.selected ? MF_CHECKED : 0), kServerBase + i, server.label.c_str());
    }
    if (!state.servers.empty()) AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kServers, state.fallbackServer.empty() ? L"Весь список…" : state.fallbackServer.c_str());
}

std::optional<Command> serverCommand(UINT selected, const Menu& state) {
    if (selected == kServers) return Command{Action::Servers, {}};
    if (selected >= kServerBase && selected - kServerBase < state.servers.size()) {
        return Command{Action::SelectServer, state.servers[selected - kServerBase].id};
    }
    return std::nullopt;
}

UINT taskbarCreated() {
    static const UINT message = RegisterWindowMessageW(L"TaskbarCreated");
    return message;
}

// Значок программы с меткой состояния в углу. Выключенный — бесцветный, как у
// любого неактивного клиента; включённый — свой цвет и зелёная точка.
HICON decorate(HICON base, int size, State state) {
    ICONINFO info = {};
    if (!base || !GetIconInfo(base, &info)) return nullptr;
    std::vector<unsigned> pixels(static_cast<size_t>(size) * size);
    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize = sizeof(bmi.bmiHeader);
    bmi.bmiHeader.biWidth = size;
    bmi.bmiHeader.biHeight = -size;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    HDC screen = GetDC(nullptr);
    const bool read = info.hbmColor && GetDIBits(screen, info.hbmColor, 0, size, pixels.data(), &bmi, DIB_RGB_COLORS) == size;
    if (info.hbmColor) DeleteObject(info.hbmColor);
    if (info.hbmMask) DeleteObject(info.hbmMask);
    if (!read) {
        ReleaseDC(nullptr, screen);
        return nullptr;
    }
    // У старых иконок без альфа-канала прозрачность в маске: тогда считаем всё непрозрачным.
    bool hasAlpha = false;
    for (unsigned px : pixels) if (px >> 24) { hasAlpha = true; break; }
    if (!hasAlpha) for (unsigned& px : pixels) px |= 0xFF000000u;

    auto channel = [](unsigned px, int shift) { return static_cast<float>((px >> shift) & 0xFF); };
    if (state == State::Off) {
        // серый и приглушённый: видно, что программа есть, но не работает
        for (unsigned& px : pixels) {
            const float a = channel(px, 24);
            const float l = (channel(px, 16) * .30f + channel(px, 8) * .59f + channel(px, 0) * .11f) * .72f;
            const unsigned v = static_cast<unsigned>(std::min(255.f, l));
            px = (static_cast<unsigned>(a) << 24) | (v << 16) | (v << 8) | v;
        }
    }
    if (state != State::Off) {
        const unsigned color = state == State::On ? 0x34D99C : state == State::Busy ? 0xFFB340 : 0xFF5C7A;
        const float radius = size * .23f;
        const float cx = size - radius - .5f, cy = size - radius - .5f;
        const float ring = std::max(1.f, size / 16.f);
        for (int y = 0; y < size; ++y) {
            for (int x = 0; x < size; ++x) {
                const float d = std::sqrt((x + .5f - cx) * (x + .5f - cx) + (y + .5f - cy) * (y + .5f - cy));
                // тёмная обводка отделяет точку от любого фона панели задач
                const float outer = std::clamp(radius + ring - d + .5f, 0.f, 1.f);
                const float inner = std::clamp(radius - d + .5f, 0.f, 1.f);
                if (outer <= 0.f) continue;
                unsigned& px = pixels[static_cast<size_t>(y) * size + x];
                const float srcR = inner * channel(color, 16) / 255.f, srcG = inner * channel(color, 8) / 255.f,
                            srcB = inner * channel(color, 0) / 255.f;
                const float srcA = outer;
                // premultiplied: точка поверх иконки
                const float dstA = channel(px, 24) / 255.f;
                const float outA = srcA + dstA * (1.f - srcA);
                auto blend = [&](float src, int shift) {
                    const float dst = channel(px, shift) / 255.f;
                    return outA > 0.f ? (src + dst * dstA * (1.f - srcA)) / outA : 0.f;
                };
                const unsigned r = static_cast<unsigned>(std::clamp(blend(srcR, 16), 0.f, 1.f) * 255.f);
                const unsigned g = static_cast<unsigned>(std::clamp(blend(srcG, 8), 0.f, 1.f) * 255.f);
                const unsigned b = static_cast<unsigned>(std::clamp(blend(srcB, 0), 0.f, 1.f) * 255.f);
                px = (static_cast<unsigned>(outA * 255.f) << 24) | (r << 16) | (g << 8) | b;
            }
        }
    }

    void* bits = nullptr;
    HBITMAP color = CreateDIBSection(screen, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, screen);
    if (!color || !bits) {
        if (color) DeleteObject(color);
        return nullptr;
    }
    memcpy(bits, pixels.data(), pixels.size() * sizeof(unsigned));
    HBITMAP mask = CreateBitmap(size, size, 1, 1, nullptr);
    ICONINFO out = {};
    out.fIcon = TRUE;
    out.hbmColor = color;
    out.hbmMask = mask;
    HICON icon = CreateIconIndirect(&out);
    DeleteObject(color);
    if (mask) DeleteObject(mask);
    return icon;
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

Icon::~Icon() {
    remove();
    dropIcons();
}

void Icon::dropIcons() {
    for (HICON& icon : icons_) {
        if (icon) DestroyIcon(icon);
        icon = nullptr;
    }
}

HICON Icon::iconFor(State state) {
    // Размер берём у системы: на 150% значок в трее 24 точки, и уменьшенная
    // 32-точечная иконка с меткой превращалась бы в кашу.
    const int size = GetSystemMetricsForDpi(SM_CXSMICON, GetDpiForSystem());
    if (size != iconSize_) {
        dropIcons();
        iconSize_ = size;
    }
    HICON& slot = icons_[static_cast<int>(state)];
    if (!slot) {
        HICON base = static_cast<HICON>(LoadImageW(instance_, MAKEINTRESOURCEW(1), IMAGE_ICON, size, size, LR_DEFAULTCOLOR));
        slot = decorate(base, size, state);
        if (base) DestroyIcon(base);
    }
    return slot ? slot : LoadIconW(instance_, MAKEINTRESOURCEW(1));
}

void Icon::setState(State state) {
    if (state == state_ && added_) return;
    state_ = state;
    if (!added_) return;
    NOTIFYICONDATAW data = {};
    data.cbSize = sizeof(data);
    data.hWnd = owner_;
    data.uID = kIconId;
    data.uFlags = NIF_ICON;
    data.hIcon = iconFor(state_);
    Shell_NotifyIconW(NIM_MODIFY, &data);
}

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
    data.hIcon = iconFor(state_);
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
    if (private_) return;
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

void Icon::setPrivate(bool enabled) {
    private_ = enabled;
    if (!enabled || !added_) return;
    NOTIFYICONDATAW data{};
    data.cbSize = sizeof(data);
    data.hWnd = owner_;
    data.uID = kIconId;
    data.uFlags = NIF_INFO;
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

std::optional<Command> pickServer(HWND owner, const Menu& state, POINT anchor) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return std::nullopt;
    appendServerItems(menu, state);
    const UINT selected = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, anchor.x, anchor.y, 0, owner, nullptr);
    DestroyMenu(menu);
    return serverCommand(selected, state);
}

void Icon::showMenu() {
    if (!menu_ || !command_) return;
    const Menu state = menu_();
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    if (!state.status.empty()) {
        AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, state.status.c_str());
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    }
    AppendMenuW(menu, MF_STRING, kOpen, L"Открыть Vinyl");
    AppendMenuW(menu, MF_STRING, kMini, L"Мини-плеер");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (state.toggleEnabled ? 0 : MF_GRAYED), kToggle, state.toggleLabel.c_str());
    AppendMenuW(menu, MF_STRING, kRunOnce, L"Запуск с VPN…");
    AppendMenuW(menu, MF_STRING, kWifi, L"Автоподключение по Wi-Fi…");
    AppendMenuW(menu, MF_STRING | (private_ ? MF_CHECKED : 0), kStream, L"Режим стрима");

    HMENU servers = state.servers.size() > 1 ? CreatePopupMenu() : nullptr;
    if (servers) {
        appendServerItems(servers, state);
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
    case kMini: command_({ Action::Mini, {} }); break;
    case kRunOnce: command_({ Action::RunOnce, {} }); break;
    case kWifi: command_({ Action::Wifi, {} }); break;
    case kStream: command_({ Action::Stream, {} }); break;
    case kExit: command_({ Action::Exit, {} }); break;
    default:
        if (const auto item = serverCommand(selected, state)) command_(*item);
        break;
    }
}

} // namespace tray
