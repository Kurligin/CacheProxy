// Тесты ProxyServer: главный цикл, client_allow, 503 при переполнении, сигналы, остановка.
#include <csignal>
#include <gtest/gtest.h>
#include <string>
#include <thread>
#include <vector>

#include "cacheproxy/proxy_server.hpp"
#include "test_support.hpp"

using namespace testsupport;
using cacheproxy::Config;
using cacheproxy::IoStatus;
using cacheproxy::ProxyServer;

namespace {

uint16_t freePort() {
    cacheproxy::TcpListener l;
    l.bind("127.0.0.1", 0, 1);
    return l.localPort();
}

Config testConfig() {
    Config c;
    c.listenAddress = "127.0.0.1";
    c.listenPort = freePort();
    c.clientAllow = {"127.0.0.0/8"};
    c.workerThreads = 16;
    c.acceptQueue = 4;
    c.ioTimeoutMs = std::chrono::milliseconds(3000);
    c.connectTimeoutMs = std::chrono::milliseconds(1000);
    return c;
}

// Сервер в отдельном потоке с журналами во временном каталоге.
class RunningServer {
  public:
    explicit RunningServer(Config config) : config_(std::move(config)) {
        log_.open((dir_ / "access.log").string(), (dir_ / "error.log").string(),
                  cacheproxy::LogLevel::Info);
        ProxyServer::installSignalHandlers();
        ProxyServer::Options options;
        options.deniedDestOverride = cacheproxy::NetAcl{};  // тестовые серверы на 127.0.0.1
        server_ = std::make_unique<ProxyServer>(config_, filter_, log_, options);
        server_->bind();
        thread_ = std::thread([this] { exitCode_ = server_->run(); });
    }
    ~RunningServer() { stop(); }
    RunningServer(const RunningServer&) = delete;
    RunningServer& operator=(const RunningServer&) = delete;
    RunningServer(RunningServer&&) = delete;
    RunningServer& operator=(RunningServer&&) = delete;

    int stop() {
        if (thread_.joinable()) {
            server_->requestStop();
            thread_.join();
        }
        return exitCode_;
    }
    bool joinWithin(std::chrono::milliseconds timeout) {
        if (!eventually([this] { return exitCode_ != -1; }, timeout)) {
            return false;
        }
        thread_.join();
        return true;
    }
    uint16_t port() const { return server_->port(); }
    std::string accessLog() const { return readFile(dir_ / "access.log"); }
    std::string errorLog() const { return readFile(dir_ / "error.log"); }
    fs::path path(const char* name) const { return dir_ / name; }

  private:
    TempDir dir_;
    Config config_;
    cacheproxy::UrlFilter filter_;
    cacheproxy::Logger log_;
    std::unique_ptr<ProxyServer> server_;
    std::thread thread_;
    std::atomic<int> exitCode_{-1};
};

std::string okHandler(const RecordedRequest&) {
    return httpResponse(200, "Cache-Control: max-age=60\r\n", "hello");
}

}  // namespace

TEST(ProxyServer, ServesRequestsAndStopsCleanly) {
    OriginServer origin(okHandler);
    RunningServer server(testConfig());
    const Response a = request(server.port(), get(origin.port(), "/a"));
    ASSERT_TRUE(a.ok);
    EXPECT_EQ(a.body, "hello");
    EXPECT_EQ(request(server.port(), get(origin.port(), "/a")).head.headers.get("X-Cache"), "HIT");
    EXPECT_EQ(server.stop(), 0);
    const std::string err = server.errorLog();
    EXPECT_NE(err.find("listening on 127.0.0.1:"), std::string::npos) << err;
    EXPECT_NE(err.find("[INFO] stopped"), std::string::npos) << err;
    EXPECT_EQ(countLines(server.accessLog()), 2U);
}

TEST(ProxyServer, RejectsClientsOutsideAllowList) {
    // FR-1.2: соединение вне client_allow закрывается без ответа, WARN в журнале ошибок.
    Config c = testConfig();
    c.clientAllow = {"10.0.0.0/8"};
    RunningServer server(c);
    auto s = connectTo(server.port());
    (void)s.writeAll("GET http://example.com/ HTTP/1.1\r\nHost: example.com\r\n\r\n");
    std::array<char, 64> buf{};
    const auto r = s.read(buf.data(), buf.size());
    EXPECT_NE(r.status, IoStatus::Ok);
    EXPECT_TRUE(eventually([&] {
        return server.errorLog().find("[WARN] connection from 127.0.0.1 rejected") !=
               std::string::npos;
    }));
}

TEST(ProxyServer, FullPoolAndQueueGive503) {
    // FR-1.3: все потоки заняты и очередь заполнена — 503 и закрытие соединения.
    Config c = testConfig();
    c.workerThreads = 16;
    c.acceptQueue = 0;
    RunningServer server(c);
    std::vector<cacheproxy::Socket> idle;
    idle.reserve(16);
    for (int i = 0; i < 16; ++i) {
        idle.push_back(connectTo(server.port()));  // занимают потоки, ожидая заголовок
    }
    std::this_thread::sleep_for(300ms);
    auto extra = connectTo(server.port());
    std::string buf;
    const Response r = readResponse(extra, buf);
    ASSERT_TRUE(r.ok);
    EXPECT_EQ(r.head.status, 503);
    EXPECT_NE(server.errorLog().find("503 Service Unavailable"), std::string::npos);
    EXPECT_EQ(server.accessLog().find(" 503 "), std::string::npos);  // только журнал ошибок
}

TEST(ProxyServer, SignalsReopenLogsAndHupIsIgnored) {
    OriginServer origin(okHandler);
    RunningServer server(testConfig());
    ASSERT_TRUE(request(server.port(), get(origin.port(), "/a")).ok);
    ASSERT_TRUE(eventually([&] { return countLines(server.accessLog()) == 1; }));

    // FR-6.3: logrotate переименовывает файл и посылает SIGUSR1.
    fs::rename(server.path("access.log"), server.path("access.log.1"));
    (void)std::raise(SIGUSR1);
    ASSERT_TRUE(
        eventually([&] { return server.errorLog().find("reopened") != std::string::npos; }));
    ASSERT_TRUE(request(server.port(), get(origin.port(), "/b")).ok);
    ASSERT_TRUE(eventually([&] { return countLines(server.accessLog()) == 1; }));
    EXPECT_EQ(countLines(readFile(server.path("access.log.1"))), 1U);

    // FR-5.3: SIGHUP в Релизе 1 не завершает процесс, пишется WARN.
    (void)std::raise(SIGHUP);
    ASSERT_TRUE(eventually(
        [&] { return server.errorLog().find("[WARN] SIGHUP ignored") != std::string::npos; }));
    EXPECT_TRUE(request(server.port(), get(origin.port(), "/c")).ok);
}

TEST(ProxyServer, SigtermStopsWithExitCodeZero) {
    RunningServer server(testConfig());
    auto open = connectTo(server.port());  // активное соединение закрывается сразу
    std::this_thread::sleep_for(100ms);
    (void)std::raise(SIGTERM);
    ASSERT_TRUE(server.joinWithin(3000ms));
    EXPECT_EQ(server.stop(), 0);
    std::array<char, 16> buf{};
    EXPECT_NE(open.read(buf.data(), buf.size()).status, IoStatus::Ok);
    EXPECT_NE(server.errorLog().find("stopping on signal 15"), std::string::npos);
}
