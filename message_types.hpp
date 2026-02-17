#pragma once

/**
 * Market Data Message Types
 * ==========================
 * Common structures for parsed market data across protocols.
 * All prices stored as integers (scaled by 10^8 for precision).
 * All timestamps in nanoseconds since Unix epoch.
 */

#include <cstdint>
#include <cstring>
#include <array>

// ─── Price Representation ─────────────────────────────────────────────────────
// Store prices as int64 scaled by PRICE_SCALE to avoid floating point
// e.g., $5000.25 = 500025000000 (8 decimal places)
static constexpr int64_t PRICE_SCALE         = 100000000LL;  // 10^8
static constexpr int      PRICE_DECIMALS      = 8;
static constexpr int64_t  PRICE_NULL          = INT64_MIN;
static constexpr int64_t  QUANTITY_NULL       = INT64_MIN;

// ─── Symbol Type ──────────────────────────────────────────────────────────────
struct Symbol {
    char     data[8];   // Up to 8-char symbol (null-padded)
    uint32_t id;        // Internal numeric ID for fast lookup

    Symbol() : id(0) { memset(data, 0, sizeof(data)); }
    explicit Symbol(const char* s) : id(0) {
        memset(data, 0, sizeof(data));
        if (s) {
            strncpy(data, s, sizeof(data));
        }
    }

    bool operator==(const Symbol& o) const {
        return memcmp(data, o.data, sizeof(data)) == 0;
    }

    const char* str() const { return data; }
};

// ─── Side ─────────────────────────────────────────────────────────────────────
enum class Side : uint8_t {
    BID     = 0,
    ASK     = 1,
    UNKNOWN = 255
};

// ─── Message Types ────────────────────────────────────────────────────────────
enum class MsgType : uint8_t {
    UNKNOWN        = 0,
    // LOB Updates
    ADD_ORDER      = 1,
    MODIFY_ORDER   = 2,
    CANCEL_ORDER   = 3,
    TRADE          = 4,
    // Book State
    BOOK_CLEAR     = 5,
    SNAPSHOT_BEGIN = 6,
    SNAPSHOT_END   = 7,
    // Market Status
    TRADING_STATUS = 8,
    HALT           = 9,
    // Control
    HEARTBEAT      = 10,
    SEQUENCE_RESET = 11,
};

// ─── Add Order Message ────────────────────────────────────────────────────────
struct alignas(64) AddOrderMsg {
    MsgType  type        = MsgType::ADD_ORDER;
    Side     side        = Side::UNKNOWN;
    uint16_t padding     = 0;
    uint32_t symbol_id   = 0;
    uint64_t order_id    = 0;
    uint64_t timestamp   = 0;   // Nanoseconds
    int64_t  price       = PRICE_NULL;
    int64_t  quantity    = QUANTITY_NULL;
    uint32_t sequence    = 0;   // Message sequence number
    char     symbol[8]   = {};
};

// ─── Modify Order Message ─────────────────────────────────────────────────────
struct alignas(64) ModifyOrderMsg {
    MsgType  type        = MsgType::MODIFY_ORDER;
    Side     side        = Side::UNKNOWN;
    uint16_t padding     = 0;
    uint32_t symbol_id   = 0;
    uint64_t order_id    = 0;
    uint64_t new_order_id = 0;   // Used by ITCH order replace ('U')
    uint64_t timestamp   = 0;
    int64_t  new_price   = PRICE_NULL;
    int64_t  new_qty     = QUANTITY_NULL;
    int64_t  old_price   = PRICE_NULL;
    int64_t  old_qty     = QUANTITY_NULL;
    uint32_t sequence    = 0;
};

// ─── Cancel Order Message ─────────────────────────────────────────────────────
struct alignas(32) CancelOrderMsg {
    MsgType  type        = MsgType::CANCEL_ORDER;
    Side     side        = Side::UNKNOWN;
    uint16_t padding     = 0;
    uint32_t symbol_id   = 0;
    uint64_t order_id    = 0;
    uint64_t timestamp   = 0;
    int64_t  price       = PRICE_NULL;
    int64_t  quantity    = QUANTITY_NULL;
    uint32_t sequence    = 0;
};

// ─── Trade Message ────────────────────────────────────────────────────────────
struct alignas(64) TradeMsg {
    MsgType  type          = MsgType::TRADE;
    Side     aggressor_side = Side::UNKNOWN;
    uint16_t padding       = 0;
    uint32_t symbol_id     = 0;
    uint64_t trade_id      = 0;
    uint64_t buy_order_id  = 0;
    uint64_t sell_order_id = 0;
    uint64_t timestamp     = 0;
    int64_t  price         = PRICE_NULL;
    int64_t  quantity      = QUANTITY_NULL;
    uint32_t sequence      = 0;
};

// ─── Trading Status Message ───────────────────────────────────────────────────
enum class TradingState : uint8_t {
    UNKNOWN   = 0,
    HALTED    = 1,
    PAUSED    = 2,
    QUOTATION = 3,
    TRADING   = 4,
    AUCTION   = 5,
    CLOSED    = 6,
};

struct alignas(32) TradingStatusMsg {
    MsgType      type      = MsgType::TRADING_STATUS;
    TradingState state     = TradingState::UNKNOWN;
    uint16_t     padding   = 0;
    uint32_t     symbol_id = 0;
    uint64_t     timestamp = 0;
    uint32_t     sequence  = 0;
    char         symbol[8] = {};
};

// ─── Parsed Message Union ─────────────────────────────────────────────────────
struct ParsedMessage {
    MsgType type = MsgType::UNKNOWN;

    union {
        AddOrderMsg     add;
        ModifyOrderMsg  modify;
        CancelOrderMsg  cancel;
        TradeMsg        trade;
        TradingStatusMsg status;
    };

    ParsedMessage() : type(MsgType::UNKNOWN) {
        memset(&add, 0, sizeof(add));
    }
};

// ─── Parse Statistics ─────────────────────────────────────────────────────────
struct ParseStats {
    uint64_t total_messages     = 0;
    uint64_t add_orders         = 0;
    uint64_t modify_orders      = 0;
    uint64_t cancel_orders      = 0;
    uint64_t trades             = 0;
    uint64_t trading_status     = 0;
    uint64_t unknown_messages   = 0;
    uint64_t parse_errors       = 0;
    uint64_t sequence_gaps      = 0;
    uint64_t bytes_processed    = 0;
    uint64_t parse_time_ns      = 0;    // Total parse time

    double messagesPerSecond(double elapsed_seconds) const {
        return total_messages / elapsed_seconds;
    }

    double bytesPerSecond(double elapsed_seconds) const {
        return bytes_processed / elapsed_seconds;
    }

    double avgNsPerMessage() const {
        if (total_messages == 0) return 0;
        return (double)parse_time_ns / total_messages;
    }

    void reset() { memset(this, 0, sizeof(ParseStats)); }
};
