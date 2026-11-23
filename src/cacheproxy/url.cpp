#include "cacheproxy/url.hpp"

#include <charconv>

namespace cacheproxy {
namespace {

char toLower(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }

bool isAlpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
bool isDigit(char c) { return c >= '0' && c <= '9'; }

int hexValue(char c) {
    if (isDigit(c)) {
        return c - '0';
    }
    const char l = toLower(c);
    if (l >= 'a' && l <= 'f') {
        return l - 'a' + 10;
    }
    return -1;
}

// RFC 3986, unreserved = ALPHA / DIGIT / "-" / "." / "_" / "~"
bool isUnreserved(char c) {
    return isAlpha(c) || isDigit(c) || c == '-' || c == '.' || c == '_' || c == '~';
}

// Пробелы, управляющие символы и DEL недопустимы в цели запроса.
bool hasForbiddenChars(std::string_view s) {
    for (const char ch : s) {
        const auto c = static_cast<unsigned char>(ch);
        if (c <= 0x20 || c == 0x7F) {
            return true;
        }
    }
    return false;
}

// Раскодирует незарезервированные символы, остальные %XX приводит к верхнему регистру.
// Некорректные последовательности (%G1, % в конце) остаются как есть.
std::string normalizePercent(std::string_view s) {
    constexpr std::string_view kHex = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size()) {
            const int hi = hexValue(s[i + 1]);
            const int lo = hexValue(s[i + 2]);
            if (hi >= 0 && lo >= 0) {
                const auto decoded = static_cast<char>(hi * 16 + lo);
                if (isUnreserved(decoded)) {
                    out.push_back(decoded);
                } else {
                    out.push_back('%');
                    out.push_back(kHex[hi]);
                    out.push_back(kHex[lo]);
                }
                i += 2;
                continue;
            }
        }
        out.push_back(s[i]);
    }
    return out;
}

std::optional<uint16_t> parsePort(std::string_view s) {
    if (s.empty() || s.size() > 5) {
        return std::nullopt;
    }
    unsigned v = 0;
    const char* end = s.data() + s.size();
    const auto [ptr, ec] = std::from_chars(s.data(), end, v);
    if (ec != std::errc{} || ptr != end || v == 0 || v > 65535) {
        return std::nullopt;
    }
    return static_cast<uint16_t>(v);
}

}  // namespace

std::optional<std::string> normalizeHost(std::string_view host) {
    std::string out;
    out.reserve(host.size());
    for (const char c : host) {
        const char l = toLower(c);
        if (!(isAlpha(l) || isDigit(l) || l == '-' || l == '_' || l == '.')) {
            return std::nullopt;
        }
        out.push_back(l);
    }
    if (!out.empty() && out.back() == '.') {
        out.pop_back();
    }
    // Пустое имя, пустые метки ("a..b", ".a") недопустимы.
    if (out.empty() || out.front() == '.' || out.find("..") != std::string::npos) {
        return std::nullopt;
    }
    return out;
}

std::optional<Url> Url::parse(std::string_view text) {
    if (hasForbiddenChars(text)) {
        return std::nullopt;
    }
    const size_t sep = text.find("://");
    if (sep == std::string_view::npos || sep == 0 || !isAlpha(text[0])) {
        return std::nullopt;
    }
    Url u;
    for (const char c : text.substr(0, sep)) {
        u.scheme.push_back(toLower(c));
    }
    if (u.scheme != "http" && u.scheme != "https") {
        return std::nullopt;
    }

    const std::string_view rest = text.substr(sep + 3);
    const size_t authEnd = rest.find_first_of("/?#");
    const std::string_view authority = rest.substr(0, authEnd);
    const std::string_view tail =
        authEnd == std::string_view::npos ? std::string_view{} : rest.substr(authEnd);
    if (authority.find('@') != std::string_view::npos || tail.find('#') != std::string_view::npos) {
        return std::nullopt;  // userinfo и фрагмент в цели запроса не допускаются
    }

    std::string_view hostPart = authority;
    u.port = u.defaultPort();
    if (const size_t colon = authority.rfind(':'); colon != std::string_view::npos) {
        hostPart = authority.substr(0, colon);
        const std::string_view portPart = authority.substr(colon + 1);
        if (!portPart.empty()) {  // "host:" — порт по умолчанию (RFC 3986)
            const auto p = parsePort(portPart);
            if (!p) {
                return std::nullopt;
            }
            u.port = *p;
        }
    }
    auto host = normalizeHost(hostPart);
    if (!host) {
        return std::nullopt;
    }
    u.host = std::move(*host);

    const size_t q = tail.find('?');
    const std::string_view path = tail.substr(0, q);
    u.path = path.empty() ? std::string("/") : normalizePercent(path);
    if (q != std::string_view::npos) {
        u.hasQuery = true;
        u.query = normalizePercent(tail.substr(q + 1));
    }
    return u;
}

std::string Url::toString() const {
    std::string s = scheme + "://" + host;
    if (port != defaultPort()) {
        s += ":" + std::to_string(port);
    }
    s += originForm();
    return s;
}

std::string Url::originForm() const { return hasQuery ? path + "?" + query : path; }

std::optional<HostPort> parseAuthority(std::string_view text) {
    if (hasForbiddenChars(text)) {
        return std::nullopt;
    }
    const size_t colon = text.rfind(':');
    if (colon == std::string_view::npos) {
        return std::nullopt;
    }
    const auto port = parsePort(text.substr(colon + 1));
    auto host = normalizeHost(text.substr(0, colon));
    if (!port || !host) {
        return std::nullopt;
    }
    return HostPort{std::move(*host), *port};
}

}  // namespace cacheproxy
