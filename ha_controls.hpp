#pragma once

#include <cstdint>

enum class FeedChannel : uint8_t {
    A = 0,
    B = 1
};

struct FeedHealth {
    uint64_t last_seq = 0;
    uint64_t last_recv_ns = 0;
    uint64_t gap_count = 0;
};

class ActivePassiveArbiter {
public:
    void setFailoverStaleNs(uint64_t ns) { stale_ns_ = ns; }

    FeedChannel active() const { return active_; }

    void onPacket(FeedChannel ch, uint64_t seq, uint64_t recv_ns, bool gap_detected) {
        FeedHealth& h = (ch == FeedChannel::A) ? a_ : b_;
        h.last_seq = seq;
        h.last_recv_ns = recv_ns;
        if (gap_detected) ++h.gap_count;

        maybeFailover(recv_ns);
    }

    bool accept(FeedChannel ch) const {
        return ch == active_;
    }

private:
    void maybeFailover(uint64_t now_ns) {
        FeedHealth& act = (active_ == FeedChannel::A) ? a_ : b_;
        FeedHealth& pas = (active_ == FeedChannel::A) ? b_ : a_;

        const bool active_stale =
            (act.last_recv_ns == 0) || (now_ns > act.last_recv_ns + stale_ns_);
        const bool passive_fresh =
            (pas.last_recv_ns != 0) && (now_ns <= pas.last_recv_ns + stale_ns_);

        if (active_stale && passive_fresh) {
            active_ = (active_ == FeedChannel::A) ? FeedChannel::B : FeedChannel::A;
            return;
        }

        // If active has significantly more gaps than passive, fail over.
        if (act.gap_count > pas.gap_count + gap_lead_threshold_) {
            active_ = (active_ == FeedChannel::A) ? FeedChannel::B : FeedChannel::A;
        }
    }

    FeedChannel active_ = FeedChannel::A;
    FeedHealth a_{};
    FeedHealth b_{};
    uint64_t stale_ns_ = 1'000'000'000ULL; // 1s
    uint64_t gap_lead_threshold_ = 10;
};
