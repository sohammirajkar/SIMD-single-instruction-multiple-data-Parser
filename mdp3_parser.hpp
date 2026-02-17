#pragma once

/**
 * CME MDP 3.0 (Market Data Platform) SIMD Parser
 * ================================================
 * Parses CME Globex MDP 3.0 binary SBE (Simple Binary Encoding) messages.
 * Used for ES, NQ, CL, GC futures — the most traded derivatives globally.
 *
 * MDP 3.0 Protocol Details:
 *  - SBE encoding: fixed-width, little-endian (opposite of ITCH!)
 *  - UDP multicast delivery
 *  - Two channels: Incremental (A/B) + Snapshot
 *  - Sequence numbers per channel
 *  - Price exponent: mantissa × 10^exponent (variable scaling)
 *
 * Key Difference vs ITCH:
 *  - ITCH:  Big-endian, fixed price decimals (4)
 *  - MDP3:  Little-endian, variable exponent prices
 *  - MDP3:  Messages grouped in packets (multiple per UDP packet)
 *
 * Performance target: > 3 million messages/second
 * (CME sends ~2M msg/sec peak on ES channel)
 */

#include "simd_utils.hpp"
#include "message_types.hpp"
#include <functional>
#include <cstdint>
#include <cstring>
#include <array>

namespace MDP3 {

// ─── MDP3 Template IDs ───────────────────────────────────────────────────────
static constexpr uint16_t TEMPLATE_ORDER_BOOK_INC  = 46;
static constexpr uint16_t TEMPLATE_TRADE_SUMMARY   = 48;
static constexpr uint16_t TEMPLATE_BOOK_SNAPSHOT   = 38;
static constexpr uint16_t TEMPLATE_CHANNEL_RESET   = 4;
static constexpr uint16_t TEMPLATE_SECURITY_STATUS = 30;
static constexpr uint16_t TEMPLATE_IMBALANCE        = 37;

// ─── MDP3 Message Header (Little-Endian) ─────────────────────────────────────
// Binary SBE header is 4 bytes per message
struct MDP3MsgHeader {
    uint16_t block_length;   // Length of root block
    uint16_t template_id;    // Message type identifier
    uint16_t schema_id;      // Schema ID (always 1)
    uint16_t version;        // Schema version
};

// ─── MDP3 Packet Header ───────────────────────────────────────────────────────
// 12-byte header on each UDP packet
struct MDP3PacketHeader {
    uint32_t seq_num;        // Sequence number of first message
    uint64_t send_time;      // Nanoseconds since Unix epoch
};

// ─── MDP3 Price Representation ────────────────────────────────────────────────
// MDP3 uses PRICE_OPTIONAL: mantissa (int64) + exponent (int8)
// Final price = mantissa * 10^exponent
// e.g., mantissa=500025, exponent=-2 → price=5000.25

FORCE_INLINE int64_t mdp3PriceToScaled(int64_t mantissa, int8_t exponent) {
    if (mantissa == INT64_MIN) return PRICE_NULL;   // NULL price in MDP3

    // Convert to our fixed 8-decimal format
    // Our target: price × 10^8
    // Input: mantissa × 10^exponent
    // Result = mantissa × 10^exponent × 10^8 = mantissa × 10^(8 + exponent)

    int scale = PRICE_DECIMALS + exponent;

    if (scale >= 0 && scale <= 18) {
        // Multiply by power of 10
        static const int64_t pow10[] = {
            1LL, 10LL, 100LL, 1000LL, 10000LL, 100000LL,
            1000000LL, 10000000LL, 100000000LL, 1000000000LL,
            10000000000LL, 100000000000LL, 1000000000000LL,
            10000000000000LL, 100000000000000LL,
            1000000000000000LL, 10000000000000000LL,
            100000000000000000LL, 1000000000000000000LL
        };
        return mantissa * pow10[scale];
    } else if (scale < 0 && scale >= -18) {
        // Divide by power of 10
        static const int64_t pow10[] = {
            1LL, 10LL, 100LL, 1000LL, 10000LL, 100000LL,
            1000000LL, 10000000LL, 100000000LL, 1000000000LL
        };
        return mantissa / pow10[-scale];
    }

    return PRICE_NULL;
}

// ─── MDP3 SBE Field Reading (Little-Endian) ───────────────────────────────────

// MDP3 is little-endian — no byte swapping needed on x86!
FORCE_INLINE uint8_t  readLE8 (const uint8_t* p) { return *p; }
FORCE_INLINE uint16_t readLE16(const uint8_t* p) {
    uint16_t v; memcpy(&v, p, 2); return v;
}
FORCE_INLINE uint32_t readLE32(const uint8_t* p) {
    uint32_t v; memcpy(&v, p, 4); return v;
}
FORCE_INLINE int32_t  readSLE32(const uint8_t* p) {
    int32_t v; memcpy(&v, p, 4); return v;
}
FORCE_INLINE uint64_t readLE64(const uint8_t* p) {
    uint64_t v; memcpy(&v, p, 8); return v;
}
FORCE_INLINE int64_t  readSLE64(const uint8_t* p) {
    int64_t v; memcpy(&v, p, 8); return v;
}

/**
 * SIMD batch read of 4 x 32-bit little-endian values.
 * Used to extract price, qty, order_id simultaneously.
 * No byte swapping needed for little-endian on x86!
 */
FORCE_INLINE void readLE32_4x(const uint8_t* src, uint32_t* dst) {
#if SIMD_HAS_X86_INTRINSICS
    __m128i data = _mm_loadu_si128((__m128i*)src);
    _mm_storeu_si128((__m128i*)dst, data);
#else
    memcpy(dst, src, 16);
#endif
}

// ─── MDP3 Update Actions ─────────────────────────────────────────────────────
enum class UpdateAction : uint8_t {
    NEW    = 0,
    CHANGE = 1,
    DELETE = 2,
};

// ─── MDP3 Entry Types ─────────────────────────────────────────────────────────
enum class EntryType : char {
    BID         = '0',
    ASK         = '1',
    TRADE       = '2',
    OPEN        = '4',
    SETTLE      = '6',
    HIGH_PRICE  = '7',
    LOW_PRICE   = '8',
    TRADE_VOL   = 'B',
    OPEN_INT    = 'C',
};

// ─── MDP3 Callbacks ───────────────────────────────────────────────────────────
using AddOrderCallback    = std::function<void(const AddOrderMsg&)>;
using ModifyOrderCallback = std::function<void(const ModifyOrderMsg&)>;
using CancelOrderCallback = std::function<void(const CancelOrderMsg&)>;
using TradeCallback       = std::function<void(const TradeMsg&)>;
using StatusCallback      = std::function<void(const TradingStatusMsg&)>;
using ResetCallback       = std::function<void(uint32_t symbol_id)>;

// ─── MDP3 Parser ─────────────────────────────────────────────────────────────
class MDP3Parser {
public:

    AddOrderCallback    on_add;
    ModifyOrderCallback on_modify;
    CancelOrderCallback on_cancel;
    TradeCallback       on_trade;
    StatusCallback      on_status;
    ResetCallback       on_reset;

    /**
     * Parse one MDP3 UDP packet (may contain multiple messages).
     * Returns bytes consumed.
     *
     * Packet structure:
     *  [12-byte packet header]
     *  [8-byte msg header][msg body]
     *  [8-byte msg header][msg body]
     *  ... (multiple messages per packet)
     */
    size_t parsePacket(const uint8_t* packet, size_t len) {
        if (UNLIKELY(len < sizeof(MDP3PacketHeader))) return 0;

        // Parse packet header (12 bytes)
        MDP3PacketHeader pkt_hdr;
        pkt_hdr.seq_num   = readLE32(packet);
        pkt_hdr.send_time = readLE64(packet + 4);

        // Check sequence gap
        if (last_seq_ > 0 && pkt_hdr.seq_num != last_seq_ + 1) {
            ++stats_.sequence_gaps;
            // Gap detected — signal recovery needed
        }
        last_seq_ = pkt_hdr.seq_num;

        const uint8_t* p   = packet + sizeof(MDP3PacketHeader);
        const uint8_t* end = packet + len;

        // Parse all messages in packet
        while (p + 8 <= end) {
            // 8-byte SBE message header
            MDP3MsgHeader msg_hdr;
            msg_hdr.block_length = readLE16(p);
            msg_hdr.template_id  = readLE16(p + 2);
            msg_hdr.schema_id    = readLE16(p + 4);
            msg_hdr.version      = readLE16(p + 6);

            p += 8;   // Skip header

            if (p + msg_hdr.block_length > end) break;

            // Dispatch by template ID
            size_t consumed = dispatchMessage(
                p, msg_hdr.template_id,
                msg_hdr.block_length,
                pkt_hdr.send_time,
                (size_t)(end - p)
            );

            if (consumed == 0 || p + consumed > end) {
                ++stats_.parse_errors;
                break;
            }
            p += consumed;
            ++stats_.total_messages;
        }

        stats_.bytes_processed += len;
        return len;
    }

    const ParseStats& stats() const { return stats_; }
    void resetStats() { stats_.reset(); }

private:

    ParseStats stats_;
    uint32_t   last_seq_ = 0;

    // ─── Message Dispatcher ────────────────────────────────────────────────
    FORCE_INLINE size_t dispatchMessage(
        const uint8_t* body,
        uint16_t       template_id,
        uint16_t       block_length,
        uint64_t       timestamp,
        size_t         remaining)
    {
        if (remaining < block_length) {
            ++stats_.parse_errors;
            return 0;
        }

        switch (template_id) {
            case TEMPLATE_ORDER_BOOK_INC:
                return parseOrderBookInc(body, block_length, timestamp, remaining);
            case TEMPLATE_TRADE_SUMMARY:
                return parseTradeSummary(body, block_length, timestamp, remaining);
            case TEMPLATE_BOOK_SNAPSHOT:
                return parseBookSnapshot(body, block_length, timestamp, remaining);
            case TEMPLATE_CHANNEL_RESET:
                parseChannelReset(body, timestamp);
                return block_length;
            case TEMPLATE_SECURITY_STATUS:
                parseSecurityStatus(body, timestamp);
                return block_length;
            default:
                ++stats_.unknown_messages;
                return block_length;
        }
    }

    // ─── Order Book Incremental Refresh ───────────────────────────────────
    /**
     * MDP3 Order Book Incremental Refresh (Template 46):
     *
     *  Root Block:
     *   Offset  Size  Field
     *   0       4     TransactTime (nanoseconds offset)
     *   4       4     MatchEventIndicator (bit flags)
     *
     *  Repeating Group (MDIncGrp):
     *   Offset  Size  Field
     *   0       8     ManualOrderIndicator
     *   8       8     OrderID
     *   16      8     MDOrderPriority (queue position!)
     *   24      8     MDEntryPx.mantissa
     *   32      1     MDEntryPx.exponent
     *   33      4     MDDisplayQty
     *   37      4     SecurityID
     *   41      1     MDUpdateAction (0=New, 1=Change, 2=Delete)
     *   42      1     MDEntryType ('0'=Bid, '1'=Ask, '2'=Trade)
     */
    size_t parseOrderBookInc(
        const uint8_t* body,
        uint16_t       block_length,
        uint64_t       timestamp,
        size_t         remaining)
    {
        if (block_length < 4) {
            ++stats_.parse_errors;
            return block_length;
        }
        if (remaining < (size_t)block_length + 3) {
            ++stats_.parse_errors;
            return 0;
        }

        // Parse repeating group header
        // Group count is after root block
        uint16_t group_block_len = readLE16(body + block_length);
        uint8_t  num_in_group    = readLE8(body + block_length + 2);
        if (group_block_len == 0) {
            ++stats_.parse_errors;
            return block_length + 3;
        }
        size_t consumed = (size_t)block_length + 3 + (size_t)group_block_len * num_in_group;
        if (consumed > remaining) {
            ++stats_.parse_errors;
            return 0;
        }

        const uint8_t* entry = body + block_length + 3;

        for (int i = 0; i < num_in_group; i++) {
            parseIncEntry(entry, timestamp);
            entry += group_block_len;
        }

        return consumed;
    }

    FORCE_INLINE void parseIncEntry(
        const uint8_t* entry,
        uint64_t       timestamp)
    {
        uint64_t  order_id      = readLE64(entry + 8);
        uint64_t  queue_priority = readLE64(entry + 16);   // MDP3 provides this!
        int64_t   px_mantissa   = readSLE64(entry + 24);
        int8_t    px_exponent   = (int8_t)readLE8(entry + 32);
        int32_t   qty           = readSLE32(entry + 33);
        uint32_t  security_id   = readLE32(entry + 37);
        uint8_t   update_action = readLE8(entry + 41);
        char      entry_type    = (char)readLE8(entry + 42);

        int64_t price = mdp3PriceToScaled(px_mantissa, px_exponent);

        switch (static_cast<UpdateAction>(update_action)) {
            case UpdateAction::NEW:
                if (entry_type == '0' || entry_type == '1') {
                    AddOrderMsg msg;
                    msg.timestamp = timestamp;
                    msg.order_id  = order_id;
                    msg.side      = (entry_type == '0') ? Side::BID : Side::ASK;
                    msg.price     = price;
                    msg.quantity  = qty;
                    msg.symbol_id = security_id;
                    // queue_priority = MDP3 tells us exact queue position
                    // This is GOLD for hybrid ES/NQ strategies
                    (void)queue_priority;
                    if (on_add) on_add(msg);
                    ++stats_.add_orders;
                } else if (entry_type == '2') {
                    TradeMsg msg;
                    msg.timestamp = timestamp;
                    msg.trade_id  = order_id;
                    msg.price     = price;
                    msg.quantity  = qty;
                    msg.symbol_id = security_id;
                    if (on_trade) on_trade(msg);
                    ++stats_.trades;
                }
                break;

            case UpdateAction::CHANGE:
            {
                ModifyOrderMsg msg;
                msg.timestamp = timestamp;
                msg.order_id  = order_id;
                msg.new_price = price;
                msg.new_qty   = qty;
                msg.symbol_id = security_id;
                if (on_modify) on_modify(msg);
                ++stats_.modify_orders;
                break;
            }

            case UpdateAction::DELETE:
            {
                CancelOrderMsg msg;
                msg.timestamp = timestamp;
                msg.order_id  = order_id;
                msg.price     = price;
                msg.quantity  = qty;
                msg.symbol_id = security_id;
                if (on_cancel) on_cancel(msg);
                ++stats_.cancel_orders;
                break;
            }
        }
    }

    // ─── Trade Summary ─────────────────────────────────────────────────────
    size_t parseTradeSummary(
        const uint8_t* body,
        uint16_t       block_length,
        uint64_t       timestamp,
        size_t         remaining)
    {
        if (block_length < 17) {
            ++stats_.parse_errors;
            return block_length;
        }
        if (remaining < block_length) {
            ++stats_.parse_errors;
            return 0;
        }

        int64_t  px_mantissa = readSLE64(body);
        int8_t   px_exponent = (int8_t)readLE8(body + 8);
        int32_t  qty         = readSLE32(body + 9);
        uint32_t security_id = readLE32(body + 13);

        TradeMsg msg;
        msg.timestamp = timestamp;
        msg.price     = mdp3PriceToScaled(px_mantissa, px_exponent);
        msg.quantity  = qty;
        msg.symbol_id = security_id;

        if (on_trade) on_trade(msg);
        ++stats_.trades;
        return block_length;
    }

    // ─── Book Snapshot ─────────────────────────────────────────────────────
    size_t parseBookSnapshot(
        const uint8_t* body,
        uint16_t       block_length,
        uint64_t       timestamp,
        size_t         remaining)
    {
        if (block_length < 4 || remaining < block_length) {
            ++stats_.parse_errors;
            return 0;
        }
        // Snapshot signals book rebuild needed
        uint32_t security_id = readLE32(body);
        if (on_reset) on_reset(security_id);
        (void)timestamp;
        return block_length;
    }

    // ─── Channel Reset ─────────────────────────────────────────────────────
    void parseChannelReset(const uint8_t* body, uint64_t timestamp) {
        (void)body;
        (void)timestamp;
        if (on_reset) on_reset(0);   // 0 = all symbols
    }

    // ─── Security Status ───────────────────────────────────────────────────
    void parseSecurityStatus(const uint8_t* body, uint64_t timestamp) {
        uint32_t    security_id = readLE32(body);
        uint8_t     state_code  = readLE8(body + 4);

        TradingStatusMsg msg;
        msg.timestamp  = timestamp;
        msg.symbol_id  = security_id;

        // MDP3 trading states
        switch (state_code) {
            case 17: msg.state = TradingState::TRADING;   break;
            case 18: msg.state = TradingState::HALTED;    break;
            case 20: msg.state = TradingState::AUCTION;   break;
            default: msg.state = TradingState::UNKNOWN;   break;
        }

        if (on_status) on_status(msg);
        ++stats_.trading_status;
    }
};

} // namespace MDP3
