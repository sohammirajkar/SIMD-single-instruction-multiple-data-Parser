#include "itch_parser.hpp"
#include "order_book.hpp"

#include <chrono>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <unordered_map>
#include <vector>

#if SIMD_HAS_ZLIB
#include <zlib.h>
#endif

namespace {

struct ReplayStats {
    uint64_t messages = 0;
    uint64_t emitted_rows = 0;
    uint64_t add = 0;
    uint64_t modify = 0;
    uint64_t cancel = 0;
    uint64_t trade = 0;
    uint64_t status = 0;
    uint64_t resync_errors = 0;
};

struct LastTrade {
    int64_t px = PRICE_NULL;
    int64_t qty = 0;
};

bool hasGzipSuffix(const std::string& path) {
    return path.size() >= 3 && path.compare(path.size() - 3, 3, ".gz") == 0;
}

void printUsage(const char* prog) {
    std::fprintf(
        stderr,
        "Usage: %s <itch_file(.gz|raw)> <output.csv> [max_messages] [emit_every_n]\n"
        "Example: %s /data/20190830.BX_ITCH_50.gz /tmp/features.csv 5000000 10\n",
        prog, prog
    );
}

void writeHeader(std::ofstream& out) {
    out << "event_index,timestamp_ns,symbol_id,event_type,best_bid_px,best_bid_qty,"
           "best_ask_px,best_ask_qty,spread_px,mid_px,imbalance,last_trade_px,last_trade_qty\n";
}

void writeFeatureRow(
    std::ofstream& out,
    uint64_t event_index,
    uint64_t ts,
    uint32_t symbol_id,
    char event_type,
    const TopOfBook& tob,
    const LastTrade& lt)
{
    out << event_index << ','
        << ts << ','
        << symbol_id << ','
        << event_type << ','
        << tob.bid_price << ','
        << tob.bid_qty << ','
        << tob.ask_price << ','
        << tob.ask_qty << ','
        << tob.spread() << ','
        << tob.mid() << ','
        << tob.imbalance() << ','
        << lt.px << ','
        << lt.qty << '\n';
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        printUsage(argv[0]);
        return 1;
    }

    const std::string input_path = argv[1];
    const std::string output_path = argv[2];
    const uint64_t max_messages = (argc >= 4) ? std::strtoull(argv[3], nullptr, 10) : 0;
    const uint64_t emit_every_n = (argc >= 5) ? std::strtoull(argv[4], nullptr, 10) : 1;
    if (emit_every_n == 0) {
        std::fprintf(stderr, "emit_every_n must be >= 1\n");
        return 1;
    }

    std::ofstream out(output_path, std::ios::trunc);
    if (!out) {
        std::fprintf(stderr, "Failed to open output CSV: %s\n", output_path.c_str());
        return 1;
    }
    writeHeader(out);

    const bool is_gzip = hasGzipSuffix(input_path);
#if SIMD_HAS_ZLIB
    gzFile gz = nullptr;
#endif
    std::ifstream in;

    if (is_gzip) {
#if SIMD_HAS_ZLIB
        gz = gzopen(input_path.c_str(), "rb");
        if (!gz) {
            std::fprintf(stderr, "Failed to open gzip input: %s\n", input_path.c_str());
            return 1;
        }
#else
        std::fprintf(
            stderr,
            "Input is .gz but this build has no zlib support. Decompress first.\n"
        );
        return 1;
#endif
    } else {
        in.open(input_path, std::ios::binary);
        if (!in) {
            std::fprintf(stderr, "Failed to open input file: %s\n", input_path.c_str());
            return 1;
        }
    }

    ITCH::ITCH50Parser parser;
    OrderBook book;
    ReplayStats stats;
    std::unordered_map<uint32_t, LastTrade> last_trade_by_symbol;
    uint64_t event_index = 0;

    auto maybeEmit = [&](uint64_t ts, uint32_t symbol_id, char event_type) {
        ++event_index;
        if ((event_index % emit_every_n) != 0) return;
        TopOfBook tob = book.top(symbol_id);
        LastTrade lt = {};
        auto ltit = last_trade_by_symbol.find(symbol_id);
        if (ltit != last_trade_by_symbol.end()) lt = ltit->second;
        writeFeatureRow(out, event_index, ts, symbol_id, event_type, tob, lt);
        ++stats.emitted_rows;
    };

    parser.on_add = [&](const AddOrderMsg& m) {
        ++stats.add;
        book.onAdd(m);
        maybeEmit(m.timestamp, m.symbol_id, 'A');
    };
    parser.on_modify = [&](const ModifyOrderMsg& m) {
        ++stats.modify;
        book.onModify(m);
        maybeEmit(m.timestamp, m.symbol_id, 'M');
    };
    parser.on_cancel = [&](const CancelOrderMsg& m) {
        ++stats.cancel;
        book.onCancel(m);
        maybeEmit(m.timestamp, m.symbol_id, 'C');
    };
    parser.on_trade = [&](const TradeMsg& m) {
        ++stats.trade;
        if (m.price != PRICE_NULL) {
            auto& lt = last_trade_by_symbol[m.symbol_id];
            lt.px = m.price;
            lt.qty = m.quantity;
        }
        book.onTrade(m);
        maybeEmit(m.timestamp, m.symbol_id, 'T');
    };
    parser.on_status = [&](const TradingStatusMsg& m) {
        ++stats.status;
        maybeEmit(m.timestamp, m.symbol_id, 'S');
    };

    constexpr size_t CHUNK_SIZE = 1 << 20;
    std::vector<uint8_t> chunk(CHUNK_SIZE);
    std::vector<uint8_t> carry;
    carry.reserve(CHUNK_SIZE * 2);

    auto t0 = std::chrono::steady_clock::now();
    while (true) {
        std::streamsize n = 0;
        if (is_gzip) {
#if SIMD_HAS_ZLIB
            n = gzread(gz, chunk.data(), (unsigned int)chunk.size());
#else
            n = 0;
#endif
        } else {
            in.read(reinterpret_cast<char*>(chunk.data()), chunk.size());
            n = in.gcount();
        }
        if (n <= 0) break;

        const size_t carry_start = carry.size();
        carry.resize(carry_start + (size_t)n);
        std::memcpy(carry.data() + carry_start, chunk.data(), (size_t)n);

        size_t offset = 0;
        while (offset < carry.size()) {
            if (max_messages > 0 && stats.messages >= max_messages) break;

            const int consumed = parser.parseMessage(carry.data() + offset, carry.size() - offset);
            if (consumed > 0) {
                offset += (size_t)consumed;
                ++stats.messages;
                continue;
            }
            if (consumed == 0) {
                break;
            }

            ++offset;
            ++stats.resync_errors;
        }

        if (offset > 0) {
            carry.erase(carry.begin(), carry.begin() + (std::ptrdiff_t)offset);
        }

        if (max_messages > 0 && stats.messages >= max_messages) break;
    }

#if SIMD_HAS_ZLIB
    if (gz) gzclose(gz);
#endif

    out.flush();
    auto t1 = std::chrono::steady_clock::now();
    const double elapsed_s = std::chrono::duration<double>(t1 - t0).count();
    const ParseStats& pstats = parser.stats();

    std::printf("=== ITCH Research Export Complete ===\n");
    std::printf("Input:               %s\n", input_path.c_str());
    std::printf("Output CSV:          %s\n", output_path.c_str());
    std::printf("Elapsed:             %.3f s\n", elapsed_s);
    std::printf("Messages parsed:     %llu\n", (unsigned long long)stats.messages);
    std::printf("Feature rows:        %llu\n", (unsigned long long)stats.emitted_rows);
    std::printf("Bytes processed:     %llu\n", (unsigned long long)pstats.bytes_processed);
    std::printf("Throughput:          %.3f M msg/s\n",
                elapsed_s > 0.0 ? (stats.messages / elapsed_s) / 1e6 : 0.0);
    std::printf("Add/Modify/Cancel:   %llu / %llu / %llu\n",
                (unsigned long long)stats.add,
                (unsigned long long)stats.modify,
                (unsigned long long)stats.cancel);
    std::printf("Trades/Status:       %llu / %llu\n",
                (unsigned long long)stats.trade,
                (unsigned long long)stats.status);
    std::printf("Parse errors:        %llu (parser) + %llu (resync)\n",
                (unsigned long long)pstats.parse_errors,
                (unsigned long long)stats.resync_errors);
    std::printf("Carry bytes left:    %zu\n", carry.size());

    return 0;
}
