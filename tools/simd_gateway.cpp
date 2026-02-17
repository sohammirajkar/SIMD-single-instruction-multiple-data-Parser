#include "feed_event.hpp"
#include "fix_parser.hpp"
#include "ha_controls.hpp"
#include "itch_parser.hpp"
#include "live_transport.hpp"
#include "moldudp64.hpp"
#include "observability.hpp"
#include "order_book.hpp"
#include "pcap_reader.hpp"
#include "ring_buffer.hpp"
#include "risk_controls.hpp"
#include "unified_parser.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#if SIMD_HAS_ZLIB
#include <zlib.h>
#endif

namespace {

enum class SourceMode {
    ITCH_FILE,
    PCAP_MOLD,
    UDP_MOLD,
    FIX_TCP
};

struct Config {
    SourceMode mode = SourceMode::ITCH_FILE;
    std::string input_file{};
    std::string out_dir = "./ops";
    uint64_t max_messages = 0;
    uint64_t run_seconds = 0;

    // UDP multicast
    std::string mcast_group = "239.0.0.1";
    std::string iface_ip = "0.0.0.0";
    uint16_t mcast_port = 9000;

    // FIX TCP
    std::string fix_host = "127.0.0.1";
    uint16_t fix_port = 9876;
    std::string fix_logon{};

    // Risk
    int64_t max_spread_bps = 500;
};

uint64_t nowNs() {
    auto now = std::chrono::steady_clock::now().time_since_epoch();
    return (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();
}

bool hasGzipSuffix(const std::string& path) {
    return path.size() >= 3 && path.compare(path.size() - 3, 3, ".gz") == 0;
}

void printHelp(const char* prog) {
    std::printf(
        "SIMD Production Gateway\n"
        "Usage:\n"
        "  %s --mode itch_file --input file.gz [--out-dir ./ops] [--max-messages N]\n"
        "  %s --mode pcap_mold --input file.pcap [--out-dir ./ops] [--max-messages N]\n"
        "  %s --mode udp_mold --group 239.0.0.1 --port 9000 [--iface 0.0.0.0]\n"
        "  %s --mode fix_tcp --fix-host 127.0.0.1 --fix-port 9876 [--fix-logon <msg>]\n",
        prog, prog, prog, prog
    );
}

bool parseArgs(int argc, char** argv, Config& c) {
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto val = [&](const char* k) -> const char* {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "missing value for %s\n", k);
                return nullptr;
            }
            return argv[++i];
        };

        if (a == "--help" || a == "-h") return false;
        if (a == "--mode") {
            const char* v = val("--mode"); if (!v) return false;
            std::string m = v;
            if (m == "itch_file") c.mode = SourceMode::ITCH_FILE;
            else if (m == "pcap_mold") c.mode = SourceMode::PCAP_MOLD;
            else if (m == "udp_mold") c.mode = SourceMode::UDP_MOLD;
            else if (m == "fix_tcp") c.mode = SourceMode::FIX_TCP;
            else {
                std::fprintf(stderr, "invalid mode: %s\n", m.c_str());
                return false;
            }
        } else if (a == "--input") {
            const char* v = val("--input"); if (!v) return false;
            c.input_file = v;
        } else if (a == "--out-dir") {
            const char* v = val("--out-dir"); if (!v) return false;
            c.out_dir = v;
        } else if (a == "--max-messages") {
            const char* v = val("--max-messages"); if (!v) return false;
            c.max_messages = std::strtoull(v, nullptr, 10);
        } else if (a == "--run-seconds") {
            const char* v = val("--run-seconds"); if (!v) return false;
            c.run_seconds = std::strtoull(v, nullptr, 10);
        } else if (a == "--group") {
            const char* v = val("--group"); if (!v) return false;
            c.mcast_group = v;
        } else if (a == "--port") {
            const char* v = val("--port"); if (!v) return false;
            c.mcast_port = (uint16_t)std::strtoul(v, nullptr, 10);
        } else if (a == "--iface") {
            const char* v = val("--iface"); if (!v) return false;
            c.iface_ip = v;
        } else if (a == "--fix-host") {
            const char* v = val("--fix-host"); if (!v) return false;
            c.fix_host = v;
        } else if (a == "--fix-port") {
            const char* v = val("--fix-port"); if (!v) return false;
            c.fix_port = (uint16_t)std::strtoul(v, nullptr, 10);
        } else if (a == "--fix-logon") {
            const char* v = val("--fix-logon"); if (!v) return false;
            c.fix_logon = v;
        } else if (a == "--max-spread-bps") {
            const char* v = val("--max-spread-bps"); if (!v) return false;
            c.max_spread_bps = std::strtoll(v, nullptr, 10);
        } else {
            std::fprintf(stderr, "unknown arg: %s\n", a.c_str());
            return false;
        }
    }

    if ((c.mode == SourceMode::ITCH_FILE || c.mode == SourceMode::PCAP_MOLD)
        && c.input_file.empty()) {
        std::fprintf(stderr, "--input required for selected mode\n");
        return false;
    }
    return true;
}

class RecoveryLogRequester final : public RecoveryRequester {
public:
    RecoveryLogRequester(const std::string& path, MetricsRegistry& m)
        : out_(path, std::ios::app), metrics_(m) {}

    void request(const MoldGap& gap) override {
        metrics_.onRecoveryRequest();
        if (out_) {
            out_ << gap.session << "," << gap.start_seq << "," << gap.count << "\n";
        }
    }

private:
    std::ofstream out_;
    MetricsRegistry& metrics_;
};

bool publishEvent(SPSCQueue<FeedEvent, 65536>& q,
                  MetricsRegistry& metrics,
                  const FeedEvent& e) {
    for (int retry = 0; retry < 200; retry++) {
        if (q.push(e)) return true;
        if ((retry % 25) == 24) {
            std::this_thread::yield();
        }
    }
    metrics.onQueueDrop();
    return false;
}

void wireITCHCallbacks(ITCH::ITCH50Parser& parser,
                       SPSCQueue<FeedEvent, 65536>& queue,
                       MetricsRegistry& metrics) {
    parser.on_add = [&](const AddOrderMsg& m) {
        FeedEvent e;
        e.type = MsgType::ADD_ORDER;
        e.add = m;
        publishEvent(queue, metrics, e);
        metrics.onParsedMessage();
    };
    parser.on_modify = [&](const ModifyOrderMsg& m) {
        FeedEvent e;
        e.type = MsgType::MODIFY_ORDER;
        e.modify = m;
        publishEvent(queue, metrics, e);
        metrics.onParsedMessage();
    };
    parser.on_cancel = [&](const CancelOrderMsg& m) {
        FeedEvent e;
        e.type = MsgType::CANCEL_ORDER;
        e.cancel = m;
        publishEvent(queue, metrics, e);
        metrics.onParsedMessage();
    };
    parser.on_trade = [&](const TradeMsg& m) {
        FeedEvent e;
        e.type = MsgType::TRADE;
        e.trade = m;
        publishEvent(queue, metrics, e);
        metrics.onParsedMessage();
    };
    parser.on_status = [&](const TradingStatusMsg& m) {
        FeedEvent e;
        e.type = MsgType::TRADING_STATUS;
        e.status = m;
        publishEvent(queue, metrics, e);
        metrics.onParsedMessage();
    };
}

void wireUnifiedCallbacks(UnifiedParser& parser,
                          SPSCQueue<FeedEvent, 65536>& queue,
                          MetricsRegistry& metrics) {
    parser.on_add = [&](const AddOrderMsg& m) {
        FeedEvent e; e.type = MsgType::ADD_ORDER; e.add = m;
        publishEvent(queue, metrics, e); metrics.onParsedMessage();
    };
    parser.on_modify = [&](const ModifyOrderMsg& m) {
        FeedEvent e; e.type = MsgType::MODIFY_ORDER; e.modify = m;
        publishEvent(queue, metrics, e); metrics.onParsedMessage();
    };
    parser.on_cancel = [&](const CancelOrderMsg& m) {
        FeedEvent e; e.type = MsgType::CANCEL_ORDER; e.cancel = m;
        publishEvent(queue, metrics, e); metrics.onParsedMessage();
    };
    parser.on_trade = [&](const TradeMsg& m) {
        FeedEvent e; e.type = MsgType::TRADE; e.trade = m;
        publishEvent(queue, metrics, e); metrics.onParsedMessage();
    };
    parser.on_status = [&](const TradingStatusMsg& m) {
        FeedEvent e; e.type = MsgType::TRADING_STATUS; e.status = m;
        publishEvent(queue, metrics, e); metrics.onParsedMessage();
    };
}

bool runITCHFileSource(const Config& cfg,
                       ITCH::ITCH50Parser& parser,
                       std::atomic<bool>& stop,
                       uint64_t& produced) {
    const bool gz = hasGzipSuffix(cfg.input_file);
    std::vector<uint8_t> chunk(1 << 20);
    std::vector<uint8_t> carry;
    carry.reserve(chunk.size() * 2);

#if SIMD_HAS_ZLIB
    gzFile gzf = nullptr;
#endif
    std::ifstream in;

    if (gz) {
#if SIMD_HAS_ZLIB
        gzf = gzopen(cfg.input_file.c_str(), "rb");
        if (!gzf) return false;
#else
        return false;
#endif
    } else {
        in.open(cfg.input_file, std::ios::binary);
        if (!in) return false;
    }

    while (!stop.load(std::memory_order_relaxed)) {
        std::streamsize n = 0;
        if (gz) {
#if SIMD_HAS_ZLIB
            n = gzread(gzf, chunk.data(), (unsigned int)chunk.size());
#endif
        } else {
            in.read(reinterpret_cast<char*>(chunk.data()), chunk.size());
            n = in.gcount();
        }
        if (n <= 0) break;

        const size_t start = carry.size();
        carry.resize(start + (size_t)n);
        std::memcpy(carry.data() + start, chunk.data(), (size_t)n);

        size_t offset = 0;
        while (offset < carry.size()) {
            if (cfg.max_messages > 0 && produced >= cfg.max_messages) {
                stop.store(true, std::memory_order_relaxed);
                break;
            }
            const int c = parser.parseMessage(carry.data() + offset, carry.size() - offset);
            if (c > 0) {
                offset += (size_t)c;
                ++produced;
                continue;
            }
            if (c == 0) break;
            ++offset; // re-sync
        }
        if (offset > 0) {
            carry.erase(carry.begin(), carry.begin() + (std::ptrdiff_t)offset);
        }
    }

#if SIMD_HAS_ZLIB
    if (gzf) gzclose(gzf);
#endif
    return true;
}

bool runPcapMoldSource(const Config& cfg,
                       MoldUDP64Decoder& mold,
                       MetricsRegistry& metrics,
                       ActivePassiveArbiter& arbiter,
                       std::atomic<bool>& stop,
                       uint64_t& produced) {
    PcapReader p;
    if (!p.open(cfg.input_file)) return false;

    p.eachUdpPayload([&](const uint8_t* payload, size_t len) {
        if (stop.load(std::memory_order_relaxed)) return;
        metrics.onPacket(len);
        const uint64_t gaps_before = mold.gapCount();
        const bool ok = mold.decodePacket(payload, len);
        const uint64_t seq = mold.lastHeader().sequence;
        metrics.setLastSeq(seq);
        const bool new_gap = mold.gapCount() > gaps_before;
        if (new_gap) metrics.onSequenceGap();
        arbiter.onPacket(FeedChannel::A, seq, nowNs(), new_gap);

        if (!ok) metrics.onParseError();

        // Track produced approximately by message count.
        produced += mold.lastHeader().message_count;
        if (cfg.max_messages > 0 && produced >= cfg.max_messages) {
            stop.store(true, std::memory_order_relaxed);
        }
    });

    return true;
}

bool runUdpMoldSource(const Config& cfg,
                      MoldUDP64Decoder& mold,
                      MetricsRegistry& metrics,
                      ActivePassiveArbiter& arbiter,
                      std::atomic<bool>& stop,
                      uint64_t& produced) {
    UdpMulticastReceiver rx;
    if (!rx.open(cfg.mcast_group, cfg.mcast_port, cfg.iface_ip)) {
        return false;
    }

    const uint64_t end_ns = (cfg.run_seconds > 0)
        ? nowNs() + cfg.run_seconds * 1000000000ULL
        : 0;

    std::vector<uint8_t> buf(64 * 1024);
    while (!stop.load(std::memory_order_relaxed)) {
        if (end_ns > 0 && nowNs() >= end_ns) break;

        const ssize_t n = rx.recv(buf.data(), buf.size());
        if (n <= 0) continue;
        metrics.onPacket((size_t)n);

        const uint64_t gaps_before = mold.gapCount();
        const bool ok = mold.decodePacket(buf.data(), (size_t)n);
        const uint64_t seq = mold.lastHeader().sequence;
        const bool new_gap = mold.gapCount() > gaps_before;
        if (new_gap) metrics.onSequenceGap();
        metrics.setLastSeq(seq);
        arbiter.onPacket(FeedChannel::A, seq, nowNs(), new_gap);
        if (!ok) metrics.onParseError();

        produced += mold.lastHeader().message_count;
        if (cfg.max_messages > 0 && produced >= cfg.max_messages) break;
    }
    return true;
}

bool runFixTcpSource(const Config& cfg,
                     UnifiedParser& parser,
                     MetricsRegistry& metrics,
                     std::atomic<bool>& stop,
                     uint64_t& produced) {
    FixTcpSession fix;
    if (!fix.connectTo(cfg.fix_host, cfg.fix_port)) return false;

    if (!cfg.fix_logon.empty()) {
        fix.sendRaw(cfg.fix_logon.c_str(), cfg.fix_logon.size());
    }

    std::vector<char> buf(64 * 1024);
    std::vector<char> carry;
    carry.reserve(128 * 1024);
    const uint64_t end_ns = (cfg.run_seconds > 0)
        ? nowNs() + cfg.run_seconds * 1000000000ULL
        : 0;

    while (!stop.load(std::memory_order_relaxed)) {
        if (end_ns > 0 && nowNs() >= end_ns) break;

        const ssize_t n = fix.recv(buf.data(), buf.size());
        if (n <= 0) break;

        metrics.onPacket((size_t)n);
        const size_t start = carry.size();
        carry.resize(start + (size_t)n);
        std::memcpy(carry.data() + start, buf.data(), (size_t)n);

        size_t off = 0;
        while (off < carry.size()) {
            const size_t c = parser.parse(
                reinterpret_cast<const uint8_t*>(carry.data() + off),
                carry.size() - off,
                Protocol::FIX_44
            );
            if (c == 0) break;
            off += c;
            ++produced;
            if (cfg.max_messages > 0 && produced >= cfg.max_messages) {
                stop.store(true, std::memory_order_relaxed);
                break;
            }
        }
        if (off > 0) {
            carry.erase(carry.begin(), carry.begin() + (std::ptrdiff_t)off);
        }
    }
    return true;
}

} // namespace

int main(int argc, char** argv) {
    Config cfg;
    if (!parseArgs(argc, argv, cfg)) {
        printHelp(argv[0]);
        return 1;
    }

    std::error_code ec;
    std::filesystem::create_directories(cfg.out_dir, ec);
    if (ec) {
        std::fprintf(stderr, "failed creating out-dir: %s\n", cfg.out_dir.c_str());
        return 1;
    }

    MetricsRegistry metrics;
    PreTradeRiskEngine risk;
    RiskLimits lim;
    lim.max_spread_bps = cfg.max_spread_bps;
    risk.setGlobalLimits(lim);
    ActivePassiveArbiter arbiter;
    arbiter.setFailoverStaleNs(1'000'000'000ULL);

    auto queue = std::make_unique<SPSCQueue<FeedEvent, 65536>>();
    std::atomic<bool> stop{false};

    ITCH::ITCH50Parser itch;
    wireITCHCallbacks(itch, *queue, metrics);

    UnifiedParser unified;
    wireUnifiedCallbacks(unified, *queue, metrics);

    RecoveryLogRequester requester(cfg.out_dir + "/recovery_requests.csv", metrics);
    MoldUDP64Decoder mold(&requester);
    mold.onMessage([&](const uint8_t* msg, size_t len) {
        if (!arbiter.accept(FeedChannel::A)) return;
        if (!itch.parseBody(msg, len, false)) {
            metrics.onParseError();
        }
    });

    OrderBook book;

    // Consumer / risk thread
    std::thread consumer([&]() {
        FeedEvent ev;
        while (!stop.load(std::memory_order_relaxed) || queue->sizeApprox() > 0) {
            if (!queue->pop(ev)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
            switch (ev.type) {
                case MsgType::ADD_ORDER:    book.onAdd(ev.add); break;
                case MsgType::MODIFY_ORDER: book.onModify(ev.modify); break;
                case MsgType::CANCEL_ORDER: book.onCancel(ev.cancel); break;
                case MsgType::TRADE:        book.onTrade(ev.trade); break;
                default: break;
            }

            uint32_t sid = 0;
            if (ev.type == MsgType::ADD_ORDER) sid = ev.add.symbol_id;
            if (ev.type == MsgType::MODIFY_ORDER) sid = ev.modify.symbol_id;
            if (ev.type == MsgType::CANCEL_ORDER) sid = ev.cancel.symbol_id;
            if (ev.type == MsgType::TRADE) sid = ev.trade.symbol_id;
            if (sid != 0) {
                const TopOfBook tob = book.top(sid);
                if (tob.hasAsk() && tob.hasBid()) {
                    const int64_t spread = tob.spread();
                    const int64_t mid = tob.mid();
                    int64_t spread_bps = 0;
                    if (mid > 0) spread_bps = (spread * 10000) / mid;
                    const RiskDecision d = risk.evaluateMarketDataQuality(spread_bps);
                    if (!d.allowed) metrics.onRiskReject();
                }
            }
        }
    });

    // Observability thread
    std::thread obs([&]() {
        while (!stop.load(std::memory_order_relaxed)) {
            const MetricsSnapshot s = metrics.snapshot();
            writeMetricsJson(cfg.out_dir + "/metrics.json", s);
            std::this_thread::sleep_for(std::chrono::seconds(1));
        }
        const MetricsSnapshot s = metrics.snapshot();
        writeMetricsJson(cfg.out_dir + "/metrics.json", s);
    });

    uint64_t produced = 0;
    bool ok = false;
    switch (cfg.mode) {
        case SourceMode::ITCH_FILE:
            ok = runITCHFileSource(cfg, itch, stop, produced);
            break;
        case SourceMode::PCAP_MOLD:
            ok = runPcapMoldSource(cfg, mold, metrics, arbiter, stop, produced);
            break;
        case SourceMode::UDP_MOLD:
            ok = runUdpMoldSource(cfg, mold, metrics, arbiter, stop, produced);
            break;
        case SourceMode::FIX_TCP:
            ok = runFixTcpSource(cfg, unified, metrics, stop, produced);
            break;
    }

    stop.store(true, std::memory_order_relaxed);
    consumer.join();
    obs.join();

    const MetricsSnapshot s = metrics.snapshot();
    std::printf("=== SIMD Gateway ===\n");
    std::printf("ok:                 %s\n", ok ? "true" : "false");
    std::printf("mode:               %d\n", (int)cfg.mode);
    std::printf("produced msgs:      %llu\n", (unsigned long long)produced);
    std::printf("parsed msgs:        %llu\n", (unsigned long long)s.parsed_messages);
    std::printf("queue drops:        %llu\n", (unsigned long long)s.queue_drops);
    std::printf("parse errors:       %llu\n", (unsigned long long)s.parse_errors);
    std::printf("sequence gaps:      %llu\n", (unsigned long long)s.sequence_gaps);
    std::printf("recovery requests:  %llu\n", (unsigned long long)s.recovery_requests);
    std::printf("risk rejections:    %llu\n", (unsigned long long)s.risk_rejections);
    std::printf("metrics file:       %s\n", (cfg.out_dir + "/metrics.json").c_str());
    std::printf("recovery file:      %s\n", (cfg.out_dir + "/recovery_requests.csv").c_str());

    return ok ? 0 : 1;
}
