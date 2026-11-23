#include "cacheproxy/http_message.hpp"

#include <gtest/gtest.h>
#include <string>

#include "cacheproxy/http_headers.hpp"

using cacheproxy::HttpHeaders;
using cacheproxy::HttpRequest;
using cacheproxy::HttpResponse;
using cacheproxy::HttpVersion;

TEST(HttpHeaders, CaseInsensitiveLookupKeepsOrderAndCase) {
    HttpHeaders h;
    h.add("Content-Type", "text/html");
    h.add("X-A", "1");
    h.add("x-a", "2");
    EXPECT_EQ(h.get("content-type"), "text/html");
    EXPECT_EQ(h.get("X-A"), "1");
    EXPECT_EQ(h.getAll("X-a").size(), 2U);
    EXPECT_EQ(h.count("x-A"), 2U);
    EXPECT_FALSE(h.get("Missing").has_value());
    EXPECT_EQ(h.fields()[2].name, "x-a");
}

TEST(HttpHeaders, RemoveAndSet) {
    HttpHeaders h;
    h.add("A", "1");
    h.add("B", "2");
    h.add("a", "3");
    EXPECT_EQ(h.remove("A"), 2U);
    EXPECT_EQ(h.size(), 1U);
    h.set("b", "9");
    EXPECT_EQ(h.size(), 1U);
    EXPECT_EQ(h.get("B"), "9");
}

TEST(HttpHeaders, ListValuesAndTokens) {
    HttpHeaders h;
    h.add("Connection", "keep-alive, X-Foo");
    h.add("Connection", " ,Upgrade ");
    EXPECT_EQ(h.listValues("connection"),
              (std::vector<std::string>{"keep-alive", "X-Foo", "Upgrade"}));
    EXPECT_TRUE(h.hasToken("Connection", "x-foo"));
    EXPECT_TRUE(h.hasToken("Connection", "UPGRADE"));
    EXPECT_FALSE(h.hasToken("Connection", "close"));
}

TEST(HttpMessage, RemovesHopByHopHeaders) {
    // FR-2.4: Connection и перечисленные в нём, Proxy-Connection, Keep-Alive, TE,
    // Trailer, Upgrade, Proxy-Authorization.
    HttpRequest r;
    r.headers.add("Host", "example.com");
    r.headers.add("Connection", "keep-alive, X-Secret");
    r.headers.add("X-Secret", "1");
    r.headers.add("Proxy-Connection", "keep-alive");
    r.headers.add("Keep-Alive", "timeout=5");
    r.headers.add("TE", "trailers");
    r.headers.add("Trailer", "X-T");
    r.headers.add("Upgrade", "websocket");
    r.headers.add("Proxy-Authorization", "Basic abc");
    r.headers.add("Accept", "*/*");
    r.removeHopByHop();
    EXPECT_EQ(r.headers.size(), 2U);
    EXPECT_TRUE(r.headers.has("Host"));
    EXPECT_TRUE(r.headers.has("Accept"));
}

TEST(HttpMessage, ConnectionCannotStripFramingOrHost) {
    // "Connection: Content-Length" не должен менять границы сообщения у следующего узла.
    HttpRequest r;
    r.headers.add("Host", "example.com");
    r.headers.add("Content-Length", "5");
    r.headers.add("Connection", "Content-Length, Host, Transfer-Encoding");
    r.removeHopByHop();
    EXPECT_TRUE(r.headers.has("Host"));
    EXPECT_TRUE(r.headers.has("Content-Length"));
}

TEST(HttpMessage, AddsViaKeepingExisting) {
    HttpRequest r;
    r.version = HttpVersion::Http10;
    r.addVia();
    EXPECT_EQ(r.headers.get("Via"), "1.0 cacheproxy");
    HttpResponse s;
    s.headers.add("Via", "1.1 upstream");
    s.addVia();
    EXPECT_EQ(s.headers.get("Via"), "1.1 upstream, 1.1 cacheproxy");
}

TEST(HttpMessage, SerializesRequestAndResponseHeads) {
    HttpRequest r;
    r.method = "GET";
    r.target = "/a?b";
    r.headers.add("Host", "h");
    EXPECT_EQ(r.serializeHead(), "GET /a?b HTTP/1.1\r\nHost: h\r\n\r\n");

    HttpResponse s;
    s.version = HttpVersion::Http10;
    s.status = 404;
    s.reason = "Not Found";
    s.headers.add("Content-Length", "0");
    EXPECT_EQ(s.serializeHead(), "HTTP/1.0 404 Not Found\r\nContent-Length: 0\r\n\r\n");
}

TEST(HttpMessage, KeepAliveRules) {
    HttpRequest r;
    EXPECT_TRUE(r.keepAlive());
    r.headers.add("Connection", "close");
    EXPECT_FALSE(r.keepAlive());
    HttpRequest p;
    p.headers.add("Proxy-Connection", "close");
    EXPECT_FALSE(p.keepAlive());
    // Клиенту HTTP/1.0 соединение закрывается после ответа (FR-2.3).
    HttpRequest old;
    old.version = HttpVersion::Http10;
    old.headers.add("Connection", "keep-alive");
    EXPECT_FALSE(old.keepAlive());
}

TEST(HttpMessage, DefaultReasonPhrases) {
    EXPECT_EQ(cacheproxy::defaultReason(200), "OK");
    EXPECT_EQ(cacheproxy::defaultReason(414), "URI Too Long");
    EXPECT_EQ(cacheproxy::defaultReason(431), "Request Header Fields Too Large");
    EXPECT_EQ(cacheproxy::defaultReason(504), "Gateway Timeout");
    EXPECT_EQ(cacheproxy::defaultReason(299), "Unknown");
}
