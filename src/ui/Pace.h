#pragma once

#include <algorithm>
#include <cmath>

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

// Новый вывод (swap chain DXGI) держит темп сам: кадр показывается через целое число
// развёрток монитора. Таймер Windows шагает по 15,6 мс, и кадры по нему приходили то через
// 31, то через 47 мс — отсюда было постоянное мелкое дёргание. Теперь фон идёт ровно:
// около 60 кадров на виду и около 30 за другими окнами, на мониторе любой частоты.
// Возвращает, через сколько развёрток показывать кадр (1–4), или 0 — не рисовать.
inline unsigned ambientSync(double refreshHz, const Window& window) {
    if (!ambientDraws(window)) return 0;
    const double hz = refreshHz >= 20.0 && refreshHz <= 1000.0 ? refreshHz : 60.0;
    const double target = window.foreground ? 60.0 : 30.0;
    return static_cast<unsigned>(std::clamp(std::lround(hz / target), 1L, 4L));
}

// Окну, которое рисует по развёрткам, таймер нужен только чтобы заметить, что оно
// снова показалось: закрытое окно кадров не просит.
inline unsigned recheckInterval(const Window& window) {
    if (!window.visible || window.minimized) return 0;
    return window.cloaked || window.occluded ? kRecheckMs : 0;
}

// Шаг анимации по развёрткам. Кадр показывается ровно через целое число периодов,
// а замер времени между кадрами гуляет на миллисекунду-другую. Двигаем анимацию на
// показанное время, а не на замеренное: иначе снег и пластинка мелко дрожат.
inline float snapToVsync(float dt, float period) {
    if (period <= 0.f || dt <= 0.f) return dt;
    const float frames = std::max(1.f, std::round(dt / period));
    return std::abs(dt - frames * period) < period * .35f ? frames * period : dt;
}

} // namespace pace
