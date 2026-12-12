#include "app/Diagnostics.h"

#include <winsock2.h>
#include <ws2ipdef.h>
#include <windows.h>
#include <iphlpapi.h>
#include <icmpapi.h>

#include <algorithm>
#include <chrono>
#include <system_error>
#include <utility>

#include "core/SingBoxConfig.h"
#include "core/Text.h"
#include "net/Http.h"
#include "net/Ping.h"
#include "vpn/Stats.h"

namespace diagnostics {
namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

struct CpuTimes {
    std::uint64_t idle;
    std::uint64_t total;
};

std::uint64_t ticks(FILETIME time) {
    return (static_cast<std::uint64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
}

std::optional<CpuTimes> cpuTimes() {
    FILETIME idle{}, kernel{}, user{};
    if (!GetSystemTimes(&idle, &kernel, &user)) return std::nullopt;
    return CpuTimes{ticks(idle), ticks(kernel) + ticks(user)};
}

void measureLoad(Report& r, std::optional<CpuTimes>& before) {
    const auto after = cpuTimes();
    if (before && after && after->total > before->total && after->idle >= before->idle) {
        const auto total = after->total - before->total;
        const auto idle = std::min(after->idle - before->idle, total);
        const unsigned cpu = static_cast<unsigned>(100.0 * static_cast<double>(total - idle) /
                                                   static_cast<double>(total) + .5);
        r.cpuPercent = cpu;
        r.peakCpuPercent = std::max(r.peakCpuPercent.value_or(0), cpu);
    }
    before = after;
    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof(memory);
    if (GlobalMemoryStatusEx(&memory)) {
        r.memoryPercent = memory.dwMemoryLoad;
        r.peakMemoryPercent = std::max(r.peakMemoryPercent.value_or(0), static_cast<unsigned>(memory.dwMemoryLoad));
    }
}

const env::Adapter* activeAdapter(const env::Snapshot& snapshot, const std::wstring& selected) {
    const env::Adapter* best = nullptr;
    for (const auto& adapter : snapshot.adapters) {
        if (!adapter.up || adapter.alias.starts_with(L"Vinyl-")) continue;
        if (!selected.empty()) {
            if (adapter.alias == selected) return &adapter;
            continue;
        }
        if (adapter.link == env::Link::Tunnel) continue;
        if (!best || (adapter.gateway && !best->gateway) ||
            (adapter.gateway == best->gateway && adapter.metric < best->metric)) best = &adapter;
    }
    return best;
}

class GatewayPing {
public:
    explicit GatewayPing(std::uint32_t address)
        : address_(address), handle_(address ? IcmpCreateFile() : INVALID_HANDLE_VALUE) {}
    ~GatewayPing() {
        if (available()) IcmpCloseHandle(handle_);
    }
    bool available() const { return handle_ != INVALID_HANDLE_VALUE; }
    int measure() const {
        char payload[] = "Vinyl";
        alignas(ICMP_ECHO_REPLY) unsigned char buffer[sizeof(ICMP_ECHO_REPLY) + sizeof(payload) + 8]{};
        const DWORD replies = IcmpSendEcho(handle_, address_, payload, sizeof(payload), nullptr,
                                           buffer, sizeof(buffer), 450);
        if (!replies) return -1;
        const auto& reply = *reinterpret_cast<const ICMP_ECHO_REPLY*>(buffer);
        return reply.Status == IP_SUCCESS ? static_cast<int>(reply.RoundTripTime) : -1;
    }

private:
    std::uint32_t address_;
    HANDLE handle_;
};

} // namespace

void Samples::add(int latencyMs) {
    ++attempts;
    lastReply = latencyMs >= 0;
    if (lastReply) {
        ++replies;
        totalMs += latencyMs;
    }
}

Scan::~Scan() { stop(); }

bool Scan::start(ScanOptions options, std::function<void()> wake) {
    {
        std::lock_guard lock(mutex_);
        if (report_.state == State::Running) return false;
    }
    if (worker_.joinable()) worker_.join();
    Report initial;
    initial.state = State::Running;
    initial.extended = options.extended;
    {
        std::lock_guard lock(mutex_);
        cancelled_ = false;
        report_ = initial;
    }
    try {
        worker_ = std::thread([this, options = std::move(options), initial, wake = std::move(wake)]() mutable {
            try {
                run(options, initial, wake);
                initial.state = cancelled_ ? State::Cancelled : State::Finished;
            } catch (const std::exception&) {
                initial.state = State::Failed;
            }
            publish(initial, wake);
        });
    } catch (const std::system_error&) {
        std::lock_guard lock(mutex_);
        report_.state = State::Failed;
        return false;
    }
    return true;
}

void Scan::cancel() {
    {
        std::lock_guard lock(mutex_);
        cancelled_ = true;
    }
    wait_.notify_all();
}

void Scan::stop() {
    cancel();
    if (worker_.joinable()) worker_.join();
}

Report Scan::report() const {
    std::lock_guard lock(mutex_);
    return report_;
}

void Scan::publish(const Report& result, const std::function<void()>& wake) {
    {
        std::lock_guard lock(mutex_);
        report_ = result;
    }
    if (wake) wake();
}

bool Scan::waitUntil(Clock::time_point deadline) {
    std::unique_lock lock(mutex_);
    return !wait_.wait_until(lock, deadline, [this] { return cancelled_.load(); });
}

void Scan::run(const ScanOptions& options, Report& result, const std::function<void()>& wake) {
    auto previousCpu = cpuTimes();
    const auto cpuDeadline = Clock::now() + 350ms;
    const auto snapshot = env::take();
    if (!waitUntil(cpuDeadline)) return;
    measureLoad(result, previousCpu);
    result.uptimeSeconds = GetTickCount64() / 1000;
    result.windows = snapshot.windows;
    result.architecture = snapshot.arch;

    const auto selected = text::wide(options.settings.outboundInterface);
    result.ipv4 = snapshot.ipv4;
    result.ipv6 = snapshot.ipv6;
    result.defaultRoute = std::any_of(snapshot.adapters.begin(), snapshot.adapters.end(),
                                     [](const auto& adapter) { return adapter.up && adapter.gateway; });
    const auto* adapter = activeAdapter(snapshot, selected);
    if (adapter) result.adapter = adapter->alias.empty() ? adapter->name : adapter->alias;
    NET_LUID adapterLuid{};
    if (adapter && ConvertInterfaceAliasToLuid(adapter->alias.c_str(), &adapterLuid) == NO_ERROR) {
        result.adapterUp = true;
    }
    const GatewayPing gateway(adapter && adapter->gateway ? adapter->gatewayV4 : 0);
    result.gatewayAvailable = gateway.available();
    result.checks = env::checkConnection(snapshot, options.settings.transport == Transport::Tunnel, selected);
    if (options.stats) {
        std::erase_if(result.checks, [](const env::Check& check) { return check.code == "tunnel_active"; });
    } else if (!options.serverAvailable) {
        result.checks.push_back({"server_missing", env::Severity::Error, env::Action::None,
                                 L"Нет сервера для подключения", L"Добавьте ключ доступа или подписку во вкладке «Серверы»."});
    }

    result.stage = Stage::Network;
    publish(result, wake);
    const bool resolved = ping::resolves("www.gstatic.com", 1800, &cancelled_);
    if (cancelled_) return;
    result.dns = resolved;

    const auto sample = [&] {
        if (result.extended) measureLoad(result, previousCpu);
        if (adapterLuid.Value) {
            MIB_IF_ROW2 row{};
            row.InterfaceLuid = adapterLuid;
            result.adapterUp = GetIfEntry2(&row) == NO_ERROR && row.OperStatus == IfOperStatusUp;
        }
        if (gateway.available()) {
            const int latency = gateway.measure();
            if (cancelled_) return;
            result.gateway.add(latency);
        }
        const auto started = Clock::now();
        const auto response = http::get(SingBoxConfig::kProbeUrl, &cancelled_, 2000);
        if (cancelled_) return;
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started).count();
        result.https.add(response.ok && response.status == 204 ? static_cast<int>(elapsed) : -1);
        publish(result, wake);
    };

    sample();
    if (cancelled_) return;
    result.stage = Stage::Vpn;
    publish(result, wake);
    result.vpn = VpnProbe::Offline;
    if (const auto* stats = options.stats) {
        const auto baseline = stats->lastProbe().sequence;
        stats->probeNow();
        result.vpn = VpnProbe::TimedOut;
        const auto deadline = Clock::now() + 20s;
        while (Clock::now() < deadline && waitUntil(Clock::now() + 150ms)) {
            const auto check = stats->lastProbe();
            if (check.sequence == baseline) continue;
            result.vpn = check.delay > 0 ? VpnProbe::Available : VpnProbe::OutboundUnavailable;
            result.vpnMs = check.delay;
            break;
        }
    }
    if (cancelled_) return;
    result.stage = Stage::Monitoring;
    publish(result, wake);

    const auto interval = result.extended ? 5s : 300ms;
    const int count = (result.extended ? kMonitorSamples : kQuickSamples) - 1;
    auto next = Clock::now() + interval;
    for (int i = 0; i < count && waitUntil(next); ++i) {
        sample();
        next += interval;
    }
}

} // namespace diagnostics
