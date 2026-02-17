#include "itch_parser.hpp"
#include "order_book.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <unordered_map>
#include <vector>

#if SIMD_HAS_ZLIB
#include <zlib.h>
#endif

namespace {

struct Config {
    std::string input_path;
    std::string out_dir = "./simd_output";
    uint64_t max_messages = 0;
    uint64_t emit_every = 100;
    uint64_t min_symbol_events = 1;
};

struct SymbolStats {
    uint64_t add = 0;
    uint64_t modify = 0;
    uint64_t cancel = 0;
    uint64_t trade = 0;
    uint64_t status = 0;
    uint64_t first_ts = 0;
    uint64_t last_ts = 0;
    int64_t last_trade_px = PRICE_NULL;
    int64_t last_trade_qty = 0;
};

struct RunStats {
    uint64_t messages = 0;
    uint64_t feature_rows = 0;
    uint64_t resync_errors = 0;
};

bool hasGzipSuffix(const std::string& path) {
    return path.size() >= 3 && path.compare(path.size() - 3, 3, ".gz") == 0;
}

void printHelp(const char* prog) {
    std::printf(
        "SIMD User App (PM/Quant Friendly)\n\n"
        "Usage:\n"
        "  %s --input <file(.gz|raw)> [--out-dir <dir>] [--max-messages N]\n"
        "     [--emit-every N] [--min-symbol-events N]\n\n"
        "Example:\n"
        "  %s --input /path/20190830.BX_ITCH_50.gz --out-dir /tmp/simd_report --emit-every 200\n",
        prog, prog
    );
}

bool parseArgs(int argc, char** argv, Config& cfg) {
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto needValue = [&](const char* key) -> const char* {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "Missing value for %s\n", key);
                return nullptr;
            }
            return argv[++i];
        };

        if (a == "--help" || a == "-h") {
            return false;
        } else if (a == "--input") {
            const char* v = needValue("--input");
            if (!v) return false;
            cfg.input_path = v;
        } else if (a == "--out-dir") {
            const char* v = needValue("--out-dir");
            if (!v) return false;
            cfg.out_dir = v;
        } else if (a == "--max-messages") {
            const char* v = needValue("--max-messages");
            if (!v) return false;
            cfg.max_messages = std::strtoull(v, nullptr, 10);
        } else if (a == "--emit-every") {
            const char* v = needValue("--emit-every");
            if (!v) return false;
            cfg.emit_every = std::strtoull(v, nullptr, 10);
        } else if (a == "--min-symbol-events") {
            const char* v = needValue("--min-symbol-events");
            if (!v) return false;
            cfg.min_symbol_events = std::strtoull(v, nullptr, 10);
        } else {
            std::fprintf(stderr, "Unknown argument: %s\n", a.c_str());
            return false;
        }
    }

    if (cfg.input_path.empty()) {
        std::fprintf(stderr, "--input is required\n");
        return false;
    }
    if (cfg.emit_every == 0) {
        std::fprintf(stderr, "--emit-every must be >= 1\n");
        return false;
    }
    return true;
}

void writeFeaturesHeader(std::ofstream& out) {
    out << "event_index,timestamp_ns,symbol_id,event_type,bid_px,bid_qty,ask_px,ask_qty,"
           "mid_px,spread_px,spread_bps,imbalance,last_trade_px,last_trade_qty\n";
}

double spreadBps(const TopOfBook& tob) {
    if (!tob.hasBid() || !tob.hasAsk()) return 0.0;
    const double mid = static_cast<double>(tob.mid()) / static_cast<double>(PRICE_SCALE);
    if (mid <= 0.0) return 0.0;
    const double spr = static_cast<double>(tob.spread()) / static_cast<double>(PRICE_SCALE);
    return (spr / mid) * 10000.0;
}

void writeFeatureRow(
    std::ofstream& out,
    uint64_t event_index,
    uint64_t ts,
    uint32_t symbol_id,
    char event_type,
    const TopOfBook& tob,
    int64_t last_trade_px,
    int64_t last_trade_qty)
{
    out << event_index << ','
        << ts << ','
        << symbol_id << ','
        << event_type << ','
        << tob.bid_price << ','
        << tob.bid_qty << ','
        << tob.ask_price << ','
        << tob.ask_qty << ','
        << tob.mid() << ','
        << tob.spread() << ','
        << spreadBps(tob) << ','
        << tob.imbalance() << ','
        << last_trade_px << ','
        << last_trade_qty << '\n';
}

void writeSymbolStats(
    const std::filesystem::path& path,
    const std::unordered_map<uint32_t, SymbolStats>& stats,
    uint64_t min_symbol_events)
{
    std::vector<std::pair<uint32_t, SymbolStats>> rows(stats.begin(), stats.end());
    std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) {
        const auto totalA = a.second.add + a.second.modify + a.second.cancel + a.second.trade + a.second.status;
        const auto totalB = b.second.add + b.second.modify + b.second.cancel + b.second.trade + b.second.status;
        return totalA > totalB;
    });

    std::ofstream out(path, std::ios::trunc);
    out << "symbol_id,total_events,add,modify,cancel,trade,status,first_ts,last_ts,last_trade_px,last_trade_qty\n";
    for (const auto& kv : rows) {
        const uint32_t sid = kv.first;
        const SymbolStats& s = kv.second;
        const uint64_t total = s.add + s.modify + s.cancel + s.trade + s.status;
        if (total < min_symbol_events) continue;
        out << sid << ','
            << total << ','
            << s.add << ','
            << s.modify << ','
            << s.cancel << ','
            << s.trade << ','
            << s.status << ','
            << s.first_ts << ','
            << s.last_ts << ','
            << s.last_trade_px << ','
            << s.last_trade_qty << '\n';
    }
}

void writeSummary(
    const std::filesystem::path& path,
    const Config& cfg,
    const ParseStats& pstats,
    const RunStats& rstats,
    size_t symbols)
{
    std::ofstream out(path, std::ios::trunc);
    out << "SIMD User Report\n";
    out << "================\n";
    out << "Input file: " << cfg.input_path << "\n";
    out << "Output dir: " << cfg.out_dir << "\n";
    out << "Messages parsed: " << rstats.messages << "\n";
    out << "Feature rows: " << rstats.feature_rows << "\n";
    out << "Symbols seen: " << symbols << "\n";
    out << "Bytes processed: " << pstats.bytes_processed << "\n";
    out << "Parse errors(parser): " << pstats.parse_errors << "\n";
    out << "Parse errors(resync): " << rstats.resync_errors << "\n";
    out << "Add/Modify/Cancel: " << pstats.add_orders << "/" << pstats.modify_orders << "/" << pstats.cancel_orders << "\n";
    out << "Trades/Status: " << pstats.trades << "/" << pstats.trading_status << "\n";
    out << "\nGenerated files:\n";
    out << "  features.csv\n";
    out << "  symbol_stats.csv\n";
    out << "  summary.txt\n";
}

} // namespace

int main(int argc, char** argv) {
    Config cfg;
    if (!parseArgs(argc, argv, cfg)) {
        printHelp(argv[0]);
        return 1;
    }

    std::filesystem::path out_dir(cfg.out_dir);
    std::error_code ec;
    std::filesystem::create_directories(out_dir, ec);
    if (ec) {
        std::fprintf(stderr, "Failed to create output dir: %s\n", cfg.out_dir.c_str());
        return 1;
    }

    const auto features_path = out_dir / "features.csv";
    const auto symbols_path = out_dir / "symbol_stats.csv";
    const auto summary_path = out_dir / "summary.txt";

    std::ofstream features_out(features_path, std::ios::trunc);
    if (!features_out) {
        std::fprintf(stderr, "Failed to open features output: %s\n", features_path.c_str());
        return 1;
    }
    writeFeaturesHeader(features_out);

    const bool is_gzip = hasGzipSuffix(cfg.input_path);
#if SIMD_HAS_ZLIB
    gzFile gz = nullptr;
#endif
    std::ifstream in;

    if (is_gzip) {
#if SIMD_HAS_ZLIB
        gz = gzopen(cfg.input_path.c_str(), "rb");
        if (!gz) {
            std::fprintf(stderr, "Failed to open gzip input: %s\n", cfg.input_path.c_str());
            return 1;
        }
#else
        std::fprintf(stderr, "Input is .gz but this build has no zlib support.\n");
        return 1;
#endif
    } else {
        in.open(cfg.input_path, std::ios::binary);
        if (!in) {
            std::fprintf(stderr, "Failed to open input: %s\n", cfg.input_path.c_str());
            return 1;
        }
    }

    ITCH::ITCH50Parser parser;
    OrderBook book;
    std::unordered_map<uint32_t, SymbolStats> symbol_stats;
    RunStats run;
    uint64_t event_index = 0;

    auto touchSymbol = [&](uint32_t symbol_id, uint64_t ts) -> SymbolStats& {
        auto& s = symbol_stats[symbol_id];
        if (s.first_ts == 0 || ts < s.first_ts) s.first_ts = ts;
        if (ts > s.last_ts) s.last_ts = ts;
        return s;
    };

    auto maybeEmit = [&](uint64_t ts, uint32_t symbol_id, char event_type, const SymbolStats& s) {
        ++event_index;
        if ((event_index % cfg.emit_every) != 0) return;
        TopOfBook tob = book.top(symbol_id);
        if (!tob.hasBid() || !tob.hasAsk()) return; // cleaner PM-facing dataset
        writeFeatureRow(features_out, event_index, ts, symbol_id, event_type, tob, s.last_trade_px, s.last_trade_qty);
        ++run.feature_rows;
    };

    parser.on_add = [&](const AddOrderMsg& m) {
        auto& s = touchSymbol(m.symbol_id, m.timestamp);
        ++s.add;
        book.onAdd(m);
        maybeEmit(m.timestamp, m.symbol_id, 'A', s);
    };
    parser.on_modify = [&](const ModifyOrderMsg& m) {
        auto& s = touchSymbol(m.symbol_id, m.timestamp);
        ++s.modify;
        book.onModify(m);
        maybeEmit(m.timestamp, m.symbol_id, 'M', s);
    };
    parser.on_cancel = [&](const CancelOrderMsg& m) {
        auto& s = touchSymbol(m.symbol_id, m.timestamp);
        ++s.cancel;
        book.onCancel(m);
        maybeEmit(m.timestamp, m.symbol_id, 'C', s);
    };
    parser.on_trade = [&](const TradeMsg& m) {
        auto& s = touchSymbol(m.symbol_id, m.timestamp);
        ++s.trade;
        if (m.price != PRICE_NULL) {
            s.last_trade_px = m.price;
            s.last_trade_qty = m.quantity;
        }
        book.onTrade(m);
        maybeEmit(m.timestamp, m.symbol_id, 'T', s);
    };
    parser.on_status = [&](const TradingStatusMsg& m) {
        auto& s = touchSymbol(m.symbol_id, m.timestamp);
        ++s.status;
        maybeEmit(m.timestamp, m.symbol_id, 'S', s);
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
            n = gzread(gz, chunk.data(), static_cast<unsigned int>(chunk.size()));
#else
            n = 0;
#endif
        } else {
            in.read(reinterpret_cast<char*>(chunk.data()), chunk.size());
            n = in.gcount();
        }
        if (n <= 0) break;

        const size_t carry_start = carry.size();
        carry.resize(carry_start + static_cast<size_t>(n));
        std::memcpy(carry.data() + carry_start, chunk.data(), static_cast<size_t>(n));

        size_t offset = 0;
        while (offset < carry.size()) {
            if (cfg.max_messages > 0 && run.messages >= cfg.max_messages) break;

            const int consumed = parser.parseMessage(carry.data() + offset, carry.size() - offset);
            if (consumed > 0) {
                offset += static_cast<size_t>(consumed);
                ++run.messages;
                continue;
            }
            if (consumed == 0) break;

            ++offset;
            ++run.resync_errors;
        }

        if (offset > 0) {
            carry.erase(carry.begin(), carry.begin() + static_cast<std::ptrdiff_t>(offset));
        }

        if (cfg.max_messages > 0 && run.messages >= cfg.max_messages) break;
    }

#if SIMD_HAS_ZLIB
    if (gz) gzclose(gz);
#endif

    features_out.flush();

    writeSymbolStats(symbols_path, symbol_stats, cfg.min_symbol_events);
    writeSummary(summary_path, cfg, parser.stats(), run, symbol_stats.size());

    auto t1 = std::chrono::steady_clock::now();
    const double elapsed_s = std::chrono::duration<double>(t1 - t0).count();
    const ParseStats& ps = parser.stats();

    std::printf("=== SIMD User App Complete ===\n");
    std::printf("Input:               %s\n", cfg.input_path.c_str());
    std::printf("Out dir:             %s\n", cfg.out_dir.c_str());
    std::printf("Messages parsed:     %llu\n", (unsigned long long)run.messages);
    std::printf("Feature rows:        %llu\n", (unsigned long long)run.feature_rows);
    std::printf("Symbols seen:        %zu\n", symbol_stats.size());
    std::printf("Elapsed:             %.3f s\n", elapsed_s);
    std::printf("Throughput:          %.3f M msg/s\n", elapsed_s > 0.0 ? (run.messages / elapsed_s) / 1e6 : 0.0);
    std::printf("Parse errors:        %llu (parser) + %llu (resync)\n",
                (unsigned long long)ps.parse_errors,
                (unsigned long long)run.resync_errors);
    std::printf("Generated:           %s\n", features_path.c_str());
    std::printf("Generated:           %s\n", symbols_path.c_str());
    std::printf("Generated:           %s\n", summary_path.c_str());

    return 0;
}
