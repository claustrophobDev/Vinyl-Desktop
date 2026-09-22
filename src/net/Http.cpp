#include "net/Http.h"

#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>

#include "core/Text.h"

namespace http {
namespace {

// панели с таким агентом отдают список ссылок, а не свою html-страничку
const wchar_t* kUserAgent = L"v2rayNG/1.10.5";
constexpr size_t kMaxBody = 8 * 1024 * 1024;
using Clock = std::chrono::steady_clock;

struct Handle {
    explicit Handle(HINTERNET value) : value(value) {}
    ~Handle() { if (value) WinHttpCloseHandle(value); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    HINTERNET value;
};

struct Pending {
    std::mutex mutex;
    std::condition_variable ready;
    DWORD status = 0;
    DWORD error = 0;
    DWORD bytes = 0;
    std::array<char, 16 * 1024> buffer;
};

void CALLBACK completed(HINTERNET, DWORD_PTR context, DWORD status, void* info, DWORD size) {
    if (!context) return;
    auto* owner = reinterpret_cast<std::shared_ptr<Pending>*>(context);
    if (status == WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING) {
        // WinHTTP больше не трогает ни контекст, ни буфер чтения.
        delete owner;
        return;
    }
    if (status != WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE &&
        status != WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE &&
        status != WINHTTP_CALLBACK_STATUS_READ_COMPLETE &&
        status != WINHTTP_CALLBACK_STATUS_REQUEST_ERROR) return;

    auto pending = *owner;
    {
        std::lock_guard<std::mutex> lock(pending->mutex);
        pending->status = status;
        pending->bytes = size;
        if (status == WINHTTP_CALLBACK_STATUS_REQUEST_ERROR) {
            pending->error = static_cast<WINHTTP_ASYNC_RESULT*>(info)->dwError;
        }
    }
    pending->ready.notify_one();
}

// Одна сессия на весь процесс. Раньше мы открывали ее на каждый запрос, и winhttp
// оставлял за собой хвост: статистика ходит к ядру раз в секунду, так что за час
// набегали тысячи лишних хендлов. Закрывать сессию не надо, она живет до выхода.
HINTERNET sharedSession() {
    static HINTERNET session = WinHttpOpen(kUserAgent, WINHTTP_ACCESS_TYPE_NO_PROXY,
                                           WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS,
                                           WINHTTP_FLAG_ASYNC);
    return session;
}

std::string requestError(DWORD code) {
    if (code == ERROR_WINHTTP_TIMEOUT) return "Сервер не ответил вовремя";
    if (code == ERROR_WINHTTP_OPERATION_CANCELLED) return "Запрос отменён";
    return "Ошибка загрузки: " + std::to_string(code);
}

bool interrupted(const std::atomic<bool>* cancel, Clock::time_point deadline, std::string& error) {
    if (cancel && cancel->load()) {
        error = "Запрос отменён";
        return true;
    }
    if (Clock::now() >= deadline) {
        error = "Сервер не ответил вовремя";
        return true;
    }
    return false;
}

bool wait(Pending& pending, const std::atomic<bool>* cancel, Clock::time_point deadline,
          std::string& error, DWORD& bytes) {
    std::unique_lock<std::mutex> lock(pending.mutex);
    for (;;) {
        if (interrupted(cancel, deadline, error)) return false;
        if (pending.status) break;
        pending.ready.wait_until(lock, std::min(deadline, Clock::now() + std::chrono::milliseconds(50)));
    }
    if (pending.status == WINHTTP_CALLBACK_STATUS_REQUEST_ERROR) {
        error = requestError(pending.error);
        return false;
    }
    bytes = pending.bytes;
    pending.status = 0;
    return true;
}

// Прокси из настроек винды берем сами. Автопоиск (WPAD) в WinHTTP
// умеет висеть по 20 секунд, если в сети нет wpad-сервера, и подписка успевала отвалиться
// по таймауту на ровном месте: с ним панель отвечала 4-18 секунд, без него 0.7.
struct ProxyConfig {
    bool use = false;
    std::wstring server;
    std::wstring bypass;
};

ProxyConfig windowsProxy() {
    ProxyConfig out;
    WINHTTP_CURRENT_USER_IE_PROXY_CONFIG ie = {};
    if (WinHttpGetIEProxyConfigForCurrentUser(&ie)) {
        if (ie.lpszProxy && *ie.lpszProxy) {
            out.use = true;
            out.server = ie.lpszProxy;
            if (ie.lpszProxyBypass) out.bypass = ie.lpszProxyBypass;
        }
        if (ie.lpszProxy) GlobalFree(ie.lpszProxy);
        if (ie.lpszProxyBypass) GlobalFree(ie.lpszProxyBypass);
        if (ie.lpszAutoConfigUrl) GlobalFree(ie.lpszAutoConfigUrl);
    }
    return out;
}

// Панели с привязкой к устройству (Remnawave и похожие) без этих заголовков отдают не
// список серверов, а две заглушки с текстом "включите HWID". Идентификатор берем из
// реестра, он не меняется от перезапуска и не привязан к папке с программой.
std::wstring deviceId() {
    std::string seed;
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Cryptography", 0,
                      KEY_READ | KEY_WOW64_64KEY, &key) == ERROR_SUCCESS) {
        wchar_t value[128] = {};
        DWORD size = sizeof(value);
        DWORD type = 0;
        if (RegQueryValueExW(key, L"MachineGuid", nullptr, &type, reinterpret_cast<BYTE*>(value), &size) == ERROR_SUCCESS &&
            type == REG_SZ) {
            seed = text::narrow(value);
        }
        RegCloseKey(key);
    }
    wchar_t name[MAX_COMPUTERNAME_LENGTH + 1] = {};
    DWORD nameSize = MAX_COMPUTERNAME_LENGTH + 1;
    if (GetComputerNameW(name, &nameSize)) seed += "|" + text::narrow(name);
    if (text::trim(seed).empty()) seed = "vinyl-desktop";
    return text::wide("vinyl-" + text::sha1Short(seed));
}

std::wstring extraHeaders() {
    static const std::wstring headers = [] {
        wchar_t model[MAX_COMPUTERNAME_LENGTH + 1] = {};
        DWORD size = MAX_COMPUTERNAME_LENGTH + 1;
        if (!GetComputerNameW(model, &size)) wcscpy_s(model, L"PC");
        std::wstring out = L"x-hwid: " + deviceId() + L"\r\n";
        out += L"x-device-os: Windows\r\n";
        out += L"x-ver-os: 11\r\n";
        out += L"x-device-model: ";
        out += model;
        out += L"\r\n";
        // без него часть панелей отдает html-страницу вместо текста подписки
        out += L"accept: text/plain, */*\r\n";
        return out;
    }();
    return headers;
}

std::string headerValue(HINTERNET request, const wchar_t* name) {
    DWORD size = 0;
    WinHttpQueryHeaders(request, WINHTTP_QUERY_CUSTOM, name, WINHTTP_NO_OUTPUT_BUFFER, &size, WINHTTP_NO_HEADER_INDEX);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || size == 0) return {};

    std::wstring buffer(size / sizeof(wchar_t), L'\0');
    if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_CUSTOM, name, buffer.data(), &size, WINHTTP_NO_HEADER_INDEX)) return {};
    while (!buffer.empty() && buffer.back() == L'\0') buffer.pop_back();
    return text::narrow(buffer);
}

} // namespace

Response get(const std::string& url, const std::atomic<bool>* cancel, int timeoutMs) {
    Response out;
    const auto deadline = Clock::now() + std::chrono::milliseconds(std::max(timeoutMs, 1));
    if (interrupted(cancel, deadline, out.error)) return out;
    std::wstring wide = text::wide(text::trim(url));

    // хвост после решетки это название подписки, серверу он не нужен
    size_t hash = wide.find(L'#');
    if (hash != std::wstring::npos) wide.resize(hash);
    if (wide.empty()) {
        out.error = "Пустая ссылка";
        return out;
    }

    // WinHTTP возвращает части исходной строки: длинный токен не обрезается.
    URL_COMPONENTS parts = {};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = static_cast<DWORD>(-1);
    parts.dwUrlPathLength = static_cast<DWORD>(-1);
    parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(wide.c_str(), 0, 0, &parts) || parts.dwHostNameLength == 0 ||
        (parts.nScheme != INTERNET_SCHEME_HTTP && parts.nScheme != INTERNET_SCHEME_HTTPS)) {
        out.error = "Не получилось разобрать HTTP-ссылку";
        return out;
    }
    std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    std::wstring target;
    if (parts.dwUrlPathLength) target.assign(parts.lpszUrlPath, parts.dwUrlPathLength);
    if (target.empty()) target = L"/";
    if (parts.dwExtraInfoLength) target.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);

    const bool local = _wcsicmp(host.c_str(), L"localhost") == 0 || host == L"127.0.0.1" ||
                       host == L"::1" || host == L"[::1]";
    HINTERNET session = sharedSession();
    if (!session) {
        out.error = "Не поднялась сетевая сессия";
        return out;
    }

    Handle connection(WinHttpConnect(session, host.c_str(), parts.nPort, 0));
    if (!connection.value) {
        out.error = "Не получилось соединиться с сервером";
        return out;
    }
    static const wchar_t* kAccept[] = { L"*/*", nullptr };
    DWORD flags = parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0;
    Handle request(WinHttpOpenRequest(connection.value, L"GET", target.c_str(), nullptr,
                                      WINHTTP_NO_REFERER, kAccept, flags));
    if (!request.value) {
        out.error = "Не получилось отправить запрос";
        return out;
    }

    // Сессия общая, поэтому все, что зависит от конкретного запроса, ставим на сам запрос.
    const int timeout = std::max(timeoutMs, 1);
    WinHttpSetTimeouts(request.value, timeout, timeout, timeout, timeout);

    // сохраняем совместимость с панелями, которые перенаправляют подписку на http
    DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(request.value, WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof(redirect));

    if (!local) {
        // Другой VPN может сменить системный прокси, пока Vinyl открыт.
        const ProxyConfig proxy = windowsProxy();
        if (proxy.use) {
            WINHTTP_PROXY_INFO info = {};
            info.dwAccessType = WINHTTP_ACCESS_TYPE_NAMED_PROXY;
            info.lpszProxy = const_cast<wchar_t*>(proxy.server.c_str());
            if (!proxy.bypass.empty()) info.lpszProxyBypass = const_cast<wchar_t*>(proxy.bypass.c_str());
            WinHttpSetOption(request.value, WINHTTP_OPTION_PROXY, &info, sizeof(info));
        }
    }
    if (!local) {
        const std::wstring& extra = extraHeaders();
        WinHttpAddRequestHeaders(request.value, extra.c_str(), static_cast<DWORD>(extra.size()),
                                 WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    }

    // Отмена закрывает асинхронный запрос. Буфер живет до последнего колбека,
    // поэтому закрытие приложения не ждет сетевой таймаут или освобождение сокета.
    auto pending = std::make_shared<Pending>();
    auto* owner = new std::shared_ptr<Pending>(pending);
    DWORD_PTR context = reinterpret_cast<DWORD_PTR>(owner);
    if (!WinHttpSetOption(request.value, WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof(context)) ||
        WinHttpSetStatusCallback(request.value, completed,
                                 WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_HANDLES, 0)
            == WINHTTP_INVALID_STATUS_CALLBACK) {
        delete owner;
        out.error = "Не получилось подготовить запрос";
        return out;
    }

    DWORD bytes = 0;
    if (interrupted(cancel, deadline, out.error)) return out;
    if (!WinHttpSendRequest(request.value, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, context)) {
        out.error = requestError(GetLastError());
        return out;
    }
    if (!wait(*pending, cancel, deadline, out.error, bytes)) return out;
    if (!WinHttpReceiveResponse(request.value, nullptr)) {
        out.error = requestError(GetLastError());
        return out;
    }
    if (!wait(*pending, cancel, deadline, out.error, bytes)) return out;

    DWORD status = 0;
    DWORD size = sizeof(status);
    if (!WinHttpQueryHeaders(request.value, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX)) {
        out.error = "Не получилось прочитать ответ сервера";
        return out;
    }
    out.status = static_cast<int>(status);
    if (status < 200 || status > 299) {
        out.error = "Сервер подписки ответил кодом " + std::to_string(status);
        return out;
    }
    out.headers["subscription-userinfo"] = headerValue(request.value, L"subscription-userinfo");
    out.headers["profile-title"] = headerValue(request.value, L"profile-title");

    DWORD length = 0;
    size = sizeof(length);
    const bool hasLength = WinHttpQueryHeaders(request.value, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                                               WINHTTP_HEADER_NAME_BY_INDEX, &length, &size, WINHTTP_NO_HEADER_INDEX) != FALSE;
    if (hasLength && length > kMaxBody) {
        out.error = "Ответ сервера слишком большой";
        return out;
    }
    std::string body;
    if (hasLength) body.reserve(length);
    for (;;) {
        if (interrupted(cancel, deadline, out.error)) return out;
        if (!WinHttpReadData(request.value, pending->buffer.data(), static_cast<DWORD>(pending->buffer.size()), nullptr)) {
            out.error = requestError(GetLastError());
            return out;
        }
        if (!wait(*pending, cancel, deadline, out.error, bytes)) return out;
        if (bytes == 0) break;
        if (bytes > kMaxBody - body.size()) {
            out.error = "Ответ сервера слишком большой";
            return out;
        }
        body.append(pending->buffer.data(), bytes);
    }
    if (hasLength && body.size() != length) {
        out.error = "Ответ сервера загрузился не полностью";
        return out;
    }
    out.body = std::move(body);
    out.ok = true;
    return out;
}

} // namespace http
