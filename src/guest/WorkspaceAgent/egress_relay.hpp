#pragma once
// Guest half of the controlled network (commercialization gap 4, D-20261103-05). In network mode "proxy" the VM
// has no NIC; apps are pointed at 127.0.0.1:kGuestProxyPort and every connection accepted there is relayed byte
// for byte over AF_HYPERV to the host egress proxy (VmId = parent, kDbiEgressService). The relay decides nothing:
// the host reads the CONNECT head and applies the allow list, so a process in this VM that talks to the host
// service directly gets exactly the same answers. Without the host proxy a connection simply fails.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <hvsocket.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

#include "shared/egress_policy.hpp"

namespace dbi::agent::egress {

constexpr long kMaxRelays = 64;              // connections at once; more are closed at once
constexpr unsigned long kHostConnectMs = 10000;

// One connection to the host proxy, or INVALID_SOCKET.
inline SOCKET connect_host() {
    SOCKET socket = ::socket(AF_HYPERV, SOCK_STREAM, HV_PROTOCOL_RAW);
    if (socket == INVALID_SOCKET) return INVALID_SOCKET;
    const DWORD connect_timeout = kHostConnectMs;
    setsockopt(socket, HV_PROTOCOL_RAW, HVSOCKET_CONNECT_TIMEOUT, reinterpret_cast<const char*>(&connect_timeout), sizeof(connect_timeout));
    SOCKADDR_HV address{};
    address.Family = AF_HYPERV;
    address.VmId = HV_GUID_PARENT;
    address.ServiceId = dbi::egress::kDbiEgressService;
    if (connect(socket, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
        closesocket(socket);
        return INVALID_SOCKET;
    }
    return socket;
}

inline bool send_all(SOCKET socket, const char* data, int size) {
    while (size > 0) {
        const int sent = send(socket, data, size, 0);
        if (sent == SOCKET_ERROR || sent <= 0) return false;
        data += sent;
        size -= sent;
    }
    return true;
}

// Copies both ways until both directions end or a send fails; an ended direction is passed on as a half close.
// The host proxy owns the idle limit; this side only stops when the host or the app closes. Closes both sockets.
inline void pump(SOCKET app, SOCKET host) {
    const DWORD send_timeout = 30000;
    setsockopt(app, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&send_timeout), sizeof(send_timeout));
    setsockopt(host, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&send_timeout), sizeof(send_timeout));
    std::vector<char> buffer(0x10000);
    bool from_app = true, from_host = true;
    while (from_app || from_host) {
        fd_set readable;
        FD_ZERO(&readable);
        if (from_app) FD_SET(app, &readable);
        if (from_host) FD_SET(host, &readable);
        timeval tick{5, 0};
        const int ready = select(0, &readable, nullptr, nullptr, &tick);
        if (ready == SOCKET_ERROR) break;
        if (ready == 0) continue;
        // An orderly end is passed on as a half close; a failure (reset) ends both sides at once.
        if (from_app && FD_ISSET(app, &readable)) {
            const int got = recv(app, buffer.data(), static_cast<int>(buffer.size()), 0);
            if (got > 0) { if (!send_all(host, buffer.data(), got)) break; }
            else if (got == 0) { from_app = false; shutdown(host, SD_SEND); }
            else break;
        }
        if (from_host && FD_ISSET(host, &readable)) {
            const int got = recv(host, buffer.data(), static_cast<int>(buffer.size()), 0);
            if (got > 0) { if (!send_all(app, buffer.data(), got)) break; }
            else if (got == 0) { from_host = false; shutdown(app, SD_SEND); }
            else break;
        }
    }
    closesocket(app);
    closesocket(host);
}

// The listener: 127.0.0.1:port bound exclusively (another process cannot take the port first or share it), its
// accept loop on its own thread for the agent's lifetime. ensure() is idempotent; when the port is still taken
// (connections in TIME_WAIT on it, or the agent this one replaced) it keeps trying in the background for up to
// five minutes. The object is a process-lifetime global (the retry thread uses it).
class Relay {
public:
    void ensure(std::uint16_t port) {
        std::lock_guard lock(mutex_);
        if (running_ || retrying_) return;
        last_error_ = start(port);
        if (!last_error_ || (last_error_ != WSAEADDRINUSE && last_error_ != WSAEACCES)) return;
        retrying_ = true;
        try {
            std::thread([this, port] {
                for (int attempt = 0; attempt < 150 && !running_; ++attempt) {
                    Sleep(2000);
                    std::lock_guard again(mutex_);
                    last_error_ = start(port);
                }
                retrying_ = false;
            }).detach();
        } catch (...) {
            retrying_ = false;
        }
    }
    bool running() const { return running_; }
    bool retrying() const { return retrying_; }
    int last_error() const { return last_error_; }

private:
    // 0 or the WSA error of socket/bind/listen (mutex_ held).
    int start(std::uint16_t port) {
        if (running_) return 0;
        listener_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listener_ == INVALID_SOCKET) return WSAGetLastError();
        BOOL exclusive = TRUE;
        setsockopt(listener_, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive));
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = htons(port);
        if (bind(listener_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == SOCKET_ERROR ||
            listen(listener_, SOMAXCONN) == SOCKET_ERROR) {
            const int error = WSAGetLastError();
            closesocket(listener_);
            listener_ = INVALID_SOCKET;
            return error;
        }
        try {
            std::thread([this] { accept_loop(); }).detach();
        } catch (...) {
            closesocket(listener_);
            listener_ = INVALID_SOCKET;
            return WSAENOBUFS;
        }
        running_ = true;
        return 0;
    }

public:
    long active() const { return active_.load(); }
    std::uint64_t accepted() const { return accepted_.load(); }
    std::uint64_t host_unreachable() const { return host_unreachable_.load(); }
    std::uint64_t over_limit() const { return over_limit_.load(); }

private:
    std::mutex mutex_;
    std::atomic<bool> running_{false}, retrying_{false};
    std::atomic<int> last_error_{0};
    void accept_loop() {
        while (true) {
            SOCKET app = accept(listener_, nullptr, nullptr);
            if (app == INVALID_SOCKET) { Sleep(200); continue; }
            ++accepted_;
            if (active_.fetch_add(1) >= kMaxRelays) {
                --active_;
                ++over_limit_;
                closesocket(app);
                continue;
            }
            try {
                std::thread([this, app] {
                    SOCKET host = connect_host();
                    if (host == INVALID_SOCKET) { ++host_unreachable_; closesocket(app); }
                    else pump(app, host);
                    --active_;
                }).detach();
            } catch (...) {
                --active_;
                closesocket(app);
            }
        }
    }
    SOCKET listener_ = INVALID_SOCKET;
    std::atomic<long> active_{0};
    std::atomic<std::uint64_t> accepted_{0}, host_unreachable_{0}, over_limit_{0};
};

}  // namespace dbi::agent::egress
