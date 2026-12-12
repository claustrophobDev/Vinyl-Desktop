#pragma once

#include <windows.h>

#include <atomic>
#include <string>
#include <vector>

#include "core/XrayConfig.h"

// Процесс Xray рядом с ядром. Сеть машины он не трогает: только socks-входы на loopback
// и выход обратно через sing-box. Адаптеров и маршрутов за ним нет, поэтому его можно
// просто прибить, без вежливой остановки, как у sing-box.
class XraySidecar {
public:
    XraySidecar() = default;
    ~XraySidecar() { stop(); }

    XraySidecar(const XraySidecar&) = delete;
    XraySidecar& operator=(const XraySidecar&) = delete;

    // xray.exe лежит рядом с программой
    static bool available();

    // Пишет конфиг моста, запускает xray.exe и ждёт, пока откроются все входы.
    // false — в error понятная человеку причина.
    // rejected не nullptr — серверы, которые Xray не принял, можно выкинуть и поднять
    // остальных; их теги попадут туда. Так одна кривая ссылка не роняет группу.
    bool start(const XrayConfig::Bridge& bridge, const std::wstring& configPath, const std::wstring& logPath,
               const std::atomic<bool>* cancel, std::string& error, std::vector<std::string>* rejected = nullptr);
    void stop();
    bool running() const;
    // Чтобы ждать вместе с ядром. nullptr — Xray не запущен.
    HANDLE process() const { return process_; }

private:
    enum class Launch { Ready, Exited, Failed };
    // raw — строка ошибки из лога Xray, когда он вышел сам
    Launch launch(const XrayConfig::Bridge& bridge, const std::wstring& configPath, const std::wstring& logPath,
                  const std::atomic<bool>* cancel, std::string& error, std::string& raw);

    HANDLE process_ = nullptr;
    HANDLE job_ = nullptr;
    HANDLE log_ = nullptr;
};
