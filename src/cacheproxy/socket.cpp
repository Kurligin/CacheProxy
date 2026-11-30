#include "cacheproxy/socket.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <system_error>
#include <utility>

namespace cacheproxy {
namespace {

#ifdef MSG_NOSIGNAL
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;  // macOS: SIGPIPE отключается через SO_NOSIGPIPE
#endif

std::string errnoText(int err) { return std::generic_category().message(err); }

void setCloexec(int fd) { (void)::fcntl(fd, F_SETFD, FD_CLOEXEC); }

void setNonBlocking(int fd, bool on) {
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        (void)::fcntl(fd, F_SETFL, on ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK));
    }
}

void disableSigpipe([[maybe_unused]] int fd) {
#ifdef SO_NOSIGPIPE
    const int one = 1;
    (void)::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
}

int newTcpSocket() {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        const int e = errno;
        throw SocketError("socket(): " + errnoText(e), e);
    }
    setCloexec(fd);
    disableSigpipe(fd);
    return fd;
}

bool isTimeout(int e) { return e == EAGAIN || e == EWOULDBLOCK; }
bool isClosed(int e) { return e == EPIPE || e == ECONNRESET; }

}  // namespace

SocketError::SocketError(const std::string& what, int code, bool timedOut)
    : std::runtime_error(what), code_(code), timedOut_(timedOut) {}

// ------------------------------------------------------------------ Socket

Socket::Socket(int fd, sockaddr_in peer) : fd_(fd), peer_(peer) {}

Socket::~Socket() { close(); }

Socket::Socket(Socket&& other) noexcept : fd_(std::exchange(other.fd_, -1)), peer_(other.peer_) {}

Socket& Socket::operator=(Socket&& other) noexcept {
    if (this != &other) {
        close();
        fd_ = std::exchange(other.fd_, -1);
        peer_ = other.peer_;
    }
    return *this;
}

Socket Socket::connectTo(const sockaddr_in& addr, std::chrono::milliseconds timeout) {
    Socket s(newTcpSocket(), addr);
    // Неблокирующий connect + poll: так ограничивается время установления соединения (FR-1.5).
    setNonBlocking(s.fd_, true);
    if (::connect(s.fd_, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) != 0) {
        if (errno != EINPROGRESS) {
            const int e = errno;
            throw SocketError("connect(): " + errnoText(e), e);
        }
        pollfd p{s.fd_, POLLOUT, 0};
        int rc = 0;
        do {
            rc = ::poll(&p, 1, static_cast<int>(timeout.count()));
        } while (rc < 0 && errno == EINTR);
        if (rc == 0) {
            throw SocketError("connect(): timed out", ETIMEDOUT, true);
        }
        if (rc < 0) {
            const int e = errno;
            throw SocketError("poll(): " + errnoText(e), e);
        }
        int err = 0;
        socklen_t len = sizeof err;
        if (::getsockopt(s.fd_, SOL_SOCKET, SO_ERROR, &err, &len) != 0) {
            err = errno;
        }
        if (err != 0) {
            throw SocketError("connect(): " + errnoText(err), err);
        }
    }
    setNonBlocking(s.fd_, false);
    return s;
}

std::string Socket::peerAddress() const {
    std::array<char, INET_ADDRSTRLEN> buf{};
    if (::inet_ntop(AF_INET, &peer_.sin_addr, buf.data(), buf.size()) == nullptr) {
        return "-";
    }
    return buf.data();
}

void Socket::setTimeout(std::chrono::milliseconds timeout) {
    timeval tv{};
    tv.tv_sec = static_cast<time_t>(timeout.count() / 1000);
    tv.tv_usec = static_cast<suseconds_t>((timeout.count() % 1000) * 1000);
    (void)::setsockopt(fd_, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    (void)::setsockopt(fd_, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
}

IoResult Socket::read(char* buf, size_t n) {
    while (true) {
        const ssize_t r = ::recv(fd_, buf, n, 0);
        if (r > 0) {
            return {IoStatus::Ok, static_cast<size_t>(r), 0};
        }
        if (r == 0) {
            return {IoStatus::Closed, 0, 0};
        }
        const int e = errno;
        if (e == EINTR) {
            continue;
        }
        if (isTimeout(e)) {
            return {IoStatus::Timeout, 0, e};
        }
        return {isClosed(e) ? IoStatus::Closed : IoStatus::Error, 0, e};
    }
}

IoResult Socket::writeAll(std::string_view data) {
    size_t sent = 0;
    while (sent < data.size()) {
        const ssize_t r = ::send(fd_, data.data() + sent, data.size() - sent, kSendFlags);
        if (r > 0) {
            sent += static_cast<size_t>(r);
            continue;
        }
        const int e = errno;
        if (r < 0 && e == EINTR) {
            continue;
        }
        if (r < 0 && isTimeout(e)) {
            return {IoStatus::Timeout, sent, e};
        }
        return {isClosed(e) ? IoStatus::Closed : IoStatus::Error, sent, e};
    }
    return {IoStatus::Ok, sent, 0};
}

void Socket::shutdownWrite() {
    if (fd_ >= 0) {
        (void)::shutdown(fd_, SHUT_WR);
    }
}

void Socket::shutdownBoth() {
    if (fd_ >= 0) {
        (void)::shutdown(fd_, SHUT_RDWR);
    }
}

void Socket::close() {
    if (fd_ >= 0) {
        (void)::close(fd_);
        fd_ = -1;
    }
}

// ------------------------------------------------------------------ TcpListener

TcpListener::~TcpListener() { close(); }

void TcpListener::bind(const std::string& address, uint16_t port, int backlog) {
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (::inet_pton(AF_INET, address.c_str(), &addr.sin_addr) != 1) {
        throw SocketError("invalid listen address '" + address + "'", EINVAL);
    }
    close();
    fd_ = newTcpSocket();
    const int one = 1;
    (void)::setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (::bind(fd_, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) != 0 ||
        ::listen(fd_, backlog) != 0) {
        const int e = errno;
        close();
        throw SocketError(
            "cannot listen on " + address + ":" + std::to_string(port) + ": " + errnoText(e), e);
    }
    // Неблокирующий: accept() после poll() не зависнет, если клиент уже отключился.
    setNonBlocking(fd_, true);
}

bool TcpListener::waitAcceptable(std::chrono::milliseconds timeout) const {
    pollfd p{fd_, POLLIN, 0};
    const int rc = ::poll(&p, 1, static_cast<int>(timeout.count()));
    return rc > 0 && (p.revents & POLLIN) != 0;
}

std::optional<Socket> TcpListener::accept() {
    sockaddr_in peer{};
    socklen_t len = sizeof peer;
    while (true) {
        const int fd = ::accept(fd_, reinterpret_cast<sockaddr*>(&peer), &len);
        if (fd >= 0) {
            setCloexec(fd);
            setNonBlocking(fd, false);  // на некоторых ОС флаг наследуется от слушающего сокета
            disableSigpipe(fd);
            return Socket(fd, peer);
        }
        if (errno == EINTR || errno == ECONNABORTED) {
            continue;
        }
        return std::nullopt;  // EAGAIN — соединений нет; EMFILE и др. — повторим позже
    }
}

uint16_t TcpListener::localPort() const {
    sockaddr_in addr{};
    socklen_t len = sizeof addr;
    if (::getsockname(fd_, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
        return 0;
    }
    return ntohs(addr.sin_port);
}

void TcpListener::close() {
    if (fd_ >= 0) {
        (void)::close(fd_);
        fd_ = -1;
    }
}

}  // namespace cacheproxy
