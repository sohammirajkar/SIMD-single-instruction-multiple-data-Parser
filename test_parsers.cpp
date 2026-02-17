/**
 * SIMD Parser Correctness Tests
 * ==============================
 * Validates that SIMD-accelerated parsing produces identical
 * results to scalar reference implementations.
 *
 * Critical: In HFT, a wrong price = catastrophic loss.
 * Every SIMD optimization must be verified bit-for-bit.
 */

#include "simd_utils.hpp"
#include "message_types.hpp"
#include "itch_parser.hpp"
#include "fix_parser.hpp"
#include "mdp3_parser.hpp"
#include "mdp3_session.hpp"
#include "order_book.hpp"
#include "ring_buffer.hpp"
#include "moldudp64.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cassert>
#include <vector>
#include <string>

// ─── Test Framework ───────────────────────────────────────────────────────────

int g_tests_run    = 0;
int g_tests_passed = 0;
int g_tests_failed = 0;

#define TEST_ASSERT(cond, msg) do { \
    ++g_tests_run; \
    if (cond) { \
        ++g_tests_passed; \
        printf("  ✓ %s\n", msg); \
    } else { \
        ++g_tests_failed; \
        printf("  ✗ FAIL: %s (line %d)\n", msg, __LINE__); \
    } \
} while(0)

#define TEST_ASSERT_EQ(a, b, msg) do { \
    ++g_tests_run; \
    if ((a) == (b)) { \
        ++g_tests_passed; \
        printf("  ✓ %s\n", msg); \
    } else { \
        ++g_tests_failed; \
        printf("  ✗ FAIL: %s — got %lld, expected %lld (line %d)\n", \
               msg, (long long)(a), (long long)(b), __LINE__); \
    } \
} while(0)

void testSection(const char* name) {
    printf("\n--- %s ---\n", name);
}

// ─── CPU Feature Tests ────────────────────────────────────────────────────────
void testCpuFeatures() {
    testSection("CPU Features");

    const CpuFeatures& cpu = getCpuFeatures();
    printf("  Detected: %s\n", cpu.toString().c_str());

    if (SIMD_HAS_X86_INTRINSICS) {
        TEST_ASSERT(cpu.sse42,  "SSE4.2 support (required on x86)");
        if (cpu.avx2) {
            printf("  ✓ AVX2 available (optimal performance)\n");
        } else {
            printf("  ! AVX2 not available (will use SSE4.2 path)\n");
        }
    } else {
        TEST_ASSERT(true, "Non-x86 build uses scalar fallback path");
    }
}

// ─── SIMD Integer Parsing Tests ───────────────────────────────────────────────
void testIntegerParsing() {
    testSection("SIMD Integer Parsing");

    // Test 8-digit parser
    struct TestCase { const char* str; int64_t expected; };
    TestCase cases[] = {
        {"00000000", 0},
        {"00000001", 1},
        {"12345678", 12345678},
        {"99999999", 99999999},
        {"10000000", 10000000},
        {"05000000", 5000000},
    };

    for (auto& tc : cases) {
        int64_t result = parseDigits8_SSE(tc.str);
        TEST_ASSERT_EQ(result, tc.expected, tc.str);
    }
}

// ─── Price Parsing Tests ──────────────────────────────────────────────────────
void testPriceParsing() {
    testSection("Price Parsing (Fixed Point)");

    struct PriceTest { const char* str; int64_t expected; };
    // Expected: price × 10^8
    PriceTest cases[] = {
        {"5000.25",   500025000000LL},
        {"0.00000001", 1LL},           // Minimum representable
        {"99999.99",  9999999000000LL},
        {"1",          100000000LL},
        {"0.1",        10000000LL},
        {"150.0025",  15000250000LL},
    };

    for (auto& tc : cases) {
        int64_t result = parsePrice(tc.str, PRICE_DECIMALS);
        char msg[64];
        snprintf(msg, sizeof(msg), "parsePrice(\"%s\")", tc.str);
        TEST_ASSERT_EQ(result, tc.expected, msg);
    }
}

// ─── SOH Delimiter Tests ──────────────────────────────────────────────────────
void testSOHFinder() {
    testSection("SOH Delimiter Finding");

    const char* msg =
        "8=FIX.4.4\x01""35=X\x01""34=100\x01""55=ESZ4\x01""10=123\x01";
    size_t len = strlen(msg);

    // Count SOH characters manually
    int expected_count = 0;
    for (size_t i = 0; i < len; i++) {
        if (msg[i] == '\x01') ++expected_count;
    }

    // Count using SIMD findDelimiterSSE repeatedly
    int simd_count = 0;
    const char* p = msg;
    const char* end = msg + len;
    while (p < end) {
        const char* found = findDelimiterSSE(p, end - p, '\x01');
        if (!found) break;
        ++simd_count;
        p = found + 1;
    }

    TEST_ASSERT_EQ(simd_count, expected_count, "SIMD SOH count matches scalar");

    // Test with buffer containing no delimiters
    const char* no_soh = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    const char* result = findDelimiterSSE(no_soh, strlen(no_soh), '\x01');
    TEST_ASSERT(result == nullptr, "Returns nullptr when delimiter not found");

    // Test with delimiter at start — use explicit array to avoid escape issues
    const char soh_start[] = {'\x01', 'A', 'B', 'C', '\0'};
    result = findDelimiterSSE(soh_start, 4, '\x01');
    TEST_ASSERT(result == soh_start, "Finds delimiter at position 0");

    // Test with delimiter at end — use explicit array
    const char soh_end[] = {'A', 'B', 'C', '\x01', '\0'};
    result = findDelimiterSSE(soh_end, 4, '\x01');
    TEST_ASSERT(result == soh_end + 3, "Finds delimiter at last position");
}

// ─── String Matching Tests ────────────────────────────────────────────────────
void testStringMatching() {
    testSection("SIMD String Matching");

    TEST_ASSERT(matchString16("FIX.4.4", "FIX.4.4", 7),  "FIX.4.4 matches itself");
    TEST_ASSERT(!matchString16("FIX.4.4", "FIX.4.2", 7), "FIX.4.4 != FIX.4.2");
    TEST_ASSERT(matchString16("ESZ4", "ESZ4", 4),         "ESZ4 matches itself");
    TEST_ASSERT(!matchString16("ESZ4", "NQZ4", 4),        "ESZ4 != NQZ4");
    TEST_ASSERT(matchString16("", "", 0),                  "Empty strings match");
}

// ─── ITCH Parser Tests ────────────────────────────────────────────────────────
void testITCHParser() {
    testSection("ITCH 5.0 Parser");

    ITCH::ITCH50Parser parser;

    // Track received messages
    std::vector<AddOrderMsg>    adds;
    std::vector<CancelOrderMsg> cancels;
    std::vector<TradeMsg>       trades;

    parser.on_add    = [&](const AddOrderMsg& m)    { adds.push_back(m);    };
    parser.on_cancel = [&](const CancelOrderMsg& m) { cancels.push_back(m); };
    parser.on_trade  = [&](const TradeMsg& m)       { trades.push_back(m);  };

    // ─── Test 1: Add Order ───────────────────────────────────────────────

    // Build synthetic ITCH Add Order message
    uint8_t buf[42];
    uint16_t msg_len = ITCH::SIZE_ADD_ORDER_NO_MPID;
    buf[0] = (msg_len >> 8); buf[1] = msg_len & 0xFF;

    uint8_t* msg = buf + 2;
    msg[0] = 'A';                       // Message type
    msg[1] = 0x00; msg[2] = 0x01;       // Stock locate = 1
    msg[3] = 0x00; msg[4] = 0x00;       // Tracking
    // Timestamp: 9:30am in ns = 34200000000000
    uint64_t ts = 34200000000000ULL;
    for (int i = 5; i < 11; i++) {
        msg[i] = (ts >> ((10 - i) * 8)) & 0xFF;
    }
    // Order ID = 123456789
    uint64_t oid = 123456789ULL;
    for (int i = 0; i < 8; i++) {
        msg[11 + i] = (oid >> ((7 - i) * 8)) & 0xFF;
    }
    msg[19] = 'B';                       // Buy side
    // Quantity = 100
    msg[20] = 0x00; msg[21] = 0x00; msg[22] = 0x00; msg[23] = 0x64;
    // Symbol = "AAPL    "
    memcpy(msg + 24, "AAPL    ", 8);
    // Price: $150.00 in 4 decimal places = 1500000
    uint32_t price_raw = 1500000;
    msg[32] = (price_raw >> 24) & 0xFF;
    msg[33] = (price_raw >> 16) & 0xFF;
    msg[34] = (price_raw >> 8)  & 0xFF;
    msg[35] = price_raw & 0xFF;

    int consumed = parser.parseMessage(buf, 38);

    TEST_ASSERT_EQ(consumed, 38, "Consumed correct bytes");
    TEST_ASSERT_EQ((int)adds.size(), 1, "One add order received");

    if (!adds.empty()) {
        TEST_ASSERT_EQ(adds[0].order_id,  123456789ULL,          "Order ID correct");
        TEST_ASSERT_EQ(adds[0].quantity,  100LL,                  "Quantity correct");
        TEST_ASSERT_EQ((int)adds[0].side, (int)Side::BID,         "Side is BID");
        TEST_ASSERT_EQ(adds[0].symbol_id, 1U,                     "Symbol ID correct");

        // Price: 1500000 (4 dec) → 15000000000000 (8 dec)
        int64_t expected_price = 1500000LL * 10000LL;
        TEST_ASSERT_EQ(adds[0].price, expected_price, "Price correctly scaled");
    }

    // ─── Test 2: Delete Order ────────────────────────────────────────────

    uint8_t del_buf[21];
    uint16_t del_len = ITCH::SIZE_ORDER_DELETE;
    del_buf[0] = (del_len >> 8); del_buf[1] = del_len & 0xFF;
    uint8_t* del = del_buf + 2;
    del[0] = 'D';                        // Delete message
    del[1] = 0x00; del[2] = 0x01;
    del[3] = 0x00; del[4] = 0x00;
    for (int i = 5; i < 11; i++) del[i] = (ts >> ((10-i)*8)) & 0xFF;
    for (int i = 0; i < 8; i++) del[11+i] = (oid >> ((7-i)*8)) & 0xFF;

    parser.parseMessage(del_buf, 21);

    TEST_ASSERT_EQ((int)cancels.size(), 1, "One cancel received for delete");
    if (!cancels.empty()) {
        TEST_ASSERT_EQ(cancels[0].order_id, 123456789ULL, "Cancel has correct order ID");
    }
}

// ─── FIX Parser Tests ─────────────────────────────────────────────────────────
void testFIXParser() {
    testSection("FIX 4.4 Parser");

    FIX::FIXParser parser;

    // ─── Test 1: Parse MD Incremental Refresh ────────────────────────────

    const char* fix_msg =
        "8=FIX.4.4\x01""9=165\x01""35=X\x01""34=12345\x01"
        "49=CME\x01""56=TRADER\x01""52=20241201-09:30:00\x01"
        "268=1\x01""279=0\x01""269=0\x01""55=ESZ4\x01"
        "270=5000.25\x01""271=100\x01""278=987654321\x01"
        "10=123\x01";

    FIX::FIXMessage fix_out;
    int consumed = parser.parseMessage(fix_msg, strlen(fix_msg), fix_out);

    TEST_ASSERT(consumed > 0, "FIX message parsed (consumed > 0)");
    TEST_ASSERT(strcmp(fix_out.msg_type, "X") == 0, "MsgType = X (MD Inc Refresh)");
    TEST_ASSERT_EQ(fix_out.seq_num, 12345U, "Sequence number = 12345");

    // Check field access
    const FIX::FieldDesc* price_field = fix_out.getField(270);
    TEST_ASSERT(price_field != nullptr, "Field 270 (MDEntryPx) found");
    if (price_field) {
        int64_t price = price_field->asPrice();
        int64_t expected = 500025000000LL;  // 5000.25 × 10^8
        TEST_ASSERT_EQ(price, expected, "Price 5000.25 correctly parsed");
    }

    const FIX::FieldDesc* qty_field = fix_out.getField(271);
    TEST_ASSERT(qty_field != nullptr, "Field 271 (MDEntrySize) found");
    if (qty_field) {
        TEST_ASSERT_EQ(qty_field->asInt(), 100LL, "Quantity = 100");
    }

    // Convert to internal message
    ParsedMessage parsed;
    MsgType mtype = parser.toInternalMsg(fix_out, parsed);
    TEST_ASSERT_EQ((int)mtype, (int)MsgType::ADD_ORDER, "Converted to ADD_ORDER");

    // ─── Test 2: Heartbeat ────────────────────────────────────────────────

    const char* hb_msg = "8=FIX.4.4\x01""9=50\x01""35=0\x01""34=1\x01""10=100\x01";
    FIX::FIXMessage hb_out;
    consumed = parser.parseMessage(hb_msg, strlen(hb_msg), hb_out);
    TEST_ASSERT(consumed > 0, "Heartbeat parsed");
    TEST_ASSERT(strcmp(hb_out.msg_type, "0") == 0, "Heartbeat MsgType = 0");
}

// ─── MDP3 Price Tests ─────────────────────────────────────────────────────────
void testMDP3Prices() {
    testSection("MDP3 Price Conversion");

    struct MDP3PriceTest {
        int64_t mantissa;
        int8_t  exponent;
        int64_t expected;   // Result in our 8-decimal format
    };

    MDP3PriceTest cases[] = {
        // ES 5000.25: mantissa=500025, exp=-2 → 500025 × 10^(8-2) = 500025 × 10^6
        {500025LL,    -2, 500025000000LL},
        // NQ 17500.50: mantissa=1750050, exp=-2 → 1750050 × 10^6
        {1750050LL,   -2, 1750050000000LL},
        // CL 78.45: mantissa=7845, exp=-2 → 7845 × 10^6
        {7845LL,      -2, 7845000000LL},
        // Gold 2000.0: mantissa=2000, exp=0 → 2000 × 10^8
        {2000LL,       0, 200000000000LL},
        // NULL price
        {INT64_MIN,    0, PRICE_NULL},
    };

    for (auto& tc : cases) {
        int64_t result = MDP3::mdp3PriceToScaled(tc.mantissa, tc.exponent);
        char msg[64];
        snprintf(msg, sizeof(msg), "mantissa=%lld exp=%d",
                 (long long)tc.mantissa, (int)tc.exponent);
        TEST_ASSERT_EQ(result, tc.expected, msg);
    }
}

// ─── Byte Swap Tests ──────────────────────────────────────────────────────────
void testByteSwap() {
    testSection("Network Byte Order Conversion");

    using namespace ITCH;

    TEST_ASSERT_EQ(bswap16(0x0102), 0x0201U, "bswap16 correct");
    TEST_ASSERT_EQ(bswap32(0x01020304), 0x04030201U, "bswap32 correct");
    TEST_ASSERT_EQ(bswap64(0x0102030405060708ULL), 0x0807060504030201ULL, "bswap64 correct");

    // Test reading from byte buffer
    uint8_t buf16[] = {0x13, 0x88};           // Network: 5000
    uint8_t buf32[] = {0x00, 0x01, 0x86, 0xA0}; // Network: 100000
    uint8_t buf64[] = {0x00, 0x00, 0x00, 0x00, 0x05, 0xF5, 0xE1, 0x00}; // 100000000

    TEST_ASSERT_EQ(readU16(buf16), 0x1388U,   "readU16 = 5000");
    TEST_ASSERT_EQ(readU32(buf32), 100000U,    "readU32 = 100000");
    TEST_ASSERT_EQ(readU64(buf64), 100000000ULL, "readU64 = 100000000");
}

// ─── Cache Line Alignment Tests ────────────────────────────────────────────────
void testAlignment() {
    testSection("Cache Line Alignment");

    TEST_ASSERT_EQ(sizeof(AddOrderMsg) % CACHE_LINE_SIZE, 0UL,
                   "AddOrderMsg is cache-line aligned");
    TEST_ASSERT_EQ(alignof(AddOrderMsg), 64UL,
                   "AddOrderMsg alignment = 64");
    TEST_ASSERT_EQ(sizeof(TradeMsg) % CACHE_LINE_SIZE, 0UL,
                   "TradeMsg is cache-line aligned");

    // Verify actual instance alignment
    AddOrderMsg msg;
    TEST_ASSERT(((uintptr_t)&msg % 64) == 0,
                "AddOrderMsg instance is 64-byte aligned");
}

// ─── Order Book Builder Tests ─────────────────────────────────────────────────
void testOrderBook() {
    testSection("Order Book Builder");

    OrderBook ob;

    AddOrderMsg add_bid;
    add_bid.symbol_id = 1;
    add_bid.order_id = 1001;
    add_bid.side = Side::BID;
    add_bid.price = 10000000000LL;  // 100.00
    add_bid.quantity = 10;
    ob.onAdd(add_bid);

    AddOrderMsg add_ask;
    add_ask.symbol_id = 1;
    add_ask.order_id = 2001;
    add_ask.side = Side::ASK;
    add_ask.price = 10010000000LL;  // 100.10
    add_ask.quantity = 15;
    ob.onAdd(add_ask);

    TopOfBook top = ob.top(1);
    TEST_ASSERT_EQ(top.bid_price, add_bid.price, "Top bid price after add");
    TEST_ASSERT_EQ(top.ask_price, add_ask.price, "Top ask price after add");
    TEST_ASSERT_EQ(top.bid_qty, 10LL, "Top bid qty after add");
    TEST_ASSERT_EQ(top.ask_qty, 15LL, "Top ask qty after add");

    ModifyOrderMsg mod;
    mod.symbol_id = 1;
    mod.order_id = 1001;
    mod.new_order_id = 1002;
    mod.new_price = 10005000000LL;  // 100.05
    mod.new_qty = 12;
    ob.onModify(mod);

    top = ob.top(1);
    TEST_ASSERT_EQ(top.bid_price, 10005000000LL, "Top bid reflects replace price");
    TEST_ASSERT_EQ(top.bid_qty, 12LL, "Top bid reflects replace qty");

    CancelOrderMsg cancel_partial;
    cancel_partial.order_id = 1002;
    cancel_partial.quantity = 5;
    ob.onCancel(cancel_partial);

    top = ob.top(1);
    TEST_ASSERT_EQ(top.bid_qty, 7LL, "Partial cancel reduces quantity");

    TradeMsg exec_trade;
    exec_trade.trade_id = 1002;   // resting order id in ITCH execution path
    exec_trade.quantity = 7;
    ob.onTrade(exec_trade);

    top = ob.top(1);
    TEST_ASSERT(top.bid_price == PRICE_NULL, "Trade execution removes fully-filled bid");
    TEST_ASSERT_EQ(top.ask_price, add_ask.price, "Ask side remains intact");
}

// ─── Ring Buffer Tests ────────────────────────────────────────────────────────
void testRingBuffers() {
    testSection("Ring Buffers (SPSC/MPMC)");

    {
        SPSCQueue<uint64_t, 8> q;
        TEST_ASSERT(q.push(10), "SPSC push #1");
        TEST_ASSERT(q.push(20), "SPSC push #2");
        uint64_t v = 0;
        TEST_ASSERT(q.pop(v), "SPSC pop #1");
        TEST_ASSERT_EQ(v, 10ULL, "SPSC value #1");
        TEST_ASSERT(q.pop(v), "SPSC pop #2");
        TEST_ASSERT_EQ(v, 20ULL, "SPSC value #2");
    }

    {
        MPMCQueue<uint64_t, 1024> q;
        for (uint64_t i = 1; i <= 100; i++) {
            TEST_ASSERT(q.push(i), "MPMC push");
        }
        uint64_t sum = 0;
        uint64_t v = 0;
        for (int i = 0; i < 100; i++) {
            TEST_ASSERT(q.pop(v), "MPMC pop");
            sum += v;
        }
        TEST_ASSERT_EQ(sum, 5050ULL, "MPMC sum 1..100");
    }
}

// ─── MoldUDP64 Decoder / Recovery Tests ──────────────────────────────────────
struct TestRecoveryRequester : public RecoveryRequester {
    std::vector<MoldGap> gaps;
    void request(const MoldGap& g) override { gaps.push_back(g); }
};

void testMoldDecoder() {
    testSection("MoldUDP64 + Recovery");

    TestRecoveryRequester req;
    MoldUDP64Decoder dec(&req);
    int callbacks = 0;
    dec.onMessage([&](const uint8_t* msg, size_t len) {
        ++callbacks;
        TEST_ASSERT(len > 0, "Mold message payload non-empty");
        TEST_ASSERT(msg[0] == 'A' || msg[0] == 'X', "Mold payload type test");
    });

    auto makePacket = [](uint64_t seq, const std::vector<std::vector<uint8_t>>& msgs) {
        std::vector<uint8_t> p;
        p.resize(20);
        memcpy(p.data(), "TESTSESSN1", 10);
        for (int i = 0; i < 8; i++) {
            p[10 + i] = (uint8_t)((seq >> ((7 - i) * 8)) & 0xFF);
        }
        uint16_t mc = (uint16_t)msgs.size();
        p[18] = (uint8_t)(mc >> 8);
        p[19] = (uint8_t)(mc & 0xFF);
        for (const auto& m : msgs) {
            uint16_t len = (uint16_t)m.size();
            p.push_back((uint8_t)(len >> 8));
            p.push_back((uint8_t)(len & 0xFF));
            p.insert(p.end(), m.begin(), m.end());
        }
        return p;
    };

    auto p1 = makePacket(100, {{'A', 1, 2}, {'X', 3}});
    auto p2 = makePacket(103, {{'A', 4}});
    auto p3 = makePacket(105, {{'A', 5}});

    TEST_ASSERT(dec.decodePacket(p1.data(), p1.size()), "Decode first Mold packet");
    TEST_ASSERT(dec.decodePacket(p2.data(), p2.size()), "Decode second Mold packet");
    TEST_ASSERT(dec.decodePacket(p3.data(), p3.size()), "Decode third Mold packet");
    TEST_ASSERT_EQ(callbacks, 4, "All Mold messages callbacked");

    TEST_ASSERT_EQ(req.gaps.size(), (size_t)2, "Two gap requests");
    if (req.gaps.size() >= 2) {
        TEST_ASSERT_EQ(req.gaps[0].start_seq, 102ULL, "Gap #1 start seq");
        TEST_ASSERT_EQ(req.gaps[0].count, 1ULL, "Gap #1 size");
        TEST_ASSERT_EQ(req.gaps[1].start_seq, 104ULL, "Gap #2 start seq");
        TEST_ASSERT_EQ(req.gaps[1].count, 1ULL, "Gap #2 size");
    }
}

void testMDP3SessionManager() {
    testSection("MDP3 Session Manager");

    MDP3SessionManager mgr;
    int gaps = 0;
    mgr.onGap([&](const MDP3Gap& g) {
        ++gaps;
        TEST_ASSERT_EQ(g.expected_seq, 101U, "MDP3 expected seq on gap");
        TEST_ASSERT_EQ(g.received_seq, 103U, "MDP3 received seq on gap");
    });

    auto pkt = [](uint32_t seq) {
        std::vector<uint8_t> p(12, 0);
        p[0] = (uint8_t)(seq & 0xFF);
        p[1] = (uint8_t)((seq >> 8) & 0xFF);
        p[2] = (uint8_t)((seq >> 16) & 0xFF);
        p[3] = (uint8_t)((seq >> 24) & 0xFF);
        return p;
    };

    auto p100 = pkt(100);
    auto p103 = pkt(103);
    TEST_ASSERT(mgr.onPacket(MDP3Channel::A, p100.data(), p100.size()), "MDP3 pkt seq100 accepted");
    TEST_ASSERT(mgr.onPacket(MDP3Channel::A, p103.data(), p103.size()), "MDP3 pkt seq103 accepted");
    TEST_ASSERT_EQ(gaps, 1, "MDP3 gap callback count");
    TEST_ASSERT(mgr.inRecovery(), "MDP3 session marked in recovery");
    mgr.markRecovered();
    TEST_ASSERT(!mgr.inRecovery(), "MDP3 recovery cleared");
}

// ─── Main ─────────────────────────────────────────────────────────────────────
int main() {
    printf("=================================================\n");
    printf("  HFT SIMD Parser — Correctness Test Suite\n");
    printf("=================================================\n");

    testCpuFeatures();
    testByteSwap();
    testIntegerParsing();
    testPriceParsing();
    testSOHFinder();
    testStringMatching();
    testITCHParser();
    testFIXParser();
    testMDP3Prices();
    testAlignment();
    testOrderBook();
    testRingBuffers();
    testMoldDecoder();
    testMDP3SessionManager();

    printf("\n=================================================\n");
    printf("  Results: %d/%d tests passed",
           g_tests_passed, g_tests_run);
    if (g_tests_failed > 0) {
        printf(" (%d FAILED)", g_tests_failed);
    }
    printf("\n=================================================\n");

    return (g_tests_failed > 0) ? 1 : 0;
}
