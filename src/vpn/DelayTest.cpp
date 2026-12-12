#include "vpn/DelayTest.h"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <fstream>
#include <mutex>
#include <thread>

#include "app/Log.h"
#include "app/Paths.h"
#include "core/Json.h"
#include "core/LinkParser.h"
#include "core/SingBoxConfig.h"
#include "net/Host.h"
#include "net/Http.h"
#include "vpn/ServerAddresses.h"
#include "vpn/XraySidecar.h"

namespace delaytest {
namespace {

// Свой диапазон портов, отдельно от основного ядра: оба могут работать одновременно.
constexpr int kTesterPort = 9291;
constexpr int kTesterXrayPort = 25180;
constexpr int kTesterXrayPortSpan = 2000;

std::wstring testerConfig() { return paths::dataDir() + L"\\tester.json"; }
std::wstring testerLog() { return paths::dataDir() + L"\\tester.log"; }
std::wstring testerXrayConfig() { return paths::dataDir() + L"\\tester-xray.json"; }
std::wstring testerXrayLog() { return paths::dataDir() + L"\\tester-xray.log"; }

std::string randomSecret() {
    unsigned char bytes[16] = {};
    if (!BCRYPT_SUCCESS(BCryptGenRandom(nullptr, bytes, sizeof(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG))) return "vinyl-tester";
    static const char* hex = "0123456789abcdef";
    std::string out;
    for (unsigned char b : bytes) {
        out.push_back(hex[b >> 4]);
        out.push_back(hex[b & 15]);
    }
    return out;
}

// Ядро-проверялка живёт только на время замера. Сеть машины не трогает: ни TUN, ни
// системного прокси, только loopback для api. Поэтому его можно просто прибить.
class Tester {
public:
    ~Tester() { stop(); }

    bool start(const std::string& config, int port, const std::string& secret, const std::atomic<bool>* cancel) {
        {
            std::ofstream out(testerConfig().c_str(), std::ios::binary | std::ios::trunc);
            if (!out) return false;
            out << config;
            out.close();
            if (!out) return false;
        }
        const std::wstring exe = paths::coreExe();
        if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) return false;

        SECURITY_ATTRIBUTES sa = { sizeof(sa), nullptr, TRUE };
        log_ = CreateFileW(testerLog().c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (log_ == INVALID_HANDLE_VALUE) log_ = nullptr;

        job_ = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!job_ || !SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &limits, sizeof(limits))) return false;

        std::wstring line = L"\"" + exe + L"\" run -c \"" + testerConfig() + L"\" -D \"" + paths::dataDir() + L"\"";
        std::vector<wchar_t> mutableLine(line.begin(), line.end());
        mutableLine.push_back(L'\0');
        STARTUPINFOW si = {};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdOutput = log_;
        si.hStdError = log_;
        PROCESS_INFORMATION pi = {};
        if (!CreateProcessW(exe.c_str(), mutableLine.data(), nullptr, nullptr, TRUE,
                            CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, paths::coreDir().c_str(), &si, &pi)) {
            return false;
        }
        process_ = pi.hProcess;
        if (!AssignProcessToJobObject(job_, process_) || ResumeThread(pi.hThread) == static_cast<DWORD>(-1)) {
            TerminateProcess(process_, 1);
            CloseHandle(pi.hThread);
            return false;
        }
        CloseHandle(pi.hThread);

        const std::string version = "http://127.0.0.1:" + std::to_string(port) + "/version";
        const ULONGLONG deadline = GetTickCount64() + 8000;
        while (GetTickCount64() < deadline) {
            if (cancel && cancel->load()) return false;
            if (WaitForSingleObject(process_, 0) == WAIT_OBJECT_0) return false;
            if (http::get(version, cancel, 600, http::RequestProfile::General, secret).ok) return true;
            WaitForSingleObject(process_, 120);
        }
        return false;
    }

    void stop() {
        if (process_) {
            TerminateProcess(process_, 0);
            WaitForSingleObject(process_, 3000);
            CloseHandle(process_);
            process_ = nullptr;
        }
        if (job_) {
            CloseHandle(job_);
            job_ = nullptr;
        }
        if (log_) {
            CloseHandle(log_);
            log_ = nullptr;
        }
    }

private:
    HANDLE process_ = nullptr;
    HANDLE job_ = nullptr;
    HANDLE log_ = nullptr;
};

void runBatch(const std::vector<Server>& batch,
              const std::function<void(const std::string&, int)>& onResult,
              const std::function<void(const std::vector<Server>&)>& onFallback,
              const std::atomic<bool>* cancel, const Options& options) {
    const int port = net::freePort(kTesterPort, SingBoxConfig::kPortRange);
    if (port == 0) {
        onFallback(batch);
        return;
    }
    const std::string secret = randomSecret();

    // Кому нужен Xray, решает свежий разбор ссылки, а не сохранённая пометка: серверы,
    // разобранные прошлой версией, иначе проверялись бы мимо Xray и выглядели мёртвыми.
    // Заодно собираем имена серверов: адреса узнаём сами, см. net/Resolve.h.
    std::vector<Proxy> parsed;
    parsed.reserve(batch.size());
    for (const Server& server : batch) {
        if (!server.unsupported.empty() || server.id.empty()) continue;
        try {
            parsed.push_back(LinkParser::toProxy(server.link, server.id));
        } catch (const std::exception&) {
            // такую ссылку не примет и buildConfig
        }
    }
    std::vector<const Proxy*> forAddresses;
    for (const Proxy& proxy : parsed) forAddresses.push_back(&proxy);
    const auto addresses = serveraddr::resolve(forAddresses, 3000);

    // Серверам через Xray нужен мост: по входу на сервер и один выход через проверялку.
    XrayConfig::Bridge bridge;
    const size_t viaXray = static_cast<size_t>(std::count_if(parsed.begin(), parsed.end(), [](const Proxy& proxy) {
        return !proxy.xray.is_null();
    }));
    if (viaXray > 0 && XraySidecar::available()) {
        const std::vector<int> ports = net::freePorts(kTesterXrayPort, kTesterXrayPortSpan, viaXray + 1);
        if (!ports.empty()) {
            bridge.password = randomSecret();
            bridge.egressPort = ports.front();
            bridge.spare.assign(ports.begin() + 1, ports.end());
        }
    }

    std::vector<std::string> tags;
    std::string config;
    try {
        config = buildConfig(batch, port, secret, tags, bridge.egressPort > 0 ? &bridge : nullptr, addresses);
    } catch (const std::exception& error) {
        applog::line(std::string("проверка серверов: конфиг не собрался: ") + error.what());
        onFallback(batch);
        return;
    }
    if (tags.empty()) {
        for (const Server& server : batch) onResult(server.id, kDead);
        return;
    }

    // Xray первым: проверялка начнёт стучаться в его входы сразу, как поднимется.
    XraySidecar sidecar;
    if (!bridge.empty()) {
        std::string error;
        std::vector<std::string> rejected;
        const bool started = sidecar.start(bridge, testerXrayConfig(), testerXrayLog(), cancel, error, &rejected);
        for (const std::string& tag : rejected) tags.erase(std::remove(tags.begin(), tags.end(), tag), tags.end());
        if (!started) {
            if (cancel && cancel->load()) return;
            applog::line("проверка серверов: " + error);
            // К ним не подключиться и по-настоящему: Xray с их настройками не поднимется.
            // Без тега ниже они посчитаются мёртвыми.
            for (const XrayConfig::Member& member : bridge.members) {
                tags.erase(std::remove(tags.begin(), tags.end(), member.tag), tags.end());
            }
            if (tags.empty()) {
                for (const Server& server : batch) onResult(server.id, kDead);
                return;
            }
        }
    }

    Tester tester;
    if (!tester.start(config, port, secret, cancel)) {
        if (cancel && cancel->load()) return;
        applog::line("проверка серверов: ядро для замера не запустилось");
        onFallback(batch);
        return;
    }

    // Серверы, которые ядро не приняло в конфиг, считаем мёртвыми: подключиться к ним
    // не выйдет точно так же.
    for (const Server& server : batch) {
        if (std::find(tags.begin(), tags.end(), server.id) == tags.end()) onResult(server.id, kDead);
    }

    const std::string base = "http://127.0.0.1:" + std::to_string(port) + "/proxies/";
    const std::string delayPath = "/delay?timeout=" + std::to_string(options.timeoutMs) + "&url=";
    const std::string primary = delayPath + http::encodeQuery(options.url.empty() ? SingBoxConfig::kProbeUrl : options.url);
    const std::string backup = options.url.empty() ? delayPath + http::encodeQuery(SingBoxConfig::kBackupProbeUrl) : primary;
    std::atomic<size_t> next{ 0 };
    std::vector<Server> missing;
    std::mutex missingMutex;
    const unsigned threads = static_cast<unsigned>(std::min<size_t>(std::max(1u, options.parallel), tags.size()));
    std::vector<std::thread> workers;
    for (unsigned t = 0; t < threads; ++t) {
        workers.emplace_back([&] {
            for (;;) {
                if (cancel && cancel->load()) return;
                const size_t index = next.fetch_add(1);
                if (index >= tags.size()) return;
                const std::string& tag = tags[index];
                const std::string endpoint = base + http::encodeQuery(tag);
                int status = 0;
                auto measure = [&](const std::string& query) {
                    const auto response = http::get(endpoint + query, cancel, options.timeoutMs + 2500,
                                                    http::RequestProfile::General, secret);
                    status = response.status;
                    if (response.ok) {
                        const auto json = Json::parse(response.body, nullptr, false);
                        if (json.is_object() && json.contains("delay") && json["delay"].is_number_integer()) {
                            return json["delay"].get<int>();
                        }
                    }
                    return 0;
                };
                int delay = measure(primary);
                if (cancel && cancel->load()) return;
                if (delay <= 0 && status != 404) delay = measure(backup);
                if (cancel && cancel->load()) return;
                if (delay > 0) {
                    onResult(tag, delay);
                } else if (status == 404 || status == 0) {
                    // Ядро не знает такой выход (так бывает с endpoint): судить по нему нельзя.
                    std::lock_guard<std::mutex> lock(missingMutex);
                    auto server = std::find_if(batch.begin(), batch.end(), [&](const Server& s) { return s.id == tag; });
                    if (server != batch.end()) missing.push_back(*server);
                } else {
                    onResult(tag, kDead);
                }
            }
        });
    }
    for (std::thread& worker : workers) worker.join();
    tester.stop();
    sidecar.stop();
    if (!missing.empty() && !(cancel && cancel->load())) onFallback(missing);
}

} // namespace

std::string buildConfig(const std::vector<Server>& servers, int apiPort, const std::string& secret,
                        std::vector<std::string>& tags, XrayConfig::Bridge* bridge,
                        const std::map<std::string, std::vector<std::string>>& addresses) {
    tags.clear();
    Json outbounds = Json::array();
    Json endpoints = Json::array();
    for (const Server& server : servers) {
        if (!server.unsupported.empty() || server.id.empty()) continue;
        if (std::find(tags.begin(), tags.end(), server.id) != tags.end()) continue;
        try {
            Proxy proxy = LinkParser::toProxy(server.link, server.id);
            if (!proxy.xray.is_null()) XrayConfig::pinAddress(proxy.xray, addresses);
            if (!proxy.xray.is_null() && (bridge == nullptr || !bridge->attach(proxy, server.id))) continue;
            (proxy.isEndpoint ? endpoints : outbounds).push_back(proxy.json);
            tags.push_back(server.id);
        } catch (const std::exception&) {
            // ссылку ядро не примет — этот сервер и при подключении не заработает
        }
    }
    Json direct = Json::object();
    direct["type"] = "direct";
    direct["tag"] = "direct";
    outbounds.push_back(direct);

    Json local = Json::object();
    local["type"] = "local";
    local["tag"] = "local";
    Json dns = Json::object();
    dns["servers"] = Json::array({ local });
    dns["final"] = "local";

    Json resolver = Json::object();
    resolver["server"] = "local";
    Json route = Json::object();
    route["final"] = "direct";
    // Мимо своего же туннеля: меряем путь до серверов, а не через текущий VPN.
    route["auto_detect_interface"] = true;
    route["default_domain_resolver"] = resolver;

    Json clash = Json::object();
    clash["external_controller"] = "127.0.0.1:" + std::to_string(apiPort);
    if (!secret.empty()) clash["secret"] = secret;
    Json experimental = Json::object();
    experimental["clash_api"] = clash;

    Json log = Json::object();
    log["level"] = "error";
    log["timestamp"] = false;

    Json config = Json::object();
    config["log"] = log;
    config["dns"] = dns;
    // Xray выходит к серверам через проверялку: финал у неё и так напрямую.
    if (bridge != nullptr && !bridge->empty()) config["inbounds"] = Json::array({ XrayConfig::egressInbound(*bridge) });
    config["outbounds"] = outbounds;
    if (!endpoints.empty()) config["endpoints"] = endpoints;
    config["route"] = route;
    config["experimental"] = experimental;
    // Адреса серверов, найденные через DoH: проверялка не спрашивает DNS провайдера связи.
    SingBoxConfig::pinServerAddresses(config, addresses);
    return config.dump();
}

void run(const std::vector<Server>& servers,
         const std::function<void(const std::string& id, int ms)>& onResult,
         const std::function<void(const std::vector<Server>&)>& onFallback,
         const std::atomic<bool>* cancel, const Options& options) {
    std::vector<Server> testable;
    for (const Server& server : servers) {
        if (server.unsupported.empty()) testable.push_back(server);
        else onResult(server.id, kDead);
    }
    if (testable.empty()) return;
    if (GetFileAttributesW(paths::coreExe().c_str()) == INVALID_FILE_ATTRIBUTES) {
        onFallback(testable);
        return;
    }
    paths::ensureDataDir();
    const size_t batch = std::max<size_t>(1, options.batch);
    for (size_t from = 0; from < testable.size(); from += batch) {
        if (cancel && cancel->load()) return;
        const size_t to = std::min(testable.size(), from + batch);
        runBatch(std::vector<Server>(testable.begin() + static_cast<std::ptrdiff_t>(from),
                                     testable.begin() + static_cast<std::ptrdiff_t>(to)),
                 onResult, onFallback, cancel, options);
    }
    DeleteFileW(testerConfig().c_str());
}

} // namespace delaytest
