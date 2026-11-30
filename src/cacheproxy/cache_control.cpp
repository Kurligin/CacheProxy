#include "cacheproxy/cache_control.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <ctime>

namespace cacheproxy {
namespace {

using Clock = std::chrono::system_clock;

constexpr int64_t kMaxDelta = int64_t{1} << 31;

constexpr std::array<std::string_view, 12> kMonths = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                                      "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
constexpr std::array<std::string_view, 7> kDays = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};

std::string lowerAscii(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return out;
}

std::string_view trimOws(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) {
        s.remove_suffix(1);
    }
    return s;
}

// n десятичных цифр начиная с pos; ' ' в начале допускается, если leadingSpace.
std::optional<int> digits(std::string_view s, size_t pos, size_t n, bool leadingSpace = false) {
    if (pos + n > s.size()) {
        return std::nullopt;
    }
    int v = 0;
    for (size_t i = 0; i < n; ++i) {
        const char c = s[pos + i];
        if (c == ' ' && leadingSpace && i == 0 && n > 1) {
            continue;
        }
        if (c < '0' || c > '9') {
            return std::nullopt;
        }
        v = v * 10 + (c - '0');
    }
    return v;
}

std::optional<int> month(std::string_view s) {
    for (size_t i = 0; i < kMonths.size(); ++i) {
        if (s == kMonths[i]) {
            return static_cast<int>(i);
        }
    }
    return std::nullopt;
}

// "HH:MM:SS" начиная с pos.
bool parseTime(std::string_view s, size_t pos, std::tm& tm) {
    const auto h = digits(s, pos, 2);
    const auto m = digits(s, pos + 3, 2);
    const auto sec = digits(s, pos + 6, 2);
    if (!h || !m || !sec || s[pos + 2] != ':' || s[pos + 5] != ':') {
        return false;
    }
    tm.tm_hour = *h;
    tm.tm_min = *m;
    tm.tm_sec = *sec;
    return true;
}

std::optional<Clock::time_point> toTimePoint(std::tm tm) {
    if (tm.tm_hour > 23 || tm.tm_min > 59 || tm.tm_sec > 60 || tm.tm_mday < 1 || tm.tm_mday > 31) {
        return std::nullopt;
    }
    const int day = tm.tm_mday;
    const int mon = tm.tm_mon;
    const time_t t = timegm(&tm);
    // timegm нормализует 31 ноября в 1 декабря — такие даты отклоняем.
    if (t == static_cast<time_t>(-1) || tm.tm_mday != day || tm.tm_mon != mon) {
        return std::nullopt;
    }
    return Clock::from_time_t(t);
}

}  // namespace

std::optional<std::chrono::seconds> parseDeltaSeconds(std::string_view text) {
    if (text.empty()) {
        return std::nullopt;
    }
    int64_t v = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') {
            return std::nullopt;
        }
        v = v * 10 + (c - '0');
        if (v > kMaxDelta) {
            v = kMaxDelta;
            break;
        }
    }
    return std::chrono::seconds(v);
}

CacheControl parseCacheControl(const HttpHeaders& headers) {
    CacheControl cc;
    const auto items = headers.listValues("Cache-Control");
    cc.present = headers.has("Cache-Control");
    for (const auto& item : items) {
        const size_t eq = item.find('=');
        const std::string name = lowerAscii(trimOws(std::string_view(item).substr(0, eq)));
        std::string_view value;
        if (eq != std::string::npos) {
            value = trimOws(std::string_view(item).substr(eq + 1));
            if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
                value = value.substr(1, value.size() - 2);
            }
        }
        const auto delta = [&value] {
            return parseDeltaSeconds(value).value_or(std::chrono::seconds(0));
        };
        if (name == "no-store") {
            cc.noStore = true;
        } else if (name == "no-cache") {
            cc.noCache = true;
        } else if (name == "private") {
            cc.isPrivate = true;
        } else if (name == "public") {
            cc.isPublic = true;
        } else if (name == "must-revalidate") {
            cc.mustRevalidate = true;
        } else if (name == "max-age" && !cc.maxAge) {
            cc.maxAge = delta();
        } else if (name == "s-maxage" && !cc.sMaxAge) {
            cc.sMaxAge = delta();
        }
    }
    return cc;
}

std::optional<Clock::time_point> parseHttpDate(std::string_view s) {
    std::tm tm{};
    if (s.size() == 29 && s[3] == ',' && s[4] == ' ' && s[7] == ' ' && s[11] == ' ' &&
        s[16] == ' ' && s[25] == ' ' && s.substr(26) == "GMT") {
        // IMF-fixdate: "Sun, 06 Nov 1994 08:49:37 GMT"
        const auto day = digits(s, 5, 2);
        const auto mon = month(s.substr(8, 3));
        const auto year = digits(s, 12, 4);
        if (!day || !mon || !year || !parseTime(s, 17, tm)) {
            return std::nullopt;
        }
        tm.tm_mday = *day;
        tm.tm_mon = *mon;
        tm.tm_year = *year - 1900;
        return toTimePoint(tm);
    }
    if (const size_t comma = s.find(", "); comma != std::string_view::npos && comma > 3) {
        // RFC 850: "Sunday, 06-Nov-94 08:49:37 GMT"
        const std::string_view rest = s.substr(comma + 2);
        if (rest.size() != 22 || rest[2] != '-' || rest[6] != '-' || rest[9] != ' ' ||
            rest[18] != ' ' || rest.substr(19) != "GMT") {
            return std::nullopt;
        }
        const auto day = digits(rest, 0, 2);
        const auto mon = month(rest.substr(3, 3));
        const auto yy = digits(rest, 7, 2);
        if (!day || !mon || !yy || !parseTime(rest, 10, tm)) {
            return std::nullopt;
        }
        tm.tm_mday = *day;
        tm.tm_mon = *mon;
        tm.tm_year = *yy < 70 ? *yy + 100 : *yy;  // двузначный год: 70..99 → 19xx
        return toTimePoint(tm);
    }
    if (s.size() == 24 && s[3] == ' ' && s[7] == ' ' && s[10] == ' ' && s[19] == ' ') {
        // asctime: "Sun Nov  6 08:49:37 1994"
        const auto mon = month(s.substr(4, 3));
        const auto day = digits(s, 8, 2, true);
        const auto year = digits(s, 20, 4);
        if (!mon || !day || !year || !parseTime(s, 11, tm)) {
            return std::nullopt;
        }
        tm.tm_mday = *day;
        tm.tm_mon = *mon;
        tm.tm_year = *year - 1900;
        return toTimePoint(tm);
    }
    return std::nullopt;
}

std::string formatHttpDate(Clock::time_point time) {
    const time_t t = Clock::to_time_t(time);
    std::tm tm{};
    gmtime_r(&t, &tm);
    std::array<char, 32> buf{};
    const int n = std::snprintf(buf.data(), buf.size(), "%s, %02d %s %04d %02d:%02d:%02d GMT",
                                kDays.at(static_cast<size_t>(tm.tm_wday)).data(), tm.tm_mday,
                                kMonths.at(static_cast<size_t>(tm.tm_mon)).data(),
                                tm.tm_year + 1900, tm.tm_hour, tm.tm_min, tm.tm_sec);
    return {buf.data(), n > 0 ? static_cast<size_t>(n) : 0};
}

}  // namespace cacheproxy
