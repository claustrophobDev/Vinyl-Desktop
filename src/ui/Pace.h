#pragma once

// С какой частотой рисовать фоновую анимацию — крутящуюся пластинку.
//
// Раньше каждый её кадр сразу заказывал следующий, и окно рисовало на частоте монитора
// всё время подключения. Проверкой служил IsWindowVisible, а он отвечает «да» и для
// окна, целиком закрытого браузером. Подключённый Vinyl за другими окнами съедал
// четверть ядра — и всё ради медленного вращения, которого никто не видел.
namespace pace {

struct Window {
    bool visible = true;     // WS_VISIBLE: окно не спрятано в трей
    bool minimized = false;
    bool cloaked = false;    // на другом рабочем столе
    bool occluded = false;   // Direct2D: экран заблокирован, монитор погас
    bool foreground = true;
};

// Если окно выключено по-настоящему (свёрнуто или спрятано), пишем 0: вернуть его
// можно только через показ или смену размера, а оба события перезапускают таймер сами.
// Если его просто не видно, раз в полсекунды проверяем, не показалось ли, и не рисуем.
inline constexpr unsigned kRecheckMs = 500;

inline unsigned ambientInterval(bool starting, const Window& window) {
    if (!window.visible || window.minimized) return 0;
    if (window.cloaked || window.occluded) return kRecheckMs;
    // пока поднимаемся, пластинка крутится быстро, и 30 кадров там заметно дёргаются;
    // это длится секунды, так что не жалко
    if (starting) return 16;
    // 24 градуса в секунду — меньше градуса за кадр при 30 кадрах, глаз разницы не видит
    return window.foreground ? 33 : 66;
}

// Рисовать ли кадр по этому тику: при проверке «не показалось ли окно» — нет.
inline bool ambientDraws(const Window& window) {
    return window.visible && !window.minimized && !window.cloaked && !window.occluded;
}

} // namespace pace
