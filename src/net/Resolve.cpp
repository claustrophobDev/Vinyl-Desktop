#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include "net/Resolve.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <ctime>
#include <fstream>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>

#include "app/Paths.h"
#include "core/Json.h"
#include "core/Text.h"
#include "net/Http.h"

namespace net {
namespace {

using Clock = std::chrono::steady_clock;

// DoH по числовым адресам: самому DoH не нужен DNS, и подменить ему ответ нельзя.
// Два разных хозяина, чтобы блокировка одного не оставила нас без адресов.
const char* const kDoh[] = {
    "https://1.1.1.1/dns-query?type=A&name=",   // Cloudflare
    "https://8.8.8.8/resolve?type=A&name=",     // Google
};
constexpr int kDohCount = 2;
constexpr int kSystem = kDohCount;              // номер способа «спросить систему»
constexpr int kMethods = kDohCount + 1;

// Один запрос не держит рабочий поток весь общий срок: если DoH одного хозяина режут,
// очередь должна дойти до остальных имён и способов.
constexpr int kDohRequestMs = 1800;
constexpr int kSystemRequestMs = 2500;
// Срок, когда все адреса уже сохранены: свежие берём, если успели, но долго не ждём.
constexpr int kKnownDeadlineMs = 1200;
// Сохранённым адресом пользуемся, пока ему не больше двух недель.
constexpr long long kCacheTtlSeconds = 14ll * 24 * 3600;
constexpr size_t kCacheLimit = 512;

int remainingMs(Clock::time_point deadline, int cap) {
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
    return static_cast<int>(std::clamp<long long>(left, 0, cap));
}

std::vector<std::string> systemLookup(const std::string& name, Clock::time_point deadline,
                                      const std::atomic<bool>& stop) {
    std::vector<std::string> out;
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return out;
    ADDRINFOEXW hints = {};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    PADDRINFOEXW result = nullptr;
    OVERLAPPED overlapped = {};
    overlapped.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!overlapped.hEvent) {
        WSACleanup();
        return out;
    }
    HANDLE pending = nullptr;
    const std::wstring wide = text::wide(name);
    int rc = GetAddrInfoExW(wide.c_str(), nullptr, NS_DNS, nullptr, &hints, &result, nullptr, &overlapped,
                            nullptr, &pending);
    if (rc == WSA_IO_PENDING) {
        // Ждём кусками, чтобы заметить общий стоп. Отменённый запрос всё равно дожидаемся:
        // до его завершения система ещё пишет в result и overlapped.
        const auto until = Clock::now() + std::chrono::milliseconds(remainingMs(deadline, kSystemRequestMs));
        bool done = false;
        while (!done) {
            const int slice = std::min(remainingMs(until, 100), 100);
            done = WaitForSingleObject(overlapped.hEvent, static_cast<DWORD>(std::max(slice, 0))) == WAIT_OBJECT_0;
            if (!done && (stop.load() || Clock::now() >= until)) break;
        }
        if (!done) {
            GetAddrInfoExCancel(&pending);
            WaitForSingleObject(overlapped.hEvent, INFINITE);
        }
        rc = GetAddrInfoExOverlappedResult(&overlapped);
    }
    CloseHandle(overlapped.hEvent);
    if (rc == NO_ERROR && result) {
        for (PADDRINFOEXW item = result; item; item = item->ai_next) {
            if (item->ai_family != AF_INET || !item->ai_addr) continue;
            char buffer[INET_ADDRSTRLEN] = {};
            const auto* address = reinterpret_cast<const sockaddr_in*>(item->ai_addr);
            if (!inet_ntop(AF_INET, &address->sin_addr, buffer, sizeof(buffer))) continue;
            const std::string ip = buffer;
            if (publicIpv4(ip) && std::find(out.begin(), out.end(), ip) == out.end()) out.push_back(ip);
        }
    }
    if (result) FreeAddrInfoExW(result);
    WSACleanup();
    return out;
}

std::vector<std::string> dohLookup(int method, const std::string& name, Clock::time_point deadline,
                                   const std::atomic<bool>& stop) {
    const int timeout = remainingMs(deadline, kDohRequestMs);
    if (timeout < 50) return {};
    const http::Response response = http::get(std::string(kDoh[method]) + http::encodeQuery(name), &stop, timeout,
                                              http::RequestProfile::Doh);
    if (!response.error.empty() || response.status != 200) return {};
    return parseDohJson(response.body);
}

// --- сохранённые адреса ---

std::mutex& cacheMutex() {
    static std::mutex mutex;
    return mutex;
}

std::wstring cachePath() { return paths::dataDir() + L"\\server-addresses.json"; }

struct Remembered {
    std::vector<std::string> ips;
    long long at = 0;
};

std::map<std::string, Remembered> loadCache() {
    std::map<std::string, Remembered> out;
    std::ifstream in(cachePath().c_str(), std::ios::binary);
    if (!in) return out;
    std::ostringstream buffer;
    buffer << in.rdbuf();
    const Json root = Json::parse(buffer.str(), nullptr, false);
    if (!root.is_object()) return out;
    auto hosts = root.find("hosts");
    if (hosts == root.end() || !hosts->is_object()) return out;
    for (auto& [name, entry] : hosts->items()) {
        if (!entry.is_object()) continue;
        Remembered item;
        auto ips = entry.find("ips");
        if (ips != entry.end() && ips->is_array()) {
            for (const Json& ip : *ips) {
                if (ip.is_string() && publicIpv4(ip.get<std::string>())) item.ips.push_back(ip.get<std::string>());
            }
        }
        auto at = entry.find("at");
        if (at != entry.end() && at->is_number_integer()) item.at = at->get<long long>();
        if (!item.ips.empty()) out[text::lower(name)] = std::move(item);
    }
    return out;
}

void saveCache(const std::map<std::string, Remembered>& cache) {
    // Самые свежие, не больше лимита: старые серверы давно ушли из подписок.
    std::vector<std::pair<std::string, Remembered>> items(cache.begin(), cache.end());
    std::sort(items.begin(), items.end(), [](const auto& a, const auto& b) { return a.second.at > b.second.at; });
    if (items.size() > kCacheLimit) items.resize(kCacheLimit);
    Json hosts = Json::object();
    for (const auto& [name, item] : items) {
        Json entry = Json::object();
        entry["ips"] = item.ips;
        entry["at"] = item.at;
        hosts[name] = entry;
    }
    Json root = Json::object();
    root["version"] = 1;
    root["hosts"] = hosts;
    const std::wstring path = cachePath();
    const std::wstring partial = path + L".partial";
    {
        std::ofstream out(partial.c_str(), std::ios::binary | std::ios::trunc);
        if (!out) return;
        out << root.dump(1);
        if (!out) return;
    }
    MoveFileExW(partial.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
}

} // namespace

bool publicIpv4(const std::string& ip) {
    in_addr address = {};
    if (InetPtonA(AF_INET, ip.c_str(), &address) != 1) return false;
    unsigned char b[4];
    std::memcpy(b, &address, 4);
    if (b[0] == 0 || b[0] == 10 || b[0] == 127 || b[0] >= 224) return false;      // нули, частные, loopback, multicast и выше
    if (b[0] == 100 && (b[1] & 0xC0) == 64) return false;                           // 100.64/10, NAT провайдера
    if (b[0] == 169 && b[1] == 254) return false;                                    // link-local
    if (b[0] == 172 && (b[1] & 0xF0) == 16) return false;                           // 172.16/12
    if (b[0] == 192 && b[1] == 168) return false;                                    // 192.168/16
    if (b[0] == 192 && b[1] == 0 && (b[2] == 0 || b[2] == 2)) return false;          // служебные и документация
    if (b[0] == 198 && (b[1] & 0xFE) == 18) return false;                            // 198.18/15, стенды
    if (b[0] == 198 && b[1] == 51 && b[2] == 100) return false;                      // документация
    if (b[0] == 203 && b[1] == 0 && b[2] == 113) return false;                       // документация
    return true;
}

std::vector<std::string> parseDohJson(const std::string& body) {
    std::vector<std::string> out;
    const Json root = Json::parse(body, nullptr, false);
    if (!root.is_object()) return out;
    auto answers = root.find("Answer");
    if (answers == root.end() || !answers->is_array()) return out;
    for (const Json& answer : *answers) {
        if (!answer.is_object()) continue;
        auto type = answer.find("type");
        auto data = answer.find("data");
        if (type == answer.end() || !type->is_number_integer() || type->get<int>() != 1) continue;
        if (data == answer.end() || !data->is_string()) continue;
        const std::string ip = text::trim(data->get<std::string>());
        if (publicIpv4(ip) && std::find(out.begin(), out.end(), ip) == out.end()) out.push_back(ip);
    }
    return out;
}

std::map<std::string, std::vector<std::string>> rememberedServers() {
    std::lock_guard<std::mutex> lock(cacheMutex());
    std::map<std::string, std::vector<std::string>> out;
    for (auto& [name, item] : loadCache()) out[name] = item.ips;
    return out;
}

std::map<std::string, std::vector<std::string>> resolveServers(const std::vector<std::string>& names, int deadlineMs,
                                                               const std::atomic<bool>* cancel) {
    std::vector<std::string> unique;
    std::set<std::string> seen;
    for (const std::string& raw : names) {
        const std::string name = text::lower(text::trim(raw));
        if (name.empty() || text::isIp(name) || !seen.insert(name).second) continue;
        unique.push_back(name);
    }
    std::map<std::string, std::vector<std::string>> out;
    if (unique.empty()) return out;

    const long long now = static_cast<long long>(std::time(nullptr));
    std::map<std::string, Remembered> remembered;
    {
        std::lock_guard<std::mutex> cacheLock(cacheMutex());
        remembered = loadCache();
    }
    auto fresh = [&](const std::string& name) {
        auto it = remembered.find(name);
        return it != remembered.end() && now - it->second.at < kCacheTtlSeconds;
    };
    // Все адреса уже известны — долго ждать свежих незачем: при смене упавшего сервера
    // запросы идут через его же мёртвый туннель, и подключение стояло бы впустую.
    if (std::all_of(unique.begin(), unique.end(), fresh)) deadlineMs = std::min(deadlineMs, kKnownDeadlineMs);

    // Общее состояние живёт, пока жив хоть один рабочий поток.
    struct Shared {
        std::mutex mutex;
        std::condition_variable changed;
        std::atomic<bool> stop{ false };
        std::map<std::string, std::vector<std::string>> found[kMethods];
        std::map<std::string, int> finished;
        std::map<std::string, int> finishedDoh;
    };
    auto shared = std::make_shared<Shared>();
    const auto deadline = Clock::now() + std::chrono::milliseconds(std::max(deadlineMs, 100));

    // Очередь по именам: у каждого имени все три способа идут подряд, чтобы ответ
    // для первых имён не ждал, пока до них доберётся последний способ.
    struct Job {
        std::string name;
        int method;
    };
    auto jobs = std::make_shared<std::vector<Job>>();
    for (const std::string& name : unique) {
        for (int method = 0; method < kMethods; ++method) jobs->push_back({ name, method });
    }
    auto next = std::make_shared<std::atomic<size_t>>(0);
    std::vector<std::thread> workers;
    const size_t count = std::min<size_t>(jobs->size(), 24);
    for (size_t i = 0; i < count; ++i) {
        workers.emplace_back([shared, jobs, next, deadline] {
            for (;;) {
                const size_t index = next->fetch_add(1);
                if (index >= jobs->size()) return;
                const Job& job = (*jobs)[index];
                std::vector<std::string> ips;
                if (!shared->stop.load() && Clock::now() < deadline) {
                    ips = job.method == kSystem ? systemLookup(job.name, deadline, shared->stop)
                                                : dohLookup(job.method, job.name, deadline, shared->stop);
                }
                std::lock_guard<std::mutex> lock(shared->mutex);
                if (!ips.empty()) shared->found[job.method][job.name] = std::move(ips);
                ++shared->finished[job.name];
                if (job.method < kDohCount) ++shared->finishedDoh[job.name];
                shared->changed.notify_all();
            }
        });
    }

    // Первый DoH-ответ даёт рабочий список. Второй резолвер может знать ещё один вход.
    auto ready = [&](const std::string& name) {
        for (int method = 0; method < kDohCount; ++method) {
            if (shared->found[method].count(name)) return true;
        }
        auto done = shared->finished.find(name);
        return done != shared->finished.end() && done->second >= kMethods;
    };
    {
        std::unique_lock<std::mutex> lock(shared->mutex);
        auto grace = deadline;
        while (Clock::now() < grace && !(cancel && cancel->load())) {
            const auto tick = Clock::now();
            if (std::all_of(unique.begin(), unique.end(), ready)) {
                const auto done = [&](const std::string& name) {
                    const auto found = shared->finishedDoh.find(name);
                    return found != shared->finishedDoh.end() && found->second == kDohCount;
                };
                if (std::all_of(unique.begin(), unique.end(), done)) break;
                grace = std::min(grace, tick + std::chrono::milliseconds(200));
            }
            shared->changed.wait_until(lock, std::min(grace, tick + std::chrono::milliseconds(100)));
        }
    }
    // Остальное больше не нужно: оставшиеся запросы прерываем и дожидаемся потоков.
    shared->stop.store(true);
    for (std::thread& worker : workers) worker.join();

    // DoH главнее всего. Дальше сохранённый адрес, и только потом система: DNS провайдера
    // на заблокированное имя может ответить адресом своей заглушки, и такой ответ не
    // должен ни вытеснить рабочий адрес, ни попасть на его место в память.
    std::lock_guard<std::mutex> cacheLock(cacheMutex());
    std::map<std::string, Remembered> cache = loadCache();
    bool updated = false;
    for (const std::string& name : unique) {
        std::vector<std::string> ips;
        std::set<std::string> uniqueIps;
        for (int method = 0; method < kDohCount; ++method) {
            const auto it = shared->found[method].find(name);
            if (it == shared->found[method].end()) continue;
            for (const std::string& ip : it->second) {
                if (uniqueIps.insert(ip).second) ips.push_back(ip);
            }
        }
        if (!ips.empty()) {
            cache[name] = Remembered{ ips, now };
            updated = true;
        } else if (fresh(name)) {
            ips = remembered[name].ips;
        } else {
            auto it = shared->found[kSystem].find(name);
            if (it != shared->found[kSystem].end()) {
                ips = it->second;
                // Своего ничего нет: запоминаем, это тот же адрес, что взяло бы ядро.
                cache[name] = Remembered{ ips, now };
                updated = true;
            }
        }
        if (!ips.empty()) out[name] = std::move(ips);
    }
    if (updated) saveCache(cache);
    return out;
}

} // namespace net
