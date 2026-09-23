#include "vpn/TrafficGuard.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>

namespace {
using namespace trafficguard;

int checks = 0;
int failures = 0;
void check(bool ok, const char* name) {
    ++checks;
    if (!ok) { ++failures; std::printf("FAIL: %s\n", name); }
}

bool blocked(const std::vector<Filter>& filters, const Flow& flow) {
    return std::any_of(filters.begin(), filters.end(), [&](const Filter& filter) { return matches(filter, flow); });
}

void testPolicy() {
    const std::vector<std::optional<bool>> applications{false, true, std::nullopt};
    const std::vector<std::optional<uint64_t>> interfaces{0, 42, 77, UINT64_MAX, std::nullopt};
    for (uint64_t allowed : {uint64_t{0}, uint64_t{77}}) {
        const auto filters = policy(allowed);
        check(filters.size() == (allowed ? 16 : 8), "both ALE directions and families have explicit empty-field rules");
        for (Layer layer : {Layer::ConnectV4, Layer::ConnectV6, Layer::ReceiveV4, Layer::ReceiveV6}) {
            for (bool loopback : {false, true}) {
                for (auto app : applications) {
                    for (auto local : interfaces) {
                        Flow flow{layer, loopback, app, local};
                        bool expected = !loopback && app != true && (allowed == 0 || local != allowed);
                        check(blocked(filters, flow) == expected, "policy matrix: core, loopback, own/foreign/unknown interface");
                    }
                }
            }
        }
    }
    auto active = policy(77);
    check(blocked(active, {Layer::ConnectV4, false, false, std::nullopt}), "empty interface fails closed on outbound reauthorization");
    check(blocked(active, {Layer::ReceiveV6, false, false, std::nullopt}), "empty interface fails closed on inbound reauthorization");
    check(blocked(active, {Layer::ConnectV6, false, std::nullopt, 42}), "unknown application has no physical-interface exemption");
    check(!blocked(active, {Layer::ReceiveV4, false, false, 77}), "the precise TUN LUID remains excluded from our block");
    check(blocked(policy(0), {Layer::ReceiveV4, false, false, 77}), "retry blocks traffic still bound to former TUN");
    check(blocked(active, {Layer::ConnectV4, false, false, 42}), "svchost or DNS on physical interface has no broad exemption");
}

struct MemoryState {
    bool opened = false;
    bool healthy = true;
    bool failOpen = false;
    bool failReplace = false;
    bool failClose = false;
    int opens = 0;
    int closes = 0;
    int replacements = 0;
    std::wstring corePath;
    std::vector<Filter> filters;
    std::vector<std::vector<Filter>> history;
    std::atomic<int> concurrent{0};
    std::atomic<bool> overlapped{false};
};

// Ни один тест не открывает WindowsBackend, даже при запуске от администратора.
// Отказ replace имитирует abort WFP transaction: предыдущие фильтры сохраняются.
class MemoryBackend final : public Backend {
public:
    explicit MemoryBackend(std::shared_ptr<MemoryState> state) : state_(std::move(state)) {}
    bool open(const std::wstring& path, std::string& error) override {
        ++state_->opens;
        if (state_->failOpen) { error = "open failed"; return false; }
        state_->corePath = path;
        state_->opened = true;
        return true;
    }
    bool replace(const std::vector<Filter>& filters, std::string& error) override {
        if (state_->concurrent.fetch_add(1) != 0) state_->overlapped.store(true);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        ++state_->replacements;
        bool ok = state_->opened && state_->healthy && !state_->failReplace;
        if (ok) {
            state_->filters = filters;
            state_->history.push_back(filters);
        } else {
            error = "transaction failed";
        }
        state_->concurrent.fetch_sub(1);
        return ok;
    }
    bool verify(std::string& error) const override {
        if (state_->opened && state_->healthy && !state_->filters.empty()) return true;
        error = "session unavailable";
        return false;
    }
    bool close(std::string& error) override {
        ++state_->closes;
        if (state_->failClose) { error = "close failed"; return false; }
        state_->opened = false;
        state_->filters.clear();
        return true;
    }
private:
    std::shared_ptr<MemoryState> state_;
};

void testLifecycle() {
    auto state = std::make_shared<MemoryState>();
    std::string error;
    {
        TrafficGuard guard(std::make_unique<MemoryBackend>(state));
        check(!guard.active() && guard.allowedInterface() == 0, "guard starts inactive");
        check(!guard.block(error) && !guard.allowInterface(77, error), "cannot change policy before first commit");
        check(state->opens == 0 && state->replacements == 0, "inactive operations do not create a session");

        state->failOpen = true;
        check(!guard.arm(L"C:\\test\\core.exe", error) && !guard.active(), "open failure is not reported as protection");
        state->failOpen = false;
        state->failReplace = true;
        check(!guard.arm(L"C:\\test\\core.exe", error) && !guard.active(), "initial commit failure stays inactive");
        check(!state->opened && state->filters.empty(), "initial failure closes incomplete session");
        state->failReplace = false;

        check(guard.arm(L"C:\\test\\core.exe", error) && error.empty(), "arm commits a blocking policy");
        check(guard.active() && state->filters == policy(0), "armed means committed protection before core start");
        check(!guard.allowInterface(0, error) && state->filters == policy(0), "zero is never accepted as TUN identity");
        check(guard.allowInterface(77, error) && error.empty(), "ready core can expose its precise TUN");
        check(guard.allowedInterface() == 77 && state->filters == policy(77), "TUN state follows successful commit");

        state->failReplace = true;
        check(!guard.allowInterface(88, error), "failed TUN replacement is visible");
        check(guard.active() && guard.allowedInterface() == 77 && state->filters == policy(77), "failed replacement preserves previous committed policy");
        check(!guard.block(error) && guard.allowedInterface() == 77, "failed block forbids reporting pre-stop protection");
        state->failReplace = false;
        check(guard.block(error) && guard.allowedInterface() == 0, "pre-stop block commits before caller can stop core");
        check(state->opened && state->filters == policy(0), "core crash or retry retains session and blocking policy");
        check(guard.allowInterface(88, error), "replacement core can expose a new TUN");
        check(blocked(state->filters, {Layer::ConnectV4, false, false, 77}), "previous core TUN is not retained as an exception");

        int before = state->opens;
        check(!guard.arm(L"C:\\different\\core.exe", error) && state->filters == policy(88), "changing executable cannot silently reopen a protection gap");
        check(guard.arm(L"c:\\TEST\\CORE.EXE", error), "same executable arm closes TUN exception without closing session");
        check(state->opens == before && state->filters == policy(0), "retry never recreates dynamic session");

        state->healthy = false;
        check(!guard.active(), "lost BFE policy is not reported active from cached state");
        check(!guard.block(error), "lost BFE cannot confirm safe restart");
        state->healthy = true;
        check(guard.active(), "health reflects backend state");

        state->failClose = true;
        check(!guard.disarm(error) && guard.active(), "failed explicit close retains ownership for retry");
        state->failClose = false;
        check(guard.disarm(error) && !guard.active(), "explicit disconnect removes own protection");
        check(state->filters.empty() && !state->opened, "disconnect closes the session");
        int closed = state->closes;
        check(guard.disarm(error) && state->closes == closed, "disconnect is idempotent");
        check(guard.arm(L"C:\\test\\core.exe", error), "can arm a fresh session after explicit disconnect");
    }
    check(!state->opened && state->filters.empty(), "client exit RAII closes its own dynamic session");
}

void testCleanupRetry() {
    auto state = std::make_shared<MemoryState>();
    state->failReplace = true;
    state->failClose = true;
    TrafficGuard guard(std::make_unique<MemoryBackend>(state));
    std::string error;
    check(!guard.arm(L"C:\\test\\core.exe", error) && !guard.active(), "failed initial commit and close still do not claim protection");
    check(guard.ownsSession(), "failed initial cleanup retains session ownership even without active policy");
    int opened = state->opens;
    check(!guard.arm(L"C:\\test\\core.exe", error) && state->opens == opened, "incomplete session is not abandoned by retry");
    state->failClose = false;
    check(guard.disarm(error) && !state->opened, "incomplete session cleanup remains retryable");
    check(!guard.ownsSession(), "successful cleanup releases incomplete session ownership");
    state->failReplace = false;
    check(guard.arm(L"C:\\test\\core.exe", error), "successful recovery after cleanup");
}

void testSerialization() {
    auto state = std::make_shared<MemoryState>();
    TrafficGuard guard(std::make_unique<MemoryBackend>(state));
    std::string error;
    check(guard.arm(L"C:\\test\\core.exe", error), "serialization fixture armed");
    std::vector<std::thread> workers;
    std::atomic<bool> failed{false};
    for (int worker = 0; worker < 4; ++worker) {
        workers.emplace_back([&] {
            for (int iteration = 0; iteration < 8; ++iteration) {
                std::string detail;
                if (!guard.allowInterface(77, detail) || !guard.block(detail) || !guard.active()) failed.store(true);
            }
        });
    }
    for (auto& worker : workers) worker.join();
    check(!failed.load() && !state->overlapped.load(), "watcher and UI serialize policy commits and health reads");
    check(guard.allowedInterface() == 0 && state->filters == policy(0), "concurrent retries finish blocked");
}

} // namespace

int main() {
    testPolicy();
    testLifecycle();
    testCleanupRetry();
    testSerialization();
    std::printf("TrafficGuard: %d checks, %d failures (memory backend only)\n", checks, failures);
    return failures ? 1 : 0;
}
