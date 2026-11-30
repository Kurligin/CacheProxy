#include "cacheproxy/http_headers.hpp"

#include <algorithm>
#include <utility>

namespace cacheproxy {
namespace {

char lower(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }

bool isTchar(char c) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
        return true;
    }
    constexpr std::string_view kExtra = "!#$%&'*+-.^_`|~";
    return kExtra.find(c) != std::string_view::npos;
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

}  // namespace

bool iequals(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (size_t i = 0; i < a.size(); ++i) {
        if (lower(a[i]) != lower(b[i])) {
            return false;
        }
    }
    return true;
}

bool isToken(std::string_view s) { return !s.empty() && std::all_of(s.begin(), s.end(), isTchar); }

void HttpHeaders::add(std::string name, std::string value) {
    fields_.push_back(Field{std::move(name), std::move(value)});
}

void HttpHeaders::set(std::string name, std::string value) {
    remove(name);
    add(std::move(name), std::move(value));
}

size_t HttpHeaders::remove(std::string_view name) {
    const auto it = std::remove_if(fields_.begin(), fields_.end(),
                                   [name](const Field& f) { return iequals(f.name, name); });
    const auto n = static_cast<size_t>(std::distance(it, fields_.end()));
    fields_.erase(it, fields_.end());
    return n;
}

std::optional<std::string_view> HttpHeaders::get(std::string_view name) const {
    for (const auto& f : fields_) {
        if (iequals(f.name, name)) {
            return std::string_view(f.value);
        }
    }
    return std::nullopt;
}

std::vector<std::string_view> HttpHeaders::getAll(std::string_view name) const {
    std::vector<std::string_view> values;
    for (const auto& f : fields_) {
        if (iequals(f.name, name)) {
            values.emplace_back(f.value);
        }
    }
    return values;
}

size_t HttpHeaders::count(std::string_view name) const {
    return static_cast<size_t>(std::count_if(
        fields_.begin(), fields_.end(), [name](const Field& f) { return iequals(f.name, name); }));
}

std::vector<std::string> HttpHeaders::listValues(std::string_view name) const {
    std::vector<std::string> items;
    for (const std::string_view value : getAll(name)) {
        size_t start = 0;
        while (start <= value.size()) {
            const size_t comma = value.find(',', start);
            const std::string_view item = trimOws(value.substr(start, comma - start));
            if (!item.empty()) {
                items.emplace_back(item);
            }
            if (comma == std::string_view::npos) {
                break;
            }
            start = comma + 1;
        }
    }
    return items;
}

bool HttpHeaders::hasToken(std::string_view name, std::string_view token) const {
    const auto items = listValues(name);
    return std::any_of(items.begin(), items.end(),
                       [token](const std::string& i) { return iequals(i, token); });
}

}  // namespace cacheproxy
