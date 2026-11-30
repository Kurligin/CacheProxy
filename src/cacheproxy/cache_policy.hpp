#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>

#include "cacheproxy/http_message.hpp"
#include "cacheproxy/url.hpp"

namespace cacheproxy {

// Ключ кеша — нормализованный абсолютный URL; GET и HEAD используют один ключ (FR-3.4).
std::string cacheKey(const Url& url);

// Правила кешируемости и срока свежести (FR-3.1 – FR-3.3, FR-3.7, FR-3.8).
// Методы потокобезопасны; default_ttl_sec можно менять на ходу (перечитывание — Релиз 2).
class CachePolicy {
  public:
    using SystemClock = std::chrono::system_clock;

    CachePolicy(std::chrono::seconds defaultTtl, bool cacheSetCookie);

    void setDefaultTtl(std::chrono::seconds ttl);
    std::chrono::seconds defaultTtl() const;

    // Можно ли сохранить ответ на запрос: GET, статус 200/203/204/300/301/404/410, нет
    // no-store / private / no-cache (и Pragma: no-cache без Cache-Control), нет Authorization
    // в запросе и no-store в нём, нет Set-Cookie (если cache_set_cookie = false), нет Vary,
    // и оставшийся срок свежести больше нуля.
    bool isCacheable(const HttpRequest& request, const HttpResponse& response,
                     SystemClock::time_point responseTime = SystemClock::now()) const;

    // Срок свежести (FR-3.3): s-maxage → max-age → Expires − Date → 10 % от
    // (Date − Last-Modified), не больше 24 ч → default_ttl_sec (только 200, 203, 300, 301).
    std::chrono::seconds freshnessLifetime(const HttpResponse& response,
                                           SystemClock::time_point responseTime) const;

    // Оставшийся срок: freshnessLifetime − Age, не меньше нуля.
    std::chrono::seconds ttl(const HttpResponse& response,
                             SystemClock::time_point responseTime) const;

    // Значение заголовка Age ответа (неверное или отсутствующее — 0).
    static std::chrono::seconds initialAge(const HttpResponse& response);

    // Запрос не должен обслуживаться из кеша: Cache-Control no-cache / no-store или
    // Pragma: no-cache (FR-3.8).
    static bool bypassesCache(const HttpRequest& request);

    // После ответа 2xx / 3xx на POST, PUT, PATCH, DELETE запись для URL удаляется (FR-3.7).
    static bool invalidates(std::string_view method, int status);

  private:
    std::atomic<int64_t> defaultTtlSec_;
    const bool cacheSetCookie_;
};

}  // namespace cacheproxy
