#include "vpn/Groove.h"

#include <algorithm>

namespace groove {
namespace {

constexpr std::array<uint8_t, 4> kMagic = {'V', 'G', 'R', 'V'};

std::optional<uint8_t> payloadSize(Kind kind) {
    switch (kind) {
    case Kind::Hello:
    case Kind::HelloAck: return uint8_t{0};
    case Kind::Ping:
    case Kind::Pong: return uint8_t{8};
    }
    return std::nullopt;
}

} // namespace

std::optional<Encoded> encode(Frame frame) {
    const auto size = payloadSize(frame.kind);
    if (!size || (*size == 0 && frame.token != 0)) return std::nullopt;

    Encoded result;
    std::copy(kMagic.begin(), kMagic.end(), result.bytes.begin());
    result.bytes[4] = kVersion;
    result.bytes[5] = static_cast<uint8_t>(frame.kind);
    result.bytes[11] = *size;
    result.size = kHeaderSize + *size;
    for (size_t i = 0; i < *size; ++i)
        result.bytes[kHeaderSize + i] = static_cast<uint8_t>(frame.token >> (56 - 8 * i));
    return result;
}

Decode decode(std::span<const uint8_t> bytes, Frame& out, size_t& consumed) {
    consumed = 0;
    if (bytes.size() < kHeaderSize) return Decode::Incomplete;
    if (!std::equal(kMagic.begin(), kMagic.end(), bytes.begin())) return Decode::Invalid;
    if (bytes[4] != kVersion) return Decode::UnsupportedVersion;

    const auto kind = static_cast<Kind>(bytes[5]);
    const auto size = payloadSize(kind);
    if (!size || bytes[6] || bytes[7] || bytes[8] || bytes[9] || bytes[10] || bytes[11] != *size)
        return Decode::Invalid;
    const size_t frameSize = kHeaderSize + *size;
    if (bytes.size() < frameSize) return Decode::Incomplete;

    uint64_t token = 0;
    for (uint8_t value : bytes.subspan(kHeaderSize, *size)) token = (token << 8) | value;
    out = {kind, token};
    consumed = frameSize;
    return Decode::Ready;
}

Session::Session(Role role) : phase_(role == Role::Client ? Phase::ClientNew : Phase::AwaitHello) {}

std::optional<Frame> Session::begin() {
    if (phase_ != Phase::ClientNew) return std::nullopt;
    phase_ = Phase::AwaitAck;
    return Frame{Kind::Hello};
}

std::optional<Frame> Session::ping(uint64_t token) {
    if (phase_ != Phase::Ready) return std::nullopt;
    pending_ = token;
    phase_ = Phase::AwaitPong;
    return Frame{Kind::Ping, token};
}

bool Session::ready() const { return phase_ == Phase::Ready || phase_ == Phase::AwaitPong; }

Received Session::receive(Frame frame) {
    if (phase_ == Phase::AwaitHello && frame == Frame{Kind::Hello}) {
        phase_ = Phase::Ready;
        return {Event::Ready, Frame{Kind::HelloAck}};
    }
    if (phase_ == Phase::AwaitAck && frame == Frame{Kind::HelloAck}) {
        phase_ = Phase::Ready;
        return {Event::Ready, std::nullopt};
    }
    if (ready() && frame.kind == Kind::Ping) return {Event::Reply, Frame{Kind::Pong, frame.token}};
    if (phase_ == Phase::AwaitPong && frame == Frame{Kind::Pong, pending_}) {
        phase_ = Phase::Ready;
        return {Event::Pong, std::nullopt};
    }
    return {};
}

} // namespace groove
