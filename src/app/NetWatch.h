#pragma once

#include <functional>

// Следит за сменой маршрута по умолчанию: ноутбук ушёл с Wi-Fi на кабель, роутер
// перезагрузился, включился мобильный интернет. Туннель после такого часто формально
// жив, но трафик не идёт, и узнать об этом стоит сразу, а не через полминуты.
class NetWatch {
public:
    NetWatch() = default;
    ~NetWatch();
    NetWatch(const NetWatch&) = delete;
    NetWatch& operator=(const NetWatch&) = delete;

    // changed зовётся из системного потока: окну надо переслать сообщение
    bool start(std::function<void()> changed);
    void stop();
    // для системного колбэка, снаружи звать незачем
    void notify();

private:
    std::function<void()> changed_;
    void* handle_ = nullptr;
};
