#pragma once

#include <chrono>
#include <optional>
#include <string>
#include <string_view>

#include "cacheproxy/http_headers.hpp"

namespace cacheproxy {

// Директивы Cache-Control, которые учитывает прокси (RFC 9111, 5.2).
struct CacheControl {
    bool present = false;  // заголовок Cache-Control есть
    bool noStore = false;
    bool noCache = false;    // в том числе no-cache="поле"
    bool isPrivate = false;  // в том числе private="поле"
    bool isPublic = false;
    bool mustRevalidate = false;
    std::optional<std::chrono::seconds> maxAge;
    std::optional<std::chrono::seconds> sMaxAge;
};

// Разбирает все поля Cache-Control. Имена директив — без учёта регистра; значения могут быть
// в кавычках; неверный срок считается нулевым (запись сразу устаревает).
CacheControl parseCacheControl(const HttpHeaders& headers);

// delta-seconds = 1*DIGIT; слишком большие значения ограничиваются 2^31 (RFC 9111, 1.2.2).
std::optional<std::chrono::seconds> parseDeltaSeconds(std::string_view text);

// HTTP-date (RFC 9110, 5.6.7): IMF-fixdate, а также устаревшие RFC 850 и asctime.
std::optional<std::chrono::system_clock::time_point> parseHttpDate(std::string_view text);

// IMF-fixdate: "Sun, 06 Nov 1994 08:49:37 GMT".
std::string formatHttpDate(std::chrono::system_clock::time_point time);

}  // namespace cacheproxy
