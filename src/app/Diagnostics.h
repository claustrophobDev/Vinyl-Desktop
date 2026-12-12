#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>

#include "app/Env.h"
#include "data/Models.h"

class TrafficStats;

namespace diagnostics {

inline constexpr int kQuickSamples = 3;
inline constexpr int kMonitorSamples = 13;

enum class State { Idle, Running, Finished, Cancelled, Failed };
enum class Stage { Computer, Network, Vpn, Monitoring };
enum class VpnProbe { Pending, Offline, TimedOut, OutboundUnavailable, Available };

struct Samples {
    int attempts = 0;
    int replies = 0;
    int totalMs = 0;
    bool lastReply = false;

    void add(int latencyMs);
    int averageMs() const { return replies ? totalMs / replies : 0; }
};

struct Report {
    State state = State::Idle;
    Stage stage = Stage::Computer;
    bool extended = false;
    std::wstring windows;
    std::wstring architecture;
    std::optional<unsigned> cpuPercent;
    std::optional<unsigned> memoryPercent;
    std::optional<unsigned> peakCpuPercent;
    std::optional<unsigned> peakMemoryPercent;
    std::uint64_t uptimeSeconds = 0;

    std::wstring adapter;
    bool defaultRoute = false;
    bool ipv4 = false;
    bool ipv6 = false;
    bool gatewayAvailable = false;
    std::optional<bool> adapterUp;
    std::optional<bool> dns;
    Samples gateway;
    Samples https;

    std::vector<env::Check> checks;
    VpnProbe vpn = VpnProbe::Pending;
    int vpnMs = 0;
};

struct ScanOptions {
    Settings settings;
    const TrafficStats* stats = nullptr;
    bool serverAvailable = false;
    bool extended = false;
};

class Scan {
public:
    ~Scan();
    bool start(ScanOptions options, std::function<void()> wake);
    void cancel();
    void stop();
    Report report() const;

private:
    void run(const ScanOptions& options, Report& result, const std::function<void()>& wake);
    void publish(const Report& result, const std::function<void()>& wake);
    bool waitUntil(std::chrono::steady_clock::time_point deadline);

    mutable std::mutex mutex_;
    std::condition_variable wait_;
    std::atomic<bool> cancelled_{false};
    Report report_;
    std::thread worker_;
};

} // namespace diagnostics
