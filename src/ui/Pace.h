#pragma once

namespace pace {

struct Window {
    bool visible = true;     // WS_VISIBLE: окно не спрятано в трей
    bool minimized = false;
    bool cloaked = false;    // на другом рабочем столе
    bool occluded = false;   // Direct2D: экран заблокирован, монитор погас
    bool foreground = true;
};

inline constexpr unsigned kRecheckMs = 500;

// Показ окна и смена его размера перезапускают остановленный таймер.
inline unsigned ambientInterval(bool starting, const Window& window) {
    if (!window.visible || window.minimized) return 0;
    if (window.cloaked || window.occluded) return kRecheckMs;
    // При подключении пластинка вращается быстрее.
    if (starting) return 16;
    return window.foreground ? 33 : 66;
}

inline bool ambientDraws(const Window& window) {
    return window.visible && !window.minimized && !window.cloaked && !window.occluded;
}

} // namespace pace
