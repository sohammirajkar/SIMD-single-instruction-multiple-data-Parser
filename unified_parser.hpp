#pragma once

/**
 * Unified Market Data Parser + Benchmark Harness
 * ================================================
 * Wraps ITCH, FIX, and MDP3 parsers with:
 *  - Auto-protocol detection
 *  - Performance benchmarking
 *  - Cache-friendly message batching
 *  - Latency histogram tracking
 */

#include "simd_utils.hpp"
#include "message_types.hpp"
#include "itch_parser.hpp"
#include "fix_parser.hpp"
#include "mdp3_parser.hpp"

#include <chrono>
#include <array>
#include <cstdint>
#include <cstring>
#include <functional>
#include <algorithm>

// ─── Timestamp ────────────────────────────────────────────────────────────────
FORCE_INLINE uint64_t parseTimerNow() {
#if SIMD_HAS_X86_INTRINSICS && defined(_MSC_VER)
    return __rdtsc();
#elif SIMD_HAS_X86_INTRINSICS
    uint32_t lo = 0, hi = 0;
    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
#else
    auto now = std::chrono::steady_clock::now().time_since_epoch();
    return (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();
#endif
}

FORCE_INLINE uint64_t parseElapsedNs(uint64_t t0, uint64_t t1) {
#if SIMD_HAS_X86_INTRINSICS
    // Approximate cycles->ns conversion on 3GHz class CPUs.
    return (t1 - t0) / 3;
#else
    return t1 - t0;
#endif
}

// ─── Latency Histogram ────────────────────────────────────────────────────────
struct LatencyHistogram {
    static constexpr int NUM_BUCKETS = 512;   // 0-511 nanoseconds
    std::array<uint64_t, NUM_BUCKETS> buckets{};
    uint64_t overflow = 0;     // > NUM_BUCKETS ns
    uint64_t total    = 0;
    uint64_t sum_ns   = 0;     // For mean calculation

    void record(uint64_t ns) {
        ++total;
        sum_ns += ns;
        if (LIKELY(ns < NUM_BUCKETS)) {
            ++buckets[ns];
        } else {
            ++overflow;
        }
    }

    double mean()   const { return total ? (double)sum_ns / total : 0; }

    uint64_t percentile(double pct) const {
        if (total == 0) return 0;
        uint64_t target = (uint64_t)(total * pct / 100.0);
        uint64_t cumulative = 0;
        for (int i = 0; i < NUM_BUCKETS; i++) {
            cumulative += buckets[i];
            if (cumulative >= target) return i;
        }
        return NUM_BUCKETS + 1;
    }

    uint64_t p50()  const { return percentile(50.0); }
    uint64_t p95()  const { return percentile(95.0); }
    uint64_t p99()  const { return percentile(99.0); }
    uint64_t p999() const { return percentile(99.9); }

    void reset() {
        buckets.fill(0);
        overflow = total = sum_ns = 0;
    }

    void print(const char* label) const {
        printf("=== Latency: %s ===\n", label);
        printf("  Count:  %llu msgs\n", (unsigned long long)total);
        printf("  Mean:   %.1f ns\n",   mean());
        printf("  P50:    %llu ns\n",   (unsigned long long)p50());
        printf("  P95:    %llu ns\n",   (unsigned long long)p95());
        printf("  P99:    %llu ns\n",   (unsigned long long)p99());
        printf("  P99.9:  %llu ns\n",   (unsigned long long)p999());
        printf("  >511ns: %llu msgs\n", (unsigned long long)overflow);
    }
};

// ─── Protocol Detection ───────────────────────────────────────────────────────
enum class Protocol {
    UNKNOWN,
    ITCH_50,
    FIX_42,
    FIX_44,
    MDP3,
};

FORCE_INLINE Protocol detectProtocol(const uint8_t* buf, size_t len) {
    if (len < 4) return Protocol::UNKNOWN;

    // FIX: starts with "8=FI"
    if (buf[0] == '8' && buf[1] == '=' && buf[2] == 'F' && buf[3] == 'I') {
        if (len > 8 && buf[6] == '4' && buf[7] == '.') {
            return buf[8] == '2' ? Protocol::FIX_42 : Protocol::FIX_44;
        }
        return Protocol::FIX_44;
    }

    // ITCH: first 2 bytes are message length, followed by single-char type
    // Types: 'A','F','E','C','X','D','U','P','Q','B','H','S' etc.
    if (len > 2) {
        char msg_type = (char)buf[2];
        if (msg_type == 'A' || msg_type == 'F' || msg_type == 'D' ||
            msg_type == 'U' || msg_type == 'X' || msg_type == 'E' ||
            msg_type == 'P' || msg_type == 'H' || msg_type == 'S') {
            return Protocol::ITCH_50;
        }
    }

    // MDP3: first 4 bytes are sequence number (any uint32 is valid),
    // followed by 8-byte timestamp. Check if it looks like an SBE template.
    // Template IDs are typically 1-100 for MDP3
    if (len > 16) {
        uint16_t template_id = 0;
        memcpy(&template_id, buf + 14, 2);   // After 12-byte pkt hdr + 2
        if (template_id >= 1 && template_id <= 200) {
            return Protocol::MDP3;
        }
    }

    return Protocol::UNKNOWN;
}

// ─── Unified Parser ───────────────────────────────────────────────────────────
class UnifiedParser {
public:

    // ─── Callbacks (set before parsing) ──────────────────────────────────
    std::function<void(const AddOrderMsg&)>     on_add;
    std::function<void(const ModifyOrderMsg&)>  on_modify;
    std::function<void(const CancelOrderMsg&)>  on_cancel;
    std::function<void(const TradeMsg&)>        on_trade;
    std::function<void(const TradingStatusMsg&)> on_status;

    UnifiedParser() {
        // Wire up sub-parsers
        itch_.on_add    = [this](const AddOrderMsg& m)     { if(on_add)    on_add(m);    };
        itch_.on_cancel = [this](const CancelOrderMsg& m)  { if(on_cancel) on_cancel(m); };
        itch_.on_trade  = [this](const TradeMsg& m)        { if(on_trade)  on_trade(m);  };
        itch_.on_status = [this](const TradingStatusMsg& m){ if(on_status) on_status(m); };

        // FIXParser uses pull model (toInternalMsg) rather than push callbacks

        mdp3_.on_add    = [this](const AddOrderMsg& m)     { if(on_add)    on_add(m);    };
        mdp3_.on_modify = [this](const ModifyOrderMsg& m)  { if(on_modify) on_modify(m); };
        mdp3_.on_cancel = [this](const CancelOrderMsg& m)  { if(on_cancel) on_cancel(m); };
        mdp3_.on_trade  = [this](const TradeMsg& m)        { if(on_trade)  on_trade(m);  };
        mdp3_.on_status = [this](const TradingStatusMsg& m){ if(on_status) on_status(m); };
    }

    /**
     * Parse buffer with automatic protocol detection.
     * Returns bytes consumed.
     */
    size_t parse(const uint8_t* buf, size_t len, Protocol hint = Protocol::UNKNOWN) {
        uint64_t t0 = parseTimerNow();

        Protocol proto = (hint != Protocol::UNKNOWN)
                       ? hint
                       : detectProtocol(buf, len);

        size_t consumed = 0;

        switch (proto) {
            case Protocol::ITCH_50:
                consumed = itch_.parseBuffer(buf, len);
                break;
            case Protocol::FIX_42:
            case Protocol::FIX_44: {
                FIX::FIXMessage msg;
                int c = fix_.parseMessage((const char*)buf, len, msg);
                consumed = (c > 0) ? (size_t)c : 0;
                if (c > 0) {
                    ParsedMessage parsed;
                    MsgType m = fix_.toInternalMsg(msg, parsed);
                    dispatchFIXMessage(m, parsed);
                }
                break;
            }
            case Protocol::MDP3:
                consumed = mdp3_.parsePacket(buf, len);
                break;
            default:
                ++unknown_protocol_count_;
                break;
        }

        uint64_t t1 = parseTimerNow();
        latency_.record(parseElapsedNs(t0, t1));

        return consumed;
    }

    // ─── Performance Reporting ────────────────────────────────────────────
    const LatencyHistogram& latencyHistogram() const { return latency_; }

    void printStats() const {
        latency_.print("Market Data Parse");
        printf("  Protocol detection failures: %llu\n",
               (unsigned long long)unknown_protocol_count_);

        auto& is = itch_.stats();
        auto& ms = mdp3_.stats();

        printf("\n=== ITCH Stats ===\n");
        printf("  Total:    %llu msgs\n", (unsigned long long)is.total_messages);
        printf("  Add:      %llu\n",      (unsigned long long)is.add_orders);
        printf("  Cancel:   %llu\n",      (unsigned long long)is.cancel_orders);
        printf("  Trade:    %llu\n",      (unsigned long long)is.trades);
        printf("  Avg:      %.1f ns/msg\n", is.avgNsPerMessage());

        printf("\n=== MDP3 Stats ===\n");
        printf("  Total:    %llu msgs\n", (unsigned long long)ms.total_messages);
        printf("  Add:      %llu\n",      (unsigned long long)ms.add_orders);
        printf("  Cancel:   %llu\n",      (unsigned long long)ms.cancel_orders);
        printf("  Trade:    %llu\n",      (unsigned long long)ms.trades);
        printf("  Gaps:     %llu\n",      (unsigned long long)ms.sequence_gaps);
    }

    void resetStats() {
        itch_.resetStats();
        mdp3_.resetStats();
        latency_.reset();
        unknown_protocol_count_ = 0;
    }

private:
    void dispatchFIXMessage(MsgType type, const ParsedMessage& parsed) {
        switch (type) {
            case MsgType::ADD_ORDER:
                if (on_add) on_add(parsed.add);
                break;
            case MsgType::MODIFY_ORDER:
                if (on_modify) on_modify(parsed.modify);
                break;
            case MsgType::CANCEL_ORDER:
                if (on_cancel) on_cancel(parsed.cancel);
                break;
            case MsgType::TRADE:
                if (on_trade) on_trade(parsed.trade);
                break;
            case MsgType::TRADING_STATUS:
                if (on_status) on_status(parsed.status);
                break;
            default:
                break;
        }
    }

    ITCH::ITCH50Parser itch_;
    FIX::FIXParser     fix_;
    MDP3::MDP3Parser   mdp3_;

    LatencyHistogram   latency_;
    uint64_t           unknown_protocol_count_ = 0;
};
