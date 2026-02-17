#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <string>

struct MetricsSnapshot {
    uint64_t ingest_packets = 0;
    uint64_t ingest_bytes = 0;
    uint64_t parsed_messages = 0;
    uint64_t queue_drops = 0;
    uint64_t parse_errors = 0;
    uint64_t sequence_gaps = 0;
    uint64_t recovery_requests = 0;
    uint64_t risk_rejections = 0;
    uint64_t last_seq = 0;
    uint64_t uptime_sec = 0;
};

class MetricsRegistry {
public:
    void onPacket(size_t bytes) {
        ingest_packets_.fetch_add(1, std::memory_order_relaxed);
        ingest_bytes_.fetch_add((uint64_t)bytes, std::memory_order_relaxed);
    }
    void onParsedMessage(uint64_t n = 1) {
        parsed_messages_.fetch_add(n, std::memory_order_relaxed);
    }
    void onQueueDrop() {
        queue_drops_.fetch_add(1, std::memory_order_relaxed);
    }
    void onParseError() {
        parse_errors_.fetch_add(1, std::memory_order_relaxed);
    }
    void onSequenceGap() {
        sequence_gaps_.fetch_add(1, std::memory_order_relaxed);
    }
    void onRecoveryRequest() {
        recovery_requests_.fetch_add(1, std::memory_order_relaxed);
    }
    void onRiskReject() {
        risk_rejections_.fetch_add(1, std::memory_order_relaxed);
    }
    void setLastSeq(uint64_t seq) {
        last_seq_.store(seq, std::memory_order_relaxed);
    }

    MetricsSnapshot snapshot() const {
        MetricsSnapshot s;
        s.ingest_packets = ingest_packets_.load(std::memory_order_relaxed);
        s.ingest_bytes = ingest_bytes_.load(std::memory_order_relaxed);
        s.parsed_messages = parsed_messages_.load(std::memory_order_relaxed);
        s.queue_drops = queue_drops_.load(std::memory_order_relaxed);
        s.parse_errors = parse_errors_.load(std::memory_order_relaxed);
        s.sequence_gaps = sequence_gaps_.load(std::memory_order_relaxed);
        s.recovery_requests = recovery_requests_.load(std::memory_order_relaxed);
        s.risk_rejections = risk_rejections_.load(std::memory_order_relaxed);
        s.last_seq = last_seq_.load(std::memory_order_relaxed);
        const auto now = std::chrono::steady_clock::now();
        s.uptime_sec = (uint64_t)std::chrono::duration_cast<std::chrono::seconds>(
            now - start_
        ).count();
        return s;
    }

private:
    std::chrono::steady_clock::time_point start_ = std::chrono::steady_clock::now();
    std::atomic<uint64_t> ingest_packets_{0};
    std::atomic<uint64_t> ingest_bytes_{0};
    std::atomic<uint64_t> parsed_messages_{0};
    std::atomic<uint64_t> queue_drops_{0};
    std::atomic<uint64_t> parse_errors_{0};
    std::atomic<uint64_t> sequence_gaps_{0};
    std::atomic<uint64_t> recovery_requests_{0};
    std::atomic<uint64_t> risk_rejections_{0};
    std::atomic<uint64_t> last_seq_{0};
};

inline bool writeMetricsJson(const std::string& path, const MetricsSnapshot& s) {
    std::ofstream out(path, std::ios::trunc);
    if (!out) return false;

    out << "{\n";
    out << "  \"ingest_packets\": " << s.ingest_packets << ",\n";
    out << "  \"ingest_bytes\": " << s.ingest_bytes << ",\n";
    out << "  \"parsed_messages\": " << s.parsed_messages << ",\n";
    out << "  \"queue_drops\": " << s.queue_drops << ",\n";
    out << "  \"parse_errors\": " << s.parse_errors << ",\n";
    out << "  \"sequence_gaps\": " << s.sequence_gaps << ",\n";
    out << "  \"recovery_requests\": " << s.recovery_requests << ",\n";
    out << "  \"risk_rejections\": " << s.risk_rejections << ",\n";
    out << "  \"last_seq\": " << s.last_seq << ",\n";
    out << "  \"uptime_sec\": " << s.uptime_sec << "\n";
    out << "}\n";
    return true;
}
