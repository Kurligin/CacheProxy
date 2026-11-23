#include "cacheproxy/url.hpp"

#include <gtest/gtest.h>
#include <string>

using cacheproxy::HostPort;
using cacheproxy::parseAuthority;
using cacheproxy::Url;

namespace {

std::string norm(const char* text) {
    const auto u = Url::parse(text);
    return u ? u->toString() : std::string("<invalid>");
}

}  // namespace

TEST(Url, ParsesComponents) {
    const auto u = Url::parse("http://example.com:8080/a/b?x=1&y=2");
    ASSERT_TRUE(u.has_value());
    EXPECT_EQ(u->scheme, "http");
    EXPECT_EQ(u->host, "example.com");
    EXPECT_EQ(u->port, 8080);
    EXPECT_EQ(u->path, "/a/b");
    EXPECT_EQ(u->query, "x=1&y=2");
    EXPECT_TRUE(u->hasQuery);
    EXPECT_EQ(u->originForm(), "/a/b?x=1&y=2");
    EXPECT_EQ(u->toString(), "http://example.com:8080/a/b?x=1&y=2");
}

TEST(Url, DefaultPortsAndEmptyPath) {
    const auto u = Url::parse("http://example.com");
    ASSERT_TRUE(u.has_value());
    EXPECT_EQ(u->port, 80);
    EXPECT_EQ(u->path, "/");
    EXPECT_FALSE(u->hasQuery);
    EXPECT_EQ(u->originForm(), "/");
    const auto s = Url::parse("https://example.com/");
    ASSERT_TRUE(s.has_value());
    EXPECT_EQ(s->port, 443);
}

TEST(Url, NormalizesSchemeHostPortAndTrailingDot) {
    // Нормализованный URL (SRS, раздел 1.3) и варианты записи из сценария П-7.
    EXPECT_EQ(norm("HTTP://Example.COM/Path"), "http://example.com/Path");
    EXPECT_EQ(norm("http://example.com:80/x"), "http://example.com/x");
    EXPECT_EQ(norm("https://example.com:443/x"), "https://example.com/x");
    EXPECT_EQ(norm("http://example.com:443/x"), "http://example.com:443/x");
    EXPECT_EQ(norm("http://example.com./x"), "http://example.com/x");
    EXPECT_EQ(norm("http://example.com:/x"), "http://example.com/x");
    EXPECT_EQ(norm("http://EXAMPLE.com.:80"), "http://example.com/");
}

TEST(Url, DecodesUnreservedPercentEncoding) {
    EXPECT_EQ(norm("http://h/%41%62%2D%2E%5F%7E%30"), "http://h/Ab-._~0");
    // Зарезервированные и прочие символы остаются закодированными, hex — в верхнем регистре.
    EXPECT_EQ(norm("http://h/a%2fb%20c?q=%3d%26"), "http://h/a%2Fb%20c?q=%3D%26");
    // Некорректная последовательность остаётся как есть.
    EXPECT_EQ(norm("http://h/100%"), "http://h/100%");
    EXPECT_EQ(norm("http://h/%G1"), "http://h/%G1");
}

TEST(Url, KeepsEmptyQuery) {
    EXPECT_EQ(norm("http://h/p?"), "http://h/p?");
    EXPECT_EQ(norm("http://h?q"), "http://h/?q");
}

TEST(Url, RejectsInvalidTargets) {
    for (const char* bad :
         {"", "/path", "example.com/x", "http://", "http:///x", "http://:80/x", "ftp://h/x",
          "http://user@h/x", "http://[::1]/x", "http://h:0/x", "http://h:65536/x", "http://h:8a/x",
          "http://h/x#frag", "http://h/a b", "http://h/a\tb", "http://ex ample.com/",
          "http://h%41/", "http://./", "1http://h/"}) {
        EXPECT_FALSE(Url::parse(bad).has_value()) << '"' << bad << '"';
    }
}

TEST(Url, IpLiteralHost) {
    const auto u = Url::parse("http://10.0.1.20:8000/");
    ASSERT_TRUE(u.has_value());
    EXPECT_EQ(u->host, "10.0.1.20");
    EXPECT_EQ(u->port, 8000);
}

TEST(Authority, ParsesHostAndRequiredPort) {
    const auto hp = parseAuthority("Example.COM.:443");
    ASSERT_TRUE(hp.has_value());
    EXPECT_EQ(hp->host, "example.com");
    EXPECT_EQ(hp->port, 443);
    EXPECT_EQ(hp->toString(), "example.com:443");
}

TEST(Authority, RejectsInvalid) {
    for (const char* bad : {"", "example.com", "example.com:", ":443", "example.com:0",
                            "example.com:70000", "[::1]:443", "a b:443", "u@h:443", "h:443/x"}) {
        EXPECT_FALSE(parseAuthority(bad).has_value()) << '"' << bad << '"';
    }
}
