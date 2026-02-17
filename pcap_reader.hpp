#pragma once

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

// Minimal classic PCAP reader (not PCAPNG).
class PcapReader {
public:
    using UdpPayloadCallback = std::function<void(const uint8_t*, size_t)>;

    bool open(const std::string& path) {
        close();
        fp_ = std::fopen(path.c_str(), "rb");
        if (!fp_) return false;

        uint32_t magic = 0;
        if (std::fread(&magic, 1, 4, fp_) != 4) return false;

        if (magic == 0xa1b2c3d4u) {
            swap_ = false;
        } else if (magic == 0xd4c3b2a1u) {
            swap_ = true;
        } else {
            return false;
        }

        uint8_t rest[20] = {};
        if (std::fread(rest, 1, sizeof(rest), fp_) != sizeof(rest)) return false;
        return true;
    }

    void close() {
        if (fp_) {
            std::fclose(fp_);
            fp_ = nullptr;
        }
    }

    bool eachUdpPayload(const UdpPayloadCallback& cb) {
        if (!fp_) return false;

        while (true) {
            uint32_t hdr[4] = {};
            if (std::fread(hdr, 1, sizeof(hdr), fp_) != sizeof(hdr)) {
                break;
            }
            uint32_t incl_len = swap_ ? bswap32(hdr[2]) : hdr[2];
            if (incl_len == 0) continue;

            buf_.resize(incl_len);
            if (std::fread(buf_.data(), 1, incl_len, fp_) != incl_len) break;

            const uint8_t* p = buf_.data();
            const uint8_t* end = p + incl_len;
            if (incl_len < 14) continue;

            // Ethernet
            uint16_t ethertype = (uint16_t)((p[12] << 8) | p[13]);
            if (ethertype != 0x0800) continue; // IPv4 only
            p += 14;
            if (p + 20 > end) continue;

            // IPv4
            const uint8_t version = (uint8_t)(p[0] >> 4);
            const uint8_t ihl = (uint8_t)(p[0] & 0x0f);
            if (version != 4 || ihl < 5) continue;
            const size_t ip_hdr_len = (size_t)ihl * 4;
            if (p + ip_hdr_len > end) continue;
            const uint8_t proto = p[9];
            if (proto != 17) continue; // UDP
            p += ip_hdr_len;
            if (p + 8 > end) continue;

            const uint16_t udp_len = (uint16_t)((p[4] << 8) | p[5]);
            if (udp_len < 8) continue;
            p += 8;
            if (p > end) continue;

            size_t payload_len = (size_t)(end - p);
            if (payload_len > (size_t)udp_len - 8) payload_len = (size_t)udp_len - 8;
            if (payload_len == 0) continue;

            cb(p, payload_len);
        }
        return true;
    }

private:
    static uint32_t bswap32(uint32_t x) {
        return ((x & 0x000000ffu) << 24)
             | ((x & 0x0000ff00u) << 8)
             | ((x & 0x00ff0000u) >> 8)
             | ((x & 0xff000000u) >> 24);
    }

    FILE* fp_ = nullptr;
    bool swap_ = false;
    std::vector<uint8_t> buf_{};
};
