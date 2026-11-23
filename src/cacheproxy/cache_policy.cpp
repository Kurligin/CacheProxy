#include "cacheproxy/cache_policy.hpp"

#include <algorithm>

#include "cacheproxy/cache_control.hpp"

namespace cacheproxy {
namespace {

using std::chrono::seconds;

bool isStorableStatus(int s) {
    return s == 200 || s == 203 || s == 204 || s == 300 || s == 301 || s == 404 || s == 410;
}

bool allowsDefaultTtl(int s) { return s == 200 || s == 203 || s == 300 || s == 301; }

constexpr seconds kMaxHeuristic{24 * 60 * 60};

}  // namespace

std::string cacheKey(const Url& url) { return url.toString(); }

CachePolicy::CachePolicy(seconds defaultTtl, bool cacheSetCookie)
    : defaultTtlSec_(defaultTtl.count()), cacheSetCookie_(cacheSetCookie) {}

void CachePolicy::setDefaultTtl(seconds ttl) { defaultTtlSec_.store(ttl.count()); }

seconds CachePolicy::defaultTtl() const { return seconds(defaultTtlSec_.load()); }

seconds CachePolicy::initialAge(const HttpResponse& response) {
    const auto age = response.headers.get("Age");
    if (!age) {
        return seconds(0);
    }
    return parseDeltaSeconds(*age).value_or(seconds(0));
}

seconds CachePolicy::freshnessLifetime(const HttpResponse& response,
                                       SystemClock::time_point responseTime) const {
    const CacheControl cc = parseCacheControl(response.headers);
    if (cc.sMaxAge) {
        return *cc.sMaxAge;
    }
    if (cc.maxAge) {
        return *cc.maxAge;
    }

    // Date отсутствует или неверен — используется время получения ответа.
    SystemClock::time_point date = responseTime;
    if (const auto d = response.headers.get("Date")) {
        date = parseHttpDate(*d).value_or(responseTime);
    }

    if (const auto expires = response.headers.get("Expires")) {
        const auto e = parseHttpDate(*expires);
        if (!e || *e <= date) {
            return seconds(0);  // неверный Expires означает «уже устарел»
        }
        return std::chrono::duration_cast<seconds>(*e - date);
    }

    if (const auto lm = response.headers.get("Last-Modified")) {
        const auto modified = parseHttpDate(*lm);
        if (modified && *modified < date) {
            const auto age = std::chrono::duration_cast<seconds>(date - *modified);
            return std::min(age / 10, kMaxHeuristic);
        }
    }

    return allowsDefaultTtl(response.status) ? defaultTtl() : seconds(0);
}

seconds CachePolicy::ttl(const HttpResponse& response, SystemClock::time_point responseTime) const {
    const seconds remaining = freshnessLifetime(response, responseTime) - initialAge(response);
    return std::max(remaining, seconds(0));
}

bool CachePolicy::isCacheable(const HttpRequest& request, const HttpResponse& response,
                              SystemClock::time_point responseTime) const {
    if (request.method != "GET" || !isStorableStatus(response.status)) {
        return false;
    }
    if (request.headers.has("Authorization") || parseCacheControl(request.headers).noStore) {
        return false;
    }
    const CacheControl cc = parseCacheControl(response.headers);
    if (cc.noStore || cc.isPrivate || cc.noCache) {
        return false;
    }
    if (!cc.present && response.headers.hasToken("Pragma", "no-cache")) {
        return false;
    }
    if (response.headers.has("Vary")) {
        return false;  // учёт Vary не реализуется (SRS, 1.2)
    }
    if (!cacheSetCookie_ && response.headers.has("Set-Cookie")) {
        return false;
    }
    return ttl(response, responseTime) > seconds(0);
}

bool CachePolicy::bypassesCache(const HttpRequest& request) {
    const CacheControl cc = parseCacheControl(request.headers);
    return cc.noCache || cc.noStore || request.headers.hasToken("Pragma", "no-cache");
}

bool CachePolicy::invalidates(std::string_view method, int status) {
    const bool unsafe =
        method == "POST" || method == "PUT" || method == "PATCH" || method == "DELETE";
    return unsafe && status >= 200 && status < 400;
}

}  // namespace cacheproxy
