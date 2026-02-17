#pragma once

#include "mdp3_parser.hpp"

#include <cstdint>
#include <functional>

enum class MDP3Channel : uint8_t {
    A = 0,
    B = 1
};

struct MDP3Gap {
    MDP3Channel channel = MDP3Channel::A;
    uint32_t expected_seq = 0;
    uint32_t received_seq = 0;
};

class MDP3SessionManager {
public:
    using GapCallback = std::function<void(const MDP3Gap&)>;

    MDP3::MDP3Parser& parser() { return parser_; }
    const MDP3::MDP3Parser& parser() const { return parser_; }

    void onGap(GapCallback cb) { on_gap_ = std::move(cb); }

    // Feed one UDP packet for the given channel.
    bool onPacket(MDP3Channel channel, const uint8_t* packet, size_t len) {
        if (!packet || len < 12) return false;

        const uint32_t seq = readLE32(packet);
        ChannelState& st = state(channel);
        if (st.expected_seq != 0 && seq != st.expected_seq) {
            ++st.gaps;
            in_recovery_ = true;
            if (on_gap_) {
                on_gap_(MDP3Gap{channel, st.expected_seq, seq});
            }
        }
        st.expected_seq = seq + 1;

        // Parse payload regardless: downstream can decide to discard while
        // in_recovery_ if strict sequencing is required.
        parser_.parsePacket(packet, len);
        return true;
    }

    // Call after external snapshot+incremental sync has been applied.
    void markRecovered() { in_recovery_ = false; }
    bool inRecovery() const { return in_recovery_; }

    uint64_t gapCount(MDP3Channel ch) const {
        return (ch == MDP3Channel::A) ? a_.gaps : b_.gaps;
    }

private:
    static uint32_t readLE32(const uint8_t* p) {
        uint32_t v = 0;
        v |= (uint32_t)p[0];
        v |= (uint32_t)p[1] << 8;
        v |= (uint32_t)p[2] << 16;
        v |= (uint32_t)p[3] << 24;
        return v;
    }

    struct ChannelState {
        uint32_t expected_seq = 0;
        uint64_t gaps = 0;
    };

    ChannelState& state(MDP3Channel ch) {
        return (ch == MDP3Channel::A) ? a_ : b_;
    }

    MDP3::MDP3Parser parser_{};
    ChannelState a_{};
    ChannelState b_{};
    GapCallback on_gap_{};
    bool in_recovery_ = false;
};
