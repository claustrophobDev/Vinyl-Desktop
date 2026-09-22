#pragma once

#include <chrono>

// Время нужно и модели (когда обновлялась подписка), и экранам (сколько назад это было),
// поэтому лежит здесь, а не в форматировании интерфейса.
namespace clk {

// миллисекунды с 1970 года
inline long long nowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

} // namespace clk
