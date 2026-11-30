// Интеграционные тесты ClientSession: прокси и тестовый целевой сервер на 127.0.0.1,
// клиент общается с прокси через настоящие TCP-соединения.
#include <gtest/gtest.h>
#include <string>

#include "cacheproxy/upstream_client.hpp"
#include "test_support.hpp"

using namespace testsupport;
using cacheproxy::IoStatus;

namespace {

// Целевой сервер с набором ресурсов по путям.
std::string originHandler(const RecordedRequest& r) {
    const std::string& t = r.head.target;
    if (r.head.method == "POST" || r.head.method == "PUT") {
        return httpResponse(200, "", "echo:" + r.body);
    }
    if (t == "/cached" || t == "/cached2") {
        return httpResponse(200, "Cache-Control: max-age=60\r\nContent-Type: text/plain\r\n",
                            "cached-body");
    }
    if (t == "/nostore") {
        return httpResponse(200, "Cache-Control: no-store\r\n", "fresh");
    }
    if (t == "/chunked") {
        return "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nCache-Control: max-age=60\r\n\r\n"
               "5\r\nhello\r\n6\r\n world\r\n0\r\n\r\n";
    }
    if (t == "/untilclose") {
        return "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nCache-Control: no-store\r\n\r\n"
               "streamed until close";
    }
    if (t == "/big") {
        return httpResponse(200, "Cache-Control: max-age=60\r\n", std::string(5000, 'B'));
    }
    if (t == "/hang") {
        return OriginServer::kHang;
    }
    if (t == "/garbage") {
        return "NOT HTTP AT ALL\r\n\r\n";
    }
    if (t == "/interim") {
        return "HTTP/1.1 103 Early Hints\r\nLink: </s.css>\r\n\r\n" +
               httpResponse(200, "", "after-hints");
    }
    return httpResponse(404, "", "not found");
}

std::string header(const Response& r, const char* name) {
    const auto v = r.head.headers.get(name);
    return v ? std::string(*v) : std::string("<none>");
}

}  // namespace

// ----------------------------------------------------------------- Кеш (FR-3.1 – 3.8)

TEST(Session, MissThenHitFromSharedCache) {
    OriginServer origin(originHandler);
    ProxyHarness proxy;
    const Response a = request(proxy.port(), get(origin.port(), "/cached"));
    ASSERT_TRUE(a.ok);
    EXPECT_EQ(a.head.status, 200);
    EXPECT_EQ(a.body, "cached-body");
    EXPECT_EQ(header(a, "X-Cache"), "MISS");
    EXPECT_EQ(header(a, "Via"), "1.1 cacheproxy");

    // Другое соединение (другой «пользователь») получает ответ из кеша (US-3).
    const Response b = request(proxy.port(), get(origin.port(), "/cached"));
    ASSERT_TRUE(b.ok);
    EXPECT_EQ(b.body, "cached-body");
    EXPECT_EQ(header(b, "X-Cache"), "HIT");
    EXPECT_EQ(header(b, "Via"), "1.1 cacheproxy");  // ровно одна запись о прокси
    EXPECT_NE(header(b, "Age"), "<none>");
    EXPECT_EQ(header(b, "Content-Type"), "text/plain");
    EXPECT_EQ(origin.count(), 1U);
}

TEST(Session, HeadIsServedFromGetEntry) {
    OriginServer origin(originHandler);
    ProxyHarness proxy;
    ASSERT_TRUE(request(proxy.port(), get(origin.port(), "/cached")).ok);
    const std::string host = "127.0.0.1:" + std::to_string(origin.port());
    const Response h =
        request(proxy.port(),
                "HEAD http://" + host + "/cached HTTP/1.1\r\nHost: " + host + "\r\n\r\n", "HEAD");
    ASSERT_TRUE(h.ok);
    EXPECT_EQ(header(h, "X-Cache"), "HIT");
    EXPECT_EQ(header(h, "Content-Length"), "11");
    EXPECT_TRUE(h.body.empty());
    EXPECT_EQ(origin.count(), 1U);
}

TEST(Session, NoStoreAndNoCacheRequestsGoToOrigin) {
    OriginServer origin(originHandler);
    ProxyHarness proxy;
    ASSERT_TRUE(request(proxy.port(), get(origin.port(), "/nostore")).ok);
    ASSERT_TRUE(request(proxy.port(), get(origin.port(), "/nostore")).ok);
    EXPECT_EQ(origin.count(), 2U);
    // FR-3.8: принудительное обновление (no-cache в запросе) не использует запись.
    ASSERT_TRUE(request(proxy.port(), get(origin.port(), "/cached")).ok);
    const Response r =
        request(proxy.port(), get(origin.port(), "/cached", "Cache-Control: no-cache\r\n"));
    ASSERT_TRUE(r.ok);
    EXPECT_EQ(header(r, "X-Cache"), "MISS");
    EXPECT_EQ(origin.count(), 4U);
}

TEST(Session, PostForwardsBodyAndInvalidatesEntry) {
    OriginServer origin(originHandler);
    ProxyHarness proxy;
    ASSERT_TRUE(request(proxy.port(), get(origin.port(), "/cached")).ok);
    const std::string host = "127.0.0.1:" + std::to_string(origin.port());
    const Response p =
        request(proxy.port(), "POST http://" + host + "/cached HTTP/1.1\r\nHost: " + host +
                                  "\r\nContent-Length: 5\r\n\r\nhello");
    ASSERT_TRUE(p.ok);
    EXPECT_EQ(p.body, "echo:hello");
    // FR-3.7: после 2xx на POST запись удалена — следующий GET идёт к серверу.
    const Response g = request(proxy.port(), get(origin.port(), "/cached"));
    EXPECT_EQ(header(g, "X-Cache"), "MISS");
    EXPECT_EQ(origin.count(), 3U);
}

TEST(Session, ResponsesAboveMaxObjectAreNotCached) {
    OriginServer origin(originHandler);
    ProxyHarness::Options o;
    o.settings.maxObjectBytes = 1024;
    ProxyHarness proxy(o);
    const Response a = request(proxy.port(), get(origin.port(), "/big"));
    ASSERT_TRUE(a.ok);
    EXPECT_EQ(a.body.size(), 5000U);
    EXPECT_EQ(header(request(proxy.port(), get(origin.port(), "/big")), "X-Cache"), "MISS");
    EXPECT_EQ(proxy.cache.entries(), 0U);
    EXPECT_EQ(proxy.cache.usedBytes(), 0U);  // резерв возвращён
}

TEST(Session, ChunkedResponseIsCachedDecoded) {
    OriginServer origin(originHandler);
    ProxyHarness proxy;
    const Response a = request(proxy.port(), get(origin.port(), "/chunked"));
    ASSERT_TRUE(a.ok);
    EXPECT_EQ(a.body, "hello world");
    EXPECT_EQ(header(a, "Transfer-Encoding"), "chunked");
    const Response b = request(proxy.port(), get(origin.port(), "/chunked"));
    EXPECT_EQ(header(b, "X-Cache"), "HIT");
    EXPECT_EQ(header(b, "Content-Length"), "11");
    EXPECT_EQ(b.body, "hello world");
}

// ----------------------------------------------------------------- Пересылка (FR-2.x)

TEST(Session, ForwardsOriginFormWithoutHopByHopHeaders) {
    OriginServer origin(originHandler);
    ProxyHarness proxy;
    const Response r =
        request(proxy.port(), get(origin.port(), "/x?q=1",
                                  "Proxy-Connection: keep-alive\r\nProxy-Authorization: Basic x\r\n"
                                  "Connection: keep-alive, X-Secret\r\nX-Secret: 1\r\n"
                                  "Accept: text/html\r\n"));
    ASSERT_TRUE(r.ok);
    EXPECT_EQ(r.head.status, 404);
    const auto reqs = origin.requests();
    ASSERT_EQ(reqs.size(), 1U);
    const auto& h = reqs[0].head;
    EXPECT_EQ(h.target, "/x?q=1");
    EXPECT_EQ(h.headers.get("Host"), "127.0.0.1:" + std::to_string(origin.port()));
    EXPECT_EQ(h.headers.get("Connection"), "close");
    EXPECT_EQ(h.headers.get("Via"), "1.1 cacheproxy");
    EXPECT_EQ(h.headers.get("Accept"), "text/html");
    EXPECT_FALSE(h.headers.has("Proxy-Connection"));
    EXPECT_FALSE(h.headers.has("Proxy-Authorization"));
    EXPECT_FALSE(h.headers.has("X-Secret"));
    EXPECT_FALSE(h.headers.has("X-Forwarded-For"));
}

TEST(Session, ChunkedRequestBodyIsForwarded) {
    OriginServer origin(originHandler);
    ProxyHarness proxy;
    const std::string host = "127.0.0.1:" + std::to_string(origin.port());
    const Response r = request(
        proxy.port(), "PUT http://" + host + "/up HTTP/1.1\r\nHost: " + host +
                          "\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n2\r\nde\r\n0\r\n\r\n");
    ASSERT_TRUE(r.ok);
    EXPECT_EQ(r.body, "echo:abcde");
}

TEST(Session, ExpectContinueIsAnsweredByProxy) {
    OriginServer origin(originHandler);
    ProxyHarness proxy;
    const std::string host = "127.0.0.1:" + std::to_string(origin.port());
    auto s = connectTo(proxy.port());
    ASSERT_EQ(s.writeAll("POST http://" + host + "/p HTTP/1.1\r\nHost: " + host +
                         "\r\nExpect: 100-continue\r\nContent-Length: 4\r\n\r\n")
                  .status,
              IoStatus::Ok);
    std::string buf;
    const Response interim = readResponse(s, buf, "POST", true);
    ASSERT_TRUE(interim.ok);
    EXPECT_EQ(interim.head.status, 100);
    ASSERT_EQ(s.writeAll("body").status, IoStatus::Ok);
    const Response final = readResponse(s, buf, "POST");
    ASSERT_TRUE(final.ok);
    EXPECT_EQ(final.body, "echo:body");
    EXPECT_FALSE(origin.requests()[0].head.headers.has("Expect"));
}

TEST(Session, KeepAliveServesSeveralRequests) {
    OriginServer origin(originHandler);
    ProxyHarness proxy;
    auto s = connectTo(proxy.port());
    std::string buf;
    for (const char* path : {"/cached", "/cached", "/chunked", "/nostore"}) {
        ASSERT_EQ(s.writeAll(get(origin.port(), path)).status, IoStatus::Ok);
        const Response r = readResponse(s, buf);
        ASSERT_TRUE(r.ok) << path;
        EXPECT_EQ(r.head.status, 200) << path;
    }
    EXPECT_EQ(origin.count(), 3U);  // второй /cached — из кеша
}

TEST(Session, PipelinedRequestsOnOneConnection) {
    OriginServer origin(originHandler);
    ProxyHarness proxy;
    auto s = connectTo(proxy.port());
    ASSERT_EQ(s.writeAll(get(origin.port(), "/cached") + get(origin.port(), "/cached2")).status,
              IoStatus::Ok);
    std::string buf;
    EXPECT_EQ(readResponse(s, buf).body, "cached-body");
    EXPECT_EQ(readResponse(s, buf).body, "cached-body");
}

TEST(Session, UnknownLengthBodyToHttp10ClientEndsWithClose) {
    // FR-2.3: клиенту HTTP/1.0 тело без chunked, соединение закрывается после ответа.
    OriginServer origin(originHandler);
    ProxyHarness proxy;
    const std::string host = "127.0.0.1:" + std::to_string(origin.port());
    const Response r = request(proxy.port(), "GET http://" + host + "/untilclose HTTP/1.0\r\n\r\n");
    ASSERT_TRUE(r.ok);
    EXPECT_EQ(r.body, "streamed until close");
    EXPECT_EQ(header(r, "Transfer-Encoding"), "<none>");
    EXPECT_EQ(header(r, "Connection"), "close");
    // Клиенту HTTP/1.1 — chunked.
    const Response c = request(proxy.port(), get(origin.port(), "/untilclose"));
    EXPECT_EQ(header(c, "Transfer-Encoding"), "chunked");
    EXPECT_EQ(c.body, "streamed until close");
}

TEST(Session, InterimResponsesAreSkipped) {
    OriginServer origin(originHandler);
    ProxyHarness proxy;
    const Response r = request(proxy.port(), get(origin.port(), "/interim"));
    ASSERT_TRUE(r.ok);
    EXPECT_EQ(r.head.status, 200);
    EXPECT_EQ(r.body, "after-hints");
}

// ----------------------------------------------------------------- Ошибки (FR-2.1, 2.2, 1.5)

TEST(Session, RequestErrors) {
    OriginServer origin(originHandler);
    ProxyHarness proxy;
    const std::string host = "127.0.0.1:" + std::to_string(origin.port());
    EXPECT_EQ(request(proxy.port(), "GET /index.html HTTP/1.1\r\nHost: h\r\n\r\n").head.status,
              400);
    EXPECT_EQ(
        request(proxy.port(), "TRACE http://" + host + "/ HTTP/1.1\r\nHost: h\r\n\r\n").head.status,
        501);
    EXPECT_EQ(request(proxy.port(), "POST http://" + host +
                                        "/ HTTP/1.1\r\nHost: h\r\nContent-Length: 3\r\n"
                                        "Transfer-Encoding: chunked\r\n\r\n")
                  .head.status,
              400);
    EXPECT_EQ(request(proxy.port(), "GET http://" + host + "/" + std::string(9000, 'a') +
                                        " HTTP/1.1\r\nHost: h\r\n\r\n")
                  .head.status,
              414);
    EXPECT_EQ(
        request(proxy.port(), "GET https://" + host + "/ HTTP/1.1\r\nHost: h\r\n\r\n").head.status,
        400);
    EXPECT_EQ(origin.count(), 0U);
    // FR-6.2: каждый ответ с ошибкой — запись WARN в журнале ошибок.
    const std::string err = proxy.errorLog();
    size_t warns = 0;
    for (size_t pos = err.find("[WARN]"); pos != std::string::npos;
         pos = err.find("[WARN]", pos + 1)) {
        ++warns;
    }
    EXPECT_EQ(warns, 5U) << err;
}

TEST(Session, UpstreamErrors) {
    ProxyHarness::Options o;
    o.settings.ioTimeout = 300ms;
    ProxyHarness proxy(o);
    // Отказ в соединении — 502.
    uint16_t closedPort = 0;
    {
        cacheproxy::TcpListener l;
        l.bind("127.0.0.1", 0, 1);
        closedPort = l.localPort();
    }
    EXPECT_EQ(request(proxy.port(), get(closedPort, "/")).head.status, 502);
    // Имя не разрешается — 502 (если DNS окружения не подменяет несуществующие имена).
    if (!dnsAnswersNonexistentNames()) {
        EXPECT_EQ(
            request(proxy.port(),
                    "GET http://nonexistent.invalid/ HTTP/1.1\r\nHost: nonexistent.invalid\r\n\r\n")
                .head.status,
            502);
    }
    // Сервер не отвечает за io_timeout_ms — 504; ответ не по HTTP — 502.
    OriginServer origin(originHandler);
    EXPECT_EQ(request(proxy.port(), get(origin.port(), "/hang")).head.status, 504);
    EXPECT_EQ(request(proxy.port(), get(origin.port(), "/garbage")).head.status, 502);
    EXPECT_NE(proxy.errorLog().find("[ERROR]"), std::string::npos);
}

TEST(Session, ClientHeaderTimeoutGives504) {
    ProxyHarness::Options o;
    o.settings.ioTimeout = 200ms;
    ProxyHarness proxy(o);
    auto s = connectTo(proxy.port());
    ASSERT_EQ(s.writeAll("GET http://example.com/ HTTP/1.1\r\n").status, IoStatus::Ok);
    std::string buf;
    const Response r = readResponse(s, buf);
    ASSERT_TRUE(r.ok);
    EXPECT_EQ(r.head.status, 504);
}

// ----------------------------------------------------------------- Доступ (FR-4.2, FR-2.6)

TEST(Session, FilterBlocksBeforeCacheAndOrigin) {
    OriginServer origin(originHandler);
    ProxyHarness::Options o;
    o.rules = "prefix http://127.0.0.1:" + std::to_string(origin.port()) + "/cached\n";
    ProxyHarness proxy(o);
    const Response r = request(proxy.port(), get(origin.port(), "/cached"));
    ASSERT_TRUE(r.ok);
    EXPECT_EQ(r.head.status, 403);
    EXPECT_EQ(origin.count(), 0U);
    ASSERT_TRUE(eventually([&] { return countLines(proxy.accessLog()) == 1; }));
    EXPECT_NE(proxy.accessLog().find(" 403 "), std::string::npos);
    EXPECT_NE(proxy.accessLog().find("BLOCKED"), std::string::npos);
    EXPECT_EQ(proxy.errorLog().find("[WARN]"), std::string::npos);  // 403 — не ошибка прокси
}

TEST(Session, InternalDestinationsAreDenied) {
    OriginServer origin(originHandler);
    ProxyHarness::Options o;
    o.denied = cacheproxy::makeDeniedDestinations(false, {});
    ProxyHarness proxy(o);
    EXPECT_EQ(request(proxy.port(), get(origin.port(), "/cached")).head.status, 403);
    const std::string zero = "GET http://0.0.0.0:" + std::to_string(origin.port()) +
                             "/ HTTP/1.1\r\nHost: 0.0.0.0\r\n\r\n";
    EXPECT_EQ(request(proxy.port(), zero).head.status, 403);
    EXPECT_EQ(origin.count(), 0U);
}

// ----------------------------------------------------------------- CONNECT (FR-2.7)

TEST(Session, ConnectTunnelRelaysBothWays) {
    EchoServer echo;
    ProxyHarness::Options o;
    o.settings.connectPorts = {443, echo.port()};
    ProxyHarness proxy(o);
    auto s = connectTo(proxy.port());
    const std::string target = "127.0.0.1:" + std::to_string(echo.port());
    // Данные сразу вслед за запросом (как TLS ClientHello) тоже доходят.
    ASSERT_EQ(
        s.writeAll("CONNECT " + target + " HTTP/1.1\r\nHost: " + target + "\r\n\r\nearly").status,
        IoStatus::Ok);
    std::string buf;
    std::array<char, 1024> tmp{};
    while (buf.find("\r\n\r\n") == std::string::npos) {
        const auto r = s.read(tmp.data(), tmp.size());
        ASSERT_EQ(r.status, IoStatus::Ok);
        buf.append(tmp.data(), r.bytes);
    }
    EXPECT_EQ(buf.rfind("HTTP/1.1 200 Connection Established\r\n", 0), 0U);
    buf.erase(0, buf.find("\r\n\r\n") + 4);
    ASSERT_EQ(s.writeAll(" and more").status, IoStatus::Ok);
    s.shutdownWrite();  // полузакрытие: эхо-сервер получит EOF и закроет свою сторону
    while (true) {
        const auto r = s.read(tmp.data(), tmp.size());
        if (r.status != IoStatus::Ok) {
            EXPECT_EQ(r.status, IoStatus::Closed);
            break;
        }
        buf.append(tmp.data(), r.bytes);
    }
    EXPECT_EQ(buf, "early and more");
    s.close();
    // Строка журнала пишется при закрытии туннеля.
    for (int i = 0; i < 100 && proxy.accessLog().find("TUNNEL") == std::string::npos; ++i) {
        std::this_thread::sleep_for(10ms);
    }
    EXPECT_NE(proxy.accessLog().find("\"CONNECT " + target + " HTTP/1.1\" 200"), std::string::npos)
        << proxy.accessLog();
}

TEST(Session, ConnectRestrictions) {
    EchoServer echo;
    ProxyHarness::Options o;
    o.rules = "domain blocked.example\n";
    o.settings.connectPorts = {443, echo.port()};
    o.denied = cacheproxy::makeDeniedDestinations(false, {});
    ProxyHarness proxy(o);
    // Порт не из connect_ports.
    EXPECT_EQ(
        request(proxy.port(), "CONNECT example.com:25 HTTP/1.1\r\nHost: x\r\n\r\n").head.status,
        403);
    // Правило domain.
    EXPECT_EQ(request(proxy.port(), "CONNECT www.blocked.example:443 HTTP/1.1\r\nHost: x\r\n\r\n")
                  .head.status,
              403);
    // Внутренний адрес назначения.
    const std::string target = "127.0.0.1:" + std::to_string(echo.port());
    EXPECT_EQ(
        request(proxy.port(), "CONNECT " + target + " HTTP/1.1\r\nHost: x\r\n\r\n").head.status,
        403);
}

// ----------------------------------------------------------------- Журнал доступа (FR-6.1)

TEST(Session, AccessLogHasLinePerRequest) {
    OriginServer origin(originHandler);
    ProxyHarness proxy;
    ASSERT_TRUE(request(proxy.port(), get(origin.port(), "/cached")).ok);
    ASSERT_TRUE(request(proxy.port(), get(origin.port(), "/cached")).ok);
    ASSERT_TRUE(request(proxy.port(), "BROKEN\r\n\r\n").ok);
    ASSERT_TRUE(eventually([&] { return countLines(proxy.accessLog()) == 3; }));
    const std::string log = proxy.accessLog();
    EXPECT_NE(log.find("127.0.0.1 - - ["), std::string::npos) << log;
    EXPECT_NE(log.find("/cached HTTP/1.1\" 200 "), std::string::npos) << log;
    EXPECT_NE(log.find(" MISS "), std::string::npos) << log;
    EXPECT_NE(log.find(" HIT "), std::string::npos) << log;
    EXPECT_NE(log.find("\"-\" 400 "), std::string::npos) << log;
    EXPECT_EQ(countLines(log), 3U);
}
