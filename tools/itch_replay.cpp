#include "itch_parser.hpp"

#include <chrono>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#if SIMD_HAS_ZLIB
#include <zlib.h>
#endif

namespace {

struct ReplayCounters {
    uint64_t add = 0;
    uint64_t modify = 0;
    uint64_t cancel = 0;
    uint64_t trade = 0;
    uint64_t status = 0;
    uint64_t parse_errors = 0;
};

void printUsage(const char* prog) {
    std::fprintf(
        stderr,
        "Usage: %s <itch_binary_file> [max_messages]\n"
        "Example: %s /data/01302026.NASDAQ_ITCH50 10000000\n",
        prog, prog
    );
}

bool hasGzipSuffix(const std::string& path) {
    return path.size() >= 3 && path.compare(path.size() - 3, 3, ".gz") == 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        printUsage(argv[0]);
        return 1;
    }

    const std::string path = argv[1];
    uint64_t max_messages = 0;
    if (argc >= 3) {
        max_messages = std::strtoull(argv[2], nullptr, 10);
    }

    const bool is_gzip = hasGzipSuffix(path);
#if SIMD_HAS_ZLIB
    gzFile gz = nullptr;
#endif
    std::ifstream in;

    if (is_gzip) {
#if SIMD_HAS_ZLIB
        gz = gzopen(path.c_str(), "rb");
        if (!gz) {
            std::fprintf(stderr, "Failed to open gzip file: %s\n", path.c_str());
            return 1;
        }
#else
        std::fprintf(
            stderr,
            "Input is .gz but this build has no zlib support. Decompress first: %s\n",
            path.c_str()
        );
        return 1;
#endif
    } else {
        in.open(path, std::ios::binary);
        if (!in) {
            std::fprintf(stderr, "Failed to open file: %s\n", path.c_str());
            return 1;
        }
    }

    ITCH::ITCH50Parser parser;
    ReplayCounters counters;

    parser.on_add    = [&](const AddOrderMsg&)    { ++counters.add; };
    parser.on_modify = [&](const ModifyOrderMsg&) { ++counters.modify; };
    parser.on_cancel = [&](const CancelOrderMsg&) { ++counters.cancel; };
    parser.on_trade  = [&](const TradeMsg&)       { ++counters.trade; };
    parser.on_status = [&](const TradingStatusMsg&) { ++counters.status; };

    constexpr size_t CHUNK_SIZE = 1 << 20; // 1 MB
    std::vector<uint8_t> chunk(CHUNK_SIZE);
    std::vector<uint8_t> carry;
    carry.reserve(CHUNK_SIZE * 2);

    uint64_t parsed_messages = 0;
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
            if (max_messages > 0 && parsed_messages >= max_messages) break;

            const int consumed = parser.parseMessage(
                carry.data() + offset, carry.size() - offset
            );
            if (consumed > 0) {
                offset += (size_t)consumed;
                ++parsed_messages;
                continue;
            }
            if (consumed == 0) {
                // Incomplete message; keep bytes for next chunk.
                break;
            }

            // Parsing error; step one byte to attempt re-sync.
            ++offset;
            ++counters.parse_errors;
        }

        if (offset > 0) {
            carry.erase(carry.begin(), carry.begin() + (std::ptrdiff_t)offset);
        }

        if (max_messages > 0 && parsed_messages >= max_messages) break;
    }

#if SIMD_HAS_ZLIB
    if (gz) gzclose(gz);
#endif

    auto t1 = std::chrono::steady_clock::now();
    const double elapsed_s = std::chrono::duration<double>(t1 - t0).count();

    const ParseStats& stats = parser.stats();
    const uint64_t total_events = counters.add + counters.modify + counters.cancel
                                + counters.trade + counters.status;

    std::printf("=== ITCH Replay Complete ===\n");
    std::printf("File:               %s\n", path.c_str());
    std::printf("Elapsed:            %.3f s\n", elapsed_s);
    std::printf("Messages parsed:    %llu\n", (unsigned long long)parsed_messages);
    std::printf("Events emitted:     %llu\n", (unsigned long long)total_events);
    std::printf("Bytes processed:    %llu\n", (unsigned long long)stats.bytes_processed);
    std::printf("Throughput:         %.3f M msg/s\n",
                elapsed_s > 0.0 ? (parsed_messages / elapsed_s) / 1e6 : 0.0);
    std::printf("Data rate:          %.3f MB/s\n",
                elapsed_s > 0.0 ? (stats.bytes_processed / elapsed_s) / 1e6 : 0.0);
    std::printf("Add/Modify/Cancel:  %llu / %llu / %llu\n",
                (unsigned long long)counters.add,
                (unsigned long long)counters.modify,
                (unsigned long long)counters.cancel);
    std::printf("Trades/Status:      %llu / %llu\n",
                (unsigned long long)counters.trade,
                (unsigned long long)counters.status);
    std::printf("Parse errors:       %llu (parser) + %llu (resync)\n",
                (unsigned long long)stats.parse_errors,
                (unsigned long long)counters.parse_errors);
    std::printf("Trailing bytes:     %zu\n", carry.size());

    return 0;
}
