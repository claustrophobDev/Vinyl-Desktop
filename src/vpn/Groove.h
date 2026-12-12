#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace groove {

inline constexpr std::string_view kAlpn = "vinyl-groove/1";
inline constexpr uint8_t kVersion = 1;
inline constexpr size_t kHeaderSize = 12;
inline constexpr size_t kMaxFrameSize = kHeaderSize + 8;

enum class Kind : uint8_t { Hello = 1, HelloAck = 2, Ping = 3, Pong = 4 };

struct Frame {
    Kind kind;
    uint64_t token = 0;
    bool operator==(const Frame&) const = default;
};

struct Encoded {
    std::array<uint8_t, kMaxFrameSize> bytes{};
    size_t size = 0;
    std::span<const uint8_t> view() const { return {bytes.data(), size}; }
};

enum class Decode { Incomplete, Ready, Invalid, UnsupportedVersion };

std::optional<Encoded> encode(Frame frame);

// При неполном или неверном кадре out не меняется, consumed равно нулю.
Decode decode(std::span<const uint8_t> bytes, Frame& out, size_t& consumed);

enum class Role { Client, Server };
enum class Event { Unexpected, Ready, Reply, Pong };

struct Received {
    Event event = Event::Unexpected;
    std::optional<Frame> reply;
};

class Session {
public:
    explicit Session(Role role);
    std::optional<Frame> begin();
    std::optional<Frame> ping(uint64_t token);
    Received receive(Frame frame);
    bool ready() const;

private:
    enum class Phase { ClientNew, AwaitHello, AwaitAck, Ready, AwaitPong };
    Phase phase_;
    uint64_t pending_ = 0;
};

} // namespace groove
