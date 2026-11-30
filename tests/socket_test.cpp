#include "cacheproxy/socket.hpp"

#include <arpa/inet.h>

#include <array>
#include <chrono>
#include <gtest/gtest.h>
#include <string>
#include <thread>

using namespace std::chrono_literals;
using cacheproxy::IoStatus;
using cacheproxy::Socket;
using cacheproxy::SocketError;
using cacheproxy::TcpListener;

namespace {

sockaddr_in loopback(uint16_t port) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    return a;
}

// Слушающий сокет на свободном порту 127.0.0.1 и пара соединённых сокетов.
struct Pair {
    TcpListener listener;
    Socket client;
    Socket server;

    Pair() {
        listener.bind("127.0.0.1", 0, 16);
        client = Socket::connectTo(loopback(listener.localPort()), 2000ms);
        EXPECT_TRUE(listener.waitAcceptable(2000ms));
        auto accepted = listener.accept();
        EXPECT_TRUE(accepted.has_value());
        server = std::move(*accepted);
    }
};

std::string readSome(Socket& s) {
    std::array<char, 4096> buf{};
    const auto r = s.read(buf.data(), buf.size());
    EXPECT_EQ(r.status, IoStatus::Ok);
    return {buf.data(), r.bytes};
}

}  // namespace

TEST(Socket, RoundTripAndPeerAddress) {
    Pair p;
    ASSERT_TRUE(p.client.valid());
    ASSERT_TRUE(p.server.valid());
    EXPECT_EQ(p.server.peerAddress(), "127.0.0.1");
    EXPECT_EQ(ntohl(p.server.peer().sin_addr.s_addr), INADDR_LOOPBACK);

    EXPECT_EQ(p.client.writeAll("hello").status, IoStatus::Ok);
    EXPECT_EQ(readSome(p.server), "hello");
    const std::string big(1 << 20, 'b');
    std::thread writer([&] { EXPECT_EQ(p.server.writeAll(big).status, IoStatus::Ok); });
    std::string received;
    std::array<char, 65536> buf{};
    while (received.size() < big.size()) {
        const auto r = p.client.read(buf.data(), buf.size());
        ASSERT_EQ(r.status, IoStatus::Ok);
        received.append(buf.data(), r.bytes);
    }
    writer.join();
    EXPECT_EQ(received, big);
}

TEST(Socket, ReadTimeout) {
    Pair p;
    p.server.setTimeout(100ms);
    std::array<char, 16> buf{};
    const auto start = std::chrono::steady_clock::now();
    const auto r = p.server.read(buf.data(), buf.size());
    EXPECT_EQ(r.status, IoStatus::Timeout);
    EXPECT_GE(std::chrono::steady_clock::now() - start, 90ms);
}

TEST(Socket, ShutdownWriteGivesPeerEof) {
    Pair p;
    ASSERT_EQ(p.client.writeAll("last").status, IoStatus::Ok);
    p.client.shutdownWrite();
    EXPECT_EQ(readSome(p.server), "last");
    std::array<char, 16> buf{};
    EXPECT_EQ(p.server.read(buf.data(), buf.size()).status, IoStatus::Closed);
    // В обратную сторону передача продолжается (полузакрытие для туннеля, FR-2.7).
    ASSERT_EQ(p.server.writeAll("reply").status, IoStatus::Ok);
    EXPECT_EQ(readSome(p.client), "reply");
}

TEST(Socket, WriteToClosedPeerIsErrorNotSigpipe) {
    Pair p;
    p.client.close();
    EXPECT_FALSE(p.client.valid());
    // Первая запись может пройти (данные уходят в буфер), дальнейшие — ошибка, без SIGPIPE.
    const std::string chunk(65536, 'x');
    IoStatus last = IoStatus::Ok;
    for (int i = 0; i < 50 && last == IoStatus::Ok; ++i) {
        last = p.server.writeAll(chunk).status;
        std::this_thread::sleep_for(5ms);
    }
    EXPECT_NE(last, IoStatus::Ok);
}

TEST(Socket, ConnectRefused) {
    // Порт, на котором точно никто не слушает: занять и сразу закрыть.
    uint16_t port = 0;
    {
        TcpListener l;
        l.bind("127.0.0.1", 0, 1);
        port = l.localPort();
    }
    try {
        (void)Socket::connectTo(loopback(port), 1000ms);
        FAIL() << "expected SocketError";
    } catch (const SocketError& e) {
        EXPECT_FALSE(e.timedOut());
        EXPECT_EQ(e.code(), ECONNREFUSED);
    }
}

TEST(Socket, MoveTransfersOwnership) {
    Pair p;
    Socket moved = std::move(p.server);
    EXPECT_FALSE(p.server.valid());  // NOLINT(bugprone-use-after-move): проверяем состояние
    EXPECT_TRUE(moved.valid());
    ASSERT_EQ(p.client.writeAll("x").status, IoStatus::Ok);
    EXPECT_EQ(readSome(moved), "x");
}

TEST(TcpListener, BindErrorsAreReported) {
    TcpListener a;
    a.bind("127.0.0.1", 0, 1);
    TcpListener b;
    EXPECT_THROW(b.bind("127.0.0.1", a.localPort(), 1), SocketError);  // порт занят
    TcpListener c;
    EXPECT_THROW(c.bind("not-an-ip", 0, 1), SocketError);
}

TEST(TcpListener, WaitAcceptableTimesOut) {
    TcpListener l;
    l.bind("127.0.0.1", 0, 1);
    EXPECT_FALSE(l.waitAcceptable(50ms));
    EXPECT_FALSE(l.accept().has_value());  // неблокирующий accept без соединений
}
