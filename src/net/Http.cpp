#include "net/Http.h"

#include <windows.h>
#include <winhttp.h>
#include <shlwapi.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <vector>

#include "core/Text.h"

namespace http {
namespace {

// панели с таким агентом отдают список ссылок, а не свою html-страничку
const wchar_t* kUserAgent = L"v2rayNG/1.10.5";
const wchar_t* kDesktopAgent = L"v2rayN/7.30.0";
constexpr size_t kMaxBody = 8 * 1024 * 1024;
constexpr size_t kMaxUrl = 64 * 1024;
using Clock = std::chrono::steady_clock;

struct ParsedUrl {
    std::wstring full;
    std::wstring host;
    std::wstring normalizedHost;
    std::wstring target;
    INTERNET_PORT port = 0;
    bool secure = false;
};

bool parseUrl(const std::string& url, ParsedUrl& out, std::string& error) {
    out.full = text::wide(text::trim(url));
    if (out.full.empty()) { error = "Пустая ссылка"; return false; }
    // Встроенный NUL и обратный слэш допускают разное толкование адреса парсером
    // и сетевым слоем. Проверка origin должна работать с тем же адресом, что GET.
    if (out.full.size() > kMaxUrl || std::any_of(out.full.begin(), out.full.end(),
            [](wchar_t c) { return c < 32 || c == 127 || c == L'\\'; })) {
        error = "Некорректная HTTP-ссылка";
        return false;
    }
    const size_t hash = out.full.find(L'#');
    if (hash != std::wstring::npos) out.full.resize(hash);
    // WinHttpCrackUrl неверно разбирает http://host?query без явного пути.
    // Дополняем пустой путь до '/', сохраняя исходный запрос без декодирования.
    const size_t scheme = out.full.find(L"://");
    if (scheme != std::wstring::npos) {
        const size_t firstPath = out.full.find_first_of(L"/?", scheme + 3);
        if (firstPath != std::wstring::npos && out.full[firstPath] == L'?') out.full.insert(firstPath, 1, L'/');
    }

    URL_COMPONENTS parts = {};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = static_cast<DWORD>(-1);
    parts.dwUrlPathLength = static_cast<DWORD>(-1);
    parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(out.full.c_str(), static_cast<DWORD>(out.full.size()), ICU_REJECT_USERPWD, &parts) ||
        parts.dwHostNameLength == 0 || parts.nPort == 0 ||
        (parts.nScheme != INTERNET_SCHEME_HTTP && parts.nScheme != INTERNET_SCHEME_HTTPS)) {
        error = "Не получилось разобрать HTTP-ссылку";
        return false;
    }
    out.host.assign(parts.lpszHostName, parts.dwHostNameLength);
    if (out.host.find_first_of(L" /?#@") != std::wstring::npos) {
        error = "Некорректный адрес сервера";
        return false;
    }
    out.normalizedHost = text::lowerW(out.host);
    // DNS не различает регистр и завершающую точку. Порт WinHTTP уже подставил
    // по схеме, поэтому example:443 и example для HTTPS имеют один origin.
    while (!out.normalizedHost.empty() && out.normalizedHost.back() == L'.') out.normalizedHost.pop_back();
    if (out.normalizedHost.empty()) { error = "Некорректный адрес сервера"; return false; }
    if (parts.dwUrlPathLength) out.target.assign(parts.lpszUrlPath, parts.dwUrlPathLength);
    if (out.target.empty()) out.target = L"/";
    if (parts.dwExtraInfoLength) out.target.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
    out.port = parts.nPort;
    out.secure = parts.nScheme == INTERNET_SCHEME_HTTPS;
    return true;
}

bool isRedirect(int status) {
    return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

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

// Панели показывают версию системы в списке устройств. Windows 11 отличается от 10
// только номером сборки, а GetVersionEx без манифеста врёт, поэтому спрашиваем ntdll.
std::wstring windowsMajor() {
    using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    auto rtlGetVersion = ntdll ? reinterpret_cast<RtlGetVersionFn>(GetProcAddress(ntdll, "RtlGetVersion")) : nullptr;
    OSVERSIONINFOW info = {};
    info.dwOSVersionInfoSize = sizeof(info);
    if (!rtlGetVersion || rtlGetVersion(&info) != 0) return L"10";
    if (info.dwMajorVersion == 10 && info.dwBuildNumber >= 22000) return L"11";
    return std::to_wstring(info.dwMajorVersion);
}

std::wstring subscriptionHeaders() {
    static const std::wstring headers = [] {
        wchar_t model[MAX_COMPUTERNAME_LENGTH + 1] = {};
        DWORD size = MAX_COMPUTERNAME_LENGTH + 1;
        if (!GetComputerNameW(model, &size)) wcscpy_s(model, L"PC");
        std::wstring out = L"x-hwid: " + deviceId() + L"\r\n";
        out += L"x-device-os: Windows\r\n";
        out += L"x-ver-os: " + windowsMajor() + L"\r\n";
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

// Все заголовки ответа, имена в нижнем регистре. Панели провайдеров передают через них
// десятки параметров подписки, перечислять каждый поимённо — значит терять новые.
// Повторённый заголовок берём первым, как и WinHTTP при запросе по имени.
void readHeaders(HINTERNET request, std::map<std::string, std::string>& out) {
    DWORD size = 0;
    WinHttpQueryHeaders(request, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX,
                        WINHTTP_NO_OUTPUT_BUFFER, &size, WINHTTP_NO_HEADER_INDEX);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || size == 0 || size > 256 * 1024) return;
    std::wstring buffer(size / sizeof(wchar_t), L'\0');
    if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX,
                             buffer.data(), &size, WINHTTP_NO_HEADER_INDEX)) return;
    const std::string raw = text::narrow(buffer);
    bool statusLine = true;
    for (const std::string& line : text::split(raw, '\n')) {
        if (statusLine) {
            statusLine = false;
            continue;
        }
        const size_t colon = line.find(':');
        if (colon == std::string::npos || colon == 0) continue;
        const std::string name = text::lower(text::trim(line.substr(0, colon)));
        if (name.empty() || out.count(name)) continue;
        out[name] = text::trim(line.substr(colon + 1));
    }
}

// Куда складывать тело ответа: в память (обычный get) или сразу в файл (download).
struct Sink {
    HANDLE file = INVALID_HANDLE_VALUE;
    unsigned long long limit = 0;
    unsigned long long written = 0;
    const std::function<void(unsigned long long, unsigned long long)>* progress = nullptr;
};

Response getOnce(const std::string& url, const std::atomic<bool>* cancel,
                 Clock::time_point deadline, RequestProfile profile, const std::string& bearer,
                 Sink* sink = nullptr, const wchar_t* method = L"GET", const std::string* payload = nullptr) {
    Response out;
    if (interrupted(cancel, deadline, out.error)) return out;
    ParsedUrl parsed;
    if (!parseUrl(url, parsed, out.error)) return out;
    const bool local = parsed.normalizedHost == L"localhost" || parsed.normalizedHost == L"127.0.0.1" ||
                       parsed.normalizedHost == L"::1" || parsed.normalizedHost == L"[::1]";
    HINTERNET session = sharedSession();
    if (!session) {
        out.error = "Не поднялась сетевая сессия";
        return out;
    }

    Handle connection(WinHttpConnect(session, parsed.host.c_str(), parsed.port, 0));
    if (!connection.value) {
        out.error = "Не получилось соединиться с сервером";
        return out;
    }
    static const wchar_t* kAccept[] = { L"*/*", nullptr };
    DWORD flags = parsed.secure ? WINHTTP_FLAG_SECURE : 0;
    Handle request(WinHttpOpenRequest(connection.value, method, parsed.target.c_str(), nullptr,
                                      WINHTTP_NO_REFERER, kAccept, flags));
    if (!request.value) {
        out.error = "Не получилось отправить запрос";
        return out;
    }

    // Сессия общая, поэтому все, что зависит от конкретного запроса, ставим на сам запрос.
    const int timeout = static_cast<int>(std::max(1ll,
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count()));
    WinHttpSetTimeouts(request.value, timeout, timeout, timeout, timeout);

    // WinHTTP переносит добавленные вручную заголовки даже на чужой домен.
    // Каждый переход проверяем сами и создаём новый request без чужого контекста.
    DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    if (!WinHttpSetOption(request.value, WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof(redirect))) {
        out.error = "Не удалось настроить безопасное перенаправление";
        return out;
    }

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
    if (profile == RequestProfile::Subscription || profile == RequestProfile::SubscriptionDesktop ||
        profile == RequestProfile::SubscriptionLegacy) {
        std::wstring extra = subscriptionHeaders();
        if (profile == RequestProfile::Subscription) {
            extra += L"User-Agent: Vinyl/" VINYL_HTTP_VERSION L"\r\n";
        } else if (profile == RequestProfile::SubscriptionDesktop) {
            extra += std::wstring(L"User-Agent: ") + kDesktopAgent + L"\r\n";
        }
        WinHttpAddRequestHeaders(request.value, extra.c_str(), static_cast<DWORD>(extra.size()),
                                 WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    }
    if (profile == RequestProfile::Doh) {
        static const std::wstring kDohAccept = L"Accept: application/dns-json\r\n";
        WinHttpAddRequestHeaders(request.value, kDohAccept.c_str(), static_cast<DWORD>(kDohAccept.size()),
                                 WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    }
    if (local && !bearer.empty()) {
        // Секрет api ядра: без него любая программа на компьютере читала бы, какие
        // сайты открывает человек, и могла рвать его соединения.
        const std::wstring header = L"Authorization: Bearer " + text::wide(bearer) + L"\r\n";
        WinHttpAddRequestHeaders(request.value, header.c_str(), static_cast<DWORD>(header.size()),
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
    // Тело живёт у вызывающего до конца запроса: мы ждём ответ здесь же.
    const DWORD bodySize = payload ? static_cast<DWORD>(payload->size()) : 0;
    static const wchar_t kJson[] = L"Content-Type: application/json\r\n";
    if (!WinHttpSendRequest(request.value, payload ? kJson : WINHTTP_NO_ADDITIONAL_HEADERS, payload ? static_cast<DWORD>(-1) : 0,
                            payload ? const_cast<char*>(payload->data()) : WINHTTP_NO_REQUEST_DATA, bodySize, bodySize, context)) {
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
    if (isRedirect(out.status)) {
        // Тело редиректа не нужно: его размер и скорость не должны задерживать
        // переход, а заголовки подписки принадлежат только конечному ответу.
        out.headers["location"] = headerValue(request.value, L"Location");
        return out;
    }
    if (status < 200 || status > 299) {
        out.error = "Сервер ответил кодом " + std::to_string(status);
        return out;
    }
    // То, что панели сообщают о себе: трафик, срок, поддержка, объявления, запасной адрес.
    // Remnawave, Marzban и 3x-ui отдают их тем же набором имён, что и Happ читает.
    readHeaders(request.value, out.headers);

    DWORD length = 0;
    size = sizeof(length);
    const bool hasLength = WinHttpQueryHeaders(request.value, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                                               WINHTTP_HEADER_NAME_BY_INDEX, &length, &size, WINHTTP_NO_HEADER_INDEX) != FALSE;
    const unsigned long long limit = sink ? sink->limit : kMaxBody;
    if (hasLength && length > limit) {
        out.error = "Ответ сервера слишком большой";
        return out;
    }
    std::string body;
    unsigned long long received = 0;
    if (hasLength && !sink) body.reserve(length);
    for (;;) {
        if (interrupted(cancel, deadline, out.error)) return out;
        if (!WinHttpReadData(request.value, pending->buffer.data(), static_cast<DWORD>(pending->buffer.size()), nullptr)) {
            out.error = requestError(GetLastError());
            return out;
        }
        if (!wait(*pending, cancel, deadline, out.error, bytes)) return out;
        if (bytes == 0) break;
        if (bytes > limit - received) {
            out.error = "Ответ сервера слишком большой";
            return out;
        }
        received += bytes;
        if (sink) {
            DWORD written = 0;
            if (!WriteFile(sink->file, pending->buffer.data(), bytes, &written, nullptr) || written != bytes) {
                out.error = "Не удалось записать файл на диск";
                return out;
            }
            sink->written = received;
            if (sink->progress && *sink->progress) (*sink->progress)(received, hasLength ? length : 0);
        } else {
            body.append(pending->buffer.data(), bytes);
        }
    }
    if (hasLength && received != length) {
        out.error = "Ответ сервера загрузился не полностью";
        return out;
    }
    out.body = std::move(body);
    out.ok = true;
    return out;
}

} // namespace

Redirect resolveRedirect(const std::string& currentUrl, const std::string& location, RequestProfile profile) {
    Redirect out;
    ParsedUrl current;
    if (!parseUrl(currentUrl, current, out.error)) return out;
    const std::wstring next = text::wide(text::trim(location));
    if (next.empty()) { out.error = "Сервер не указал адрес перенаправления"; return out; }
    if (next.size() > kMaxUrl || std::any_of(next.begin(), next.end(),
            [](wchar_t c) { return c < 32 || c == 127 || c == L'\\'; })) {
        out.error = "Некорректный адрес перенаправления";
        return out;
    }

    // UrlCombine сохраняет экранированные токены, разрешает ../, ?query и //host.
    // Размер динамический: длинные ссылки подписок не обрезаем до MAX_PATH.
    DWORD count = static_cast<DWORD>(current.full.size() + next.size() + 2);
    std::vector<wchar_t> combined(count);
    HRESULT result = UrlCombineW(current.full.c_str(), next.c_str(), combined.data(), &count, 0);
    if (result == E_POINTER && count <= kMaxUrl + 1) {
        combined.resize(count);
        result = UrlCombineW(current.full.c_str(), next.c_str(), combined.data(), &count, 0);
    }
    if (FAILED(result) || count > kMaxUrl) {
        out.error = "Не получилось разобрать адрес перенаправления";
        return out;
    }
    ParsedUrl target;
    if (!parseUrl(text::narrow(std::wstring(combined.data(), count)), target, out.error)) return out;
    if (current.secure && !target.secure) {
        out.error = "Сервер перенаправляет HTTPS на незащищённый HTTP. Переход запрещён";
        return out;
    }
    const bool sameOrigin = current.secure == target.secure && current.port == target.port &&
                            current.normalizedHost == target.normalizedHost;
    out.profile = sameOrigin ? profile : RequestProfile::General;
    out.url = text::narrow(target.full);
    out.allowed = true;
    return out;
}

std::string encodeQuery(const std::string& value) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    out.reserve(value.size() * 3);
    for (unsigned char c : value) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '.' || c == '_' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 15]);
        }
    }
    return out;
}

Response get(const std::string& url, const std::atomic<bool>* cancel, int timeoutMs, RequestProfile profile,
             const std::string& bearer) {
    const auto deadline = Clock::now() + std::chrono::milliseconds(std::max(timeoutMs, 1));
    std::string current = url;
    for (int followed = 0; ; ++followed) {
        // Секрет нужен только первому адресу: ядро не перенаправляет, а чужой Location
        // не должен получить заголовок даже на loopback.
        Response out = getOnce(current, cancel, deadline, profile, followed == 0 ? bearer : std::string());
        if (!isRedirect(out.status) || !out.error.empty()) return out;
        if (interrupted(cancel, deadline, out.error)) return out;
        if (followed >= kMaxRedirects) {
            out.error = "Слишком много перенаправлений";
            return out;
        }
        const Redirect next = resolveRedirect(current, out.headers["location"], profile);
        if (!next.allowed) { out.error = next.error; return out; }
        current = next.url;
        // General никогда не повышается обратно до Subscription, даже если
        // чужой сервер перенаправил запрос на исходную панель.
        profile = next.profile;
    }
}

Response putJson(const std::string& url, const std::string& body, const std::atomic<bool>* cancel, int timeoutMs,
                 const std::string& bearer) {
    const auto deadline = Clock::now() + std::chrono::milliseconds(std::max(timeoutMs, 1));
    // Без перенаправлений: команда уходит ядру на loopback, и больше никуда.
    Response out = getOnce(url, cancel, deadline, RequestProfile::General, bearer, nullptr, L"PUT", &body);
    if (isRedirect(out.status)) {
        out.ok = false;
        out.error = "Неожиданное перенаправление";
    }
    return out;
}

Response download(const std::string& url, const std::wstring& path, const std::atomic<bool>* cancel,
                  int timeoutMs, unsigned long long maxBytes,
                  const std::function<void(unsigned long long, unsigned long long)>& progress) {
    const auto deadline = Clock::now() + std::chrono::milliseconds(std::max(timeoutMs, 1));
    std::string current = url;
    for (int followed = 0; ; ++followed) {
        // Файл начинаем заново на каждом шаге: тело редиректа в него не попадает.
        Sink sink;
        sink.limit = maxBytes;
        sink.progress = &progress;
        sink.file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        Response out;
        if (sink.file == INVALID_HANDLE_VALUE) {
            out.error = "Не удалось создать файл для загрузки";
            return out;
        }
        out = getOnce(current, cancel, deadline, RequestProfile::General, std::string(), &sink);
        const bool flushed = FlushFileBuffers(sink.file) != FALSE;
        CloseHandle(sink.file);
        if (out.ok && !flushed) {
            out.ok = false;
            out.error = "Не удалось записать файл на диск";
        }
        if (!isRedirect(out.status) || !out.error.empty()) {
            if (!out.ok) DeleteFileW(path.c_str());
            return out;
        }
        if (followed >= kMaxRedirects || interrupted(cancel, deadline, out.error)) {
            if (out.error.empty()) out.error = "Слишком много перенаправлений";
            DeleteFileW(path.c_str());
            return out;
        }
        const Redirect next = resolveRedirect(current, out.headers["location"], RequestProfile::General);
        if (!next.allowed) {
            out.error = next.error;
            DeleteFileW(path.c_str());
            return out;
        }
        current = next.url;
    }
}

} // namespace http
