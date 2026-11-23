#include "cacheproxy/cache_policy.hpp"

#include <chrono>
#include <gtest/gtest.h>
#include <string>

#include "cacheproxy/cache_control.hpp"
#include "cacheproxy/http_message.hpp"

using namespace std::chrono_literals;
using cacheproxy::CacheControl;
using cacheproxy::CachePolicy;
using cacheproxy::formatHttpDate;
using cacheproxy::HttpRequest;
using cacheproxy::HttpResponse;
using cacheproxy::parseCacheControl;
using cacheproxy::parseHttpDate;
using Clock = std::chrono::system_clock;

namespace {

// 2026-11-23 12:00:00 UTC
const Clock::time_point kNow = Clock::from_time_t(1795435200);

HttpRequest get(const char* url = "http://example.com/a") {
    HttpRequest r;
    r.method = "GET";
    r.target = url;
    r.url = cacheproxy::Url::parse(url);
    r.headers.add("Host", "example.com");
    return r;
}

HttpResponse resp(int status, std::initializer_list<std::pair<const char*, std::string>> h) {
    HttpResponse r;
    r.status = status;
    for (const auto& [name, value] : h) {
        r.headers.add(name, value);
    }
    return r;
}

std::string date(Clock::duration offset) { return formatHttpDate(kNow + offset); }

}  // namespace

// ------------------------------------------------------------------ Cache-Control

TEST(CacheControl, ParsesDirectives) {
    cacheproxy::HttpHeaders h;
    h.add("Cache-Control", "public, Max-Age=60, s-maxage=\"120\"");
    h.add("Cache-Control", "no-cache=\"Set-Cookie\", private, no-store, must-revalidate");
    const CacheControl cc = parseCacheControl(h);
    EXPECT_TRUE(cc.present);
    EXPECT_EQ(cc.maxAge, 60s);
    EXPECT_EQ(cc.sMaxAge, 120s);
    EXPECT_TRUE(cc.noCache);
    EXPECT_TRUE(cc.noStore);
    EXPECT_TRUE(cc.isPrivate);
    EXPECT_TRUE(cc.isPublic);
    EXPECT_TRUE(cc.mustRevalidate);
}

TEST(CacheControl, AbsentAndInvalidValues) {
    cacheproxy::HttpHeaders h;
    EXPECT_FALSE(parseCacheControl(h).present);
    h.add("Cache-Control", "max-age=abc, s-maxage=-5");
    const CacheControl cc = parseCacheControl(h);
    // Неверное значение срока — запись сразу считается устаревшей (RFC 9111, 1.2.2).
    EXPECT_EQ(cc.maxAge, 0s);
    EXPECT_EQ(cc.sMaxAge, 0s);
}

TEST(HttpDate, ParsesAllThreeFormats) {
    const auto expected = Clock::from_time_t(784111777);  // 1994-11-06 08:49:37 UTC
    EXPECT_EQ(parseHttpDate("Sun, 06 Nov 1994 08:49:37 GMT"), expected);
    EXPECT_EQ(parseHttpDate("Sunday, 06-Nov-94 08:49:37 GMT"), expected);
    EXPECT_EQ(parseHttpDate("Sun Nov  6 08:49:37 1994"), expected);
    EXPECT_EQ(formatHttpDate(expected), "Sun, 06 Nov 1994 08:49:37 GMT");
    for (const char* bad :
         {"", "0", "-1", "Sun, 32 Nov 1994 08:49:37 GMT", "Sun, 06 Foo 1994 08:49:37 GMT",
          "Sun, 06 Nov 1994 25:00:00 GMT", "Sun, 06 Nov 1994 08:49:37 UTC", "tomorrow"}) {
        EXPECT_FALSE(parseHttpDate(bad).has_value()) << bad;
    }
}

// ------------------------------------------------------------------ Кешируемость (FR-3.1, 3.2)

TEST(CachePolicy, CacheableStatuses) {
    const CachePolicy p(300s, false);
    for (int s : {200, 203, 204, 300, 301, 404, 410}) {
        EXPECT_TRUE(p.isCacheable(get(), resp(s, {{"Cache-Control", "max-age=60"}}))) << s;
    }
    for (int s : {201, 202, 206, 302, 303, 307, 400, 403, 500, 502, 503}) {
        EXPECT_FALSE(p.isCacheable(get(), resp(s, {{"Cache-Control", "max-age=60"}}))) << s;
    }
}

TEST(CachePolicy, OnlyGetResponsesAreStored) {
    const CachePolicy p(300s, false);
    for (const char* m : {"HEAD", "POST", "PUT", "DELETE", "OPTIONS", "PATCH"}) {
        HttpRequest r = get();
        r.method = m;
        EXPECT_FALSE(p.isCacheable(r, resp(200, {{"Cache-Control", "max-age=60"}}))) << m;
    }
}

TEST(CachePolicy, ResponseDirectivesPreventStoring) {
    const CachePolicy p(300s, false);
    for (const char* cc : {"no-store", "private", "no-cache", "max-age=60, private",
                           "private=\"X\"", "no-cache=\"Set-Cookie\""}) {
        EXPECT_FALSE(p.isCacheable(get(), resp(200, {{"Cache-Control", cc}}))) << cc;
    }
    // Pragma: no-cache учитывается только без Cache-Control.
    EXPECT_FALSE(p.isCacheable(get(), resp(200, {{"Pragma", "no-cache"}})));
    EXPECT_TRUE(
        p.isCacheable(get(), resp(200, {{"Pragma", "no-cache"}, {"Cache-Control", "max-age=60"}})));
    EXPECT_FALSE(p.isCacheable(
        get(), resp(200, {{"Cache-Control", "max-age=60"}, {"Vary", "Accept-Encoding"}})));
}

TEST(CachePolicy, AuthorizationAndRequestNoStore) {
    const CachePolicy p(300s, false);
    HttpRequest auth = get();
    auth.headers.add("Authorization", "Basic eDp5");
    EXPECT_FALSE(p.isCacheable(auth, resp(200, {{"Cache-Control", "max-age=60"}})));
    HttpRequest noStore = get();
    noStore.headers.add("Cache-Control", "no-store");
    EXPECT_FALSE(p.isCacheable(noStore, resp(200, {{"Cache-Control", "max-age=60"}})));
    // Запрос с no-cache не использует запись, но ответ сохранять можно (FR-3.8).
    HttpRequest noCache = get();
    noCache.headers.add("Cache-Control", "no-cache");
    EXPECT_TRUE(p.isCacheable(noCache, resp(200, {{"Cache-Control", "max-age=60"}})));
}

TEST(CachePolicy, SetCookieDependsOnSetting) {
    const auto r = resp(200, {{"Cache-Control", "max-age=60"}, {"Set-Cookie", "a=b"}});
    EXPECT_FALSE(CachePolicy(300s, false).isCacheable(get(), r));
    EXPECT_TRUE(CachePolicy(300s, true).isCacheable(get(), r));
}

TEST(CachePolicy, NotStoredWhenAlreadyStale) {
    const CachePolicy p(300s, false);
    EXPECT_FALSE(p.isCacheable(get(), resp(200, {{"Cache-Control", "max-age=0"}})));
    EXPECT_FALSE(p.isCacheable(get(), resp(200, {{"Cache-Control", "max-age=60"}, {"Age", "60"}})));
}

// ------------------------------------------------------------------ Свежесть (FR-3.3)

TEST(CachePolicy, FreshnessOrder) {
    const CachePolicy p(300s, false);
    // s-maxage важнее max-age, max-age важнее Expires.
    EXPECT_EQ(p.ttl(resp(200, {{"Cache-Control", "max-age=60, s-maxage=90"}}), kNow), 90s);
    EXPECT_EQ(
        p.ttl(
            resp(200, {{"Cache-Control", "max-age=60"}, {"Date", date(0s)}, {"Expires", date(1h)}}),
            kNow),
        60s);
    // Expires − Date.
    EXPECT_EQ(p.ttl(resp(200, {{"Date", date(-10min)}, {"Expires", date(20min)}}), kNow), 30min);
    // Нет Date — используется время получения ответа.
    EXPECT_EQ(p.ttl(resp(200, {{"Expires", date(20min)}}), kNow), 20min);
    // Неверный Expires — уже устарел.
    EXPECT_EQ(p.ttl(resp(200, {{"Expires", "0"}}), kNow), 0s);
}

TEST(CachePolicy, HeuristicFromLastModified) {
    const CachePolicy p(300s, false);
    // 10 % от (Date − Last-Modified).
    EXPECT_EQ(p.ttl(resp(200, {{"Date", date(0s)}, {"Last-Modified", date(-10h)}}), kNow), 1h);
    // Не больше 24 часов.
    EXPECT_EQ(p.ttl(resp(200, {{"Date", date(0s)}, {"Last-Modified", date(-24 * 365h)}}), kNow),
              24h);
    // Эвристика допустима и для 404.
    EXPECT_EQ(p.ttl(resp(404, {{"Date", date(0s)}, {"Last-Modified", date(-10h)}}), kNow), 1h);
}

TEST(CachePolicy, DefaultTtlOnlyForSomeStatuses) {
    const CachePolicy p(300s, false);
    for (int s : {200, 203, 300, 301}) {
        EXPECT_EQ(p.ttl(resp(s, {}), kNow), 300s) << s;
    }
    for (int s : {204, 404, 410}) {
        EXPECT_EQ(p.ttl(resp(s, {}), kNow), 0s) << s;
        EXPECT_FALSE(p.isCacheable(get(), resp(s, {}))) << s;
    }
    EXPECT_TRUE(p.isCacheable(get(), resp(200, {})));
}

TEST(CachePolicy, AgeIsSubtractedAndDefaultTtlIsReloadable) {
    CachePolicy p(300s, false);
    EXPECT_EQ(p.ttl(resp(200, {{"Cache-Control", "max-age=60"}, {"Age", "15"}}), kNow), 45s);
    EXPECT_EQ(p.ttl(resp(200, {{"Cache-Control", "max-age=60"}, {"Age", "junk"}}), kNow), 60s);
    EXPECT_EQ(CachePolicy::initialAge(resp(200, {{"Age", "15"}})), 15s);
    p.setDefaultTtl(10s);
    EXPECT_EQ(p.ttl(resp(200, {}), kNow), 10s);
    p.setDefaultTtl(0s);
    EXPECT_FALSE(p.isCacheable(get(), resp(200, {})));
}

// ------------------------------------------------------------------ Запрос (FR-3.8) и инвалидация
// (FR-3.7)

TEST(CachePolicy, RequestBypassesCache) {
    HttpRequest r = get();
    EXPECT_FALSE(CachePolicy::bypassesCache(r));
    for (const auto& [name, value] :
         {std::pair{"Cache-Control", "no-cache"}, std::pair{"Cache-Control", "no-store"},
          std::pair{"Pragma", "no-cache"}, std::pair{"Cache-Control", "max-age=0, no-cache"}}) {
        HttpRequest x = get();
        x.headers.add(name, value);
        EXPECT_TRUE(CachePolicy::bypassesCache(x)) << name << ": " << value;
    }
}

TEST(CachePolicy, UnsafeMethodsInvalidate) {
    for (const char* m : {"POST", "PUT", "PATCH", "DELETE"}) {
        EXPECT_TRUE(CachePolicy::invalidates(m, 200)) << m;
        EXPECT_TRUE(CachePolicy::invalidates(m, 302)) << m;
        EXPECT_FALSE(CachePolicy::invalidates(m, 404)) << m;
        EXPECT_FALSE(CachePolicy::invalidates(m, 500)) << m;
    }
    EXPECT_FALSE(CachePolicy::invalidates("GET", 200));
    EXPECT_FALSE(CachePolicy::invalidates("HEAD", 200));
}

TEST(CachePolicy, CacheKeySharedByGetAndHead) {
    const auto a = cacheproxy::Url::parse("HTTP://Example.COM:80/a");
    const auto b = cacheproxy::Url::parse("http://example.com/a");
    ASSERT_TRUE(a && b);
    EXPECT_EQ(cacheproxy::cacheKey(*a), cacheproxy::cacheKey(*b));
    EXPECT_EQ(cacheproxy::cacheKey(*a), "http://example.com/a");
}
