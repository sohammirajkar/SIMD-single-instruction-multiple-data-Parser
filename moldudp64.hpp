#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>

struct MoldUDP64Header {
    char session[11] = {};     // 10 chars + null terminator
    uint64_t sequence = 0;     // first message sequence number
    uint16_t message_count = 0;
};

struct MoldGap {
    std::string session;
    uint64_t start_seq = 0;
    uint64_t count = 0;
};

class RecoveryRequester {
public:
    virtual ~RecoveryRequester() = default;
    virtual void request(const MoldGap& gap) = 0;
};

class NullRecoveryRequester final : public RecoveryRequester {
public:
    void request(const MoldGap&) override {}
};

inline uint16_t readBE16(const uint8_t* p) {
    return (uint16_t)((uint16_t)p[0] << 8 | (uint16_t)p[1]);
}

inline uint64_t readBE64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) {
        v = (v << 8) | (uint64_t)p[i];
    }
    return v;
}

class MoldUDP64Decoder {
public:
    using MessageCallback = std::function<void(const uint8_t*, size_t)>;

    explicit MoldUDP64Decoder(RecoveryRequester* r = nullptr)
        : requester_(r ? r : &null_req_) {}

    void onMessage(MessageCallback cb) { on_msg_ = std::move(cb); }

    bool decodePacket(const uint8_t* packet, size_t len) {
        if (!packet || len < 20) return false;

        MoldUDP64Header h;
        std::memcpy(h.session, packet, 10);
        h.session[10] = '\0';
        h.sequence = readBE64(packet + 10);
        h.message_count = readBE16(packet + 18);

        last_header_ = h;
        detectGap(h);

        const uint8_t* p = packet + 20;
        const uint8_t* end = packet + len;
        uint16_t emitted = 0;

        while (emitted < h.message_count && p + 2 <= end) {
            const uint16_t mlen = readBE16(p);
            p += 2;
            if (p + mlen > end) return false;
            if (on_msg_) on_msg_(p, mlen);
            p += mlen;
            ++emitted;
        }

        if (emitted != h.message_count) return false;
        expected_next_seq_ = h.sequence + h.message_count;
        return true;
    }

    const MoldUDP64Header& lastHeader() const { return last_header_; }
    uint64_t expectedNextSeq() const { return expected_next_seq_; }
    uint64_t gapCount() const { return gap_count_; }

private:
    void detectGap(const MoldUDP64Header& h) {
        if (expected_next_seq_ == 0) {
            expected_next_seq_ = h.sequence + h.message_count;
            return;
        }
        if (h.sequence > expected_next_seq_) {
            ++gap_count_;
            MoldGap gap;
            gap.session = h.session;
            gap.start_seq = expected_next_seq_;
            gap.count = h.sequence - expected_next_seq_;
            requester_->request(gap);
        }
        // Duplicate/out-of-order packets are ignored by gap requester but caller
        // can still use sequence/HA logic outside this decoder.
    }

    MessageCallback on_msg_{};
    MoldUDP64Header last_header_{};
    uint64_t expected_next_seq_ = 0;
    uint64_t gap_count_ = 0;
    NullRecoveryRequester null_req_{};
    RecoveryRequester* requester_ = &null_req_;
};
