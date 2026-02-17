#pragma once

#include <cstdint>
#include <cstring>
#include <string>

#if defined(_WIN32)
// Windows transport support intentionally omitted in this first production cut.
using ssize_t = long long;
class UdpMulticastReceiver {
public:
    bool open(const std::string&, uint16_t, const std::string&) { return false; }
    ssize_t recv(uint8_t*, size_t) { return -1; }
    void close() {}
};

class FixTcpSession {
public:
    bool connectTo(const std::string&, uint16_t) { return false; }
    bool sendRaw(const char*, size_t) { return false; }
    ssize_t recv(char*, size_t) { return -1; }
    void close() {}
};
#else

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

class UdpMulticastReceiver {
public:
    bool open(const std::string& group_ip, uint16_t port, const std::string& iface_ip = "0.0.0.0") {
        close();
        fd_ = socket(AF_INET, SOCK_DGRAM, 0);
        if (fd_ < 0) return false;

        int reuse = 1;
        setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(port);
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        if (bind(fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
            close();
            return false;
        }

        ip_mreq mreq{};
        mreq.imr_multiaddr.s_addr = inet_addr(group_ip.c_str());
        mreq.imr_interface.s_addr = inet_addr(iface_ip.c_str());
        if (setsockopt(fd_, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq)) != 0) {
            close();
            return false;
        }

        return true;
    }

    ssize_t recv(uint8_t* buf, size_t len) {
        if (fd_ < 0) return -1;
        return ::recvfrom(fd_, buf, len, 0, nullptr, nullptr);
    }

    void close() {
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
    }

    ~UdpMulticastReceiver() { close(); }

private:
    int fd_ = -1;
};

class FixTcpSession {
public:
    bool connectTo(const std::string& host_ip, uint16_t port) {
        close();
        fd_ = socket(AF_INET, SOCK_STREAM, 0);
        if (fd_ < 0) return false;

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(port);
        addr.sin_addr.s_addr = inet_addr(host_ip.c_str());
        if (::connect(fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
            close();
            return false;
        }
        return true;
    }

    bool sendRaw(const char* data, size_t len) {
        if (fd_ < 0) return false;
        const ssize_t sent = ::send(fd_, data, len, 0);
        return sent == (ssize_t)len;
    }

    ssize_t recv(char* buf, size_t len) {
        if (fd_ < 0) return -1;
        return ::recv(fd_, buf, len, 0);
    }

    void close() {
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
    }

    ~FixTcpSession() { close(); }

private:
    int fd_ = -1;
};

#endif
