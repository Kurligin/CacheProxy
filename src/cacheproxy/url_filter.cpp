#include "cacheproxy/url_filter.hpp"

#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>

#include <array>
#include <atomic>
#include <utility>

#include "cacheproxy/text_file.hpp"

namespace cacheproxy {

// Скомпилированное выражение PCRE2. pcre2_code после компиляции только читается,
// поэтому один объект безопасно использовать из многих потоков.
struct CompiledRegex {
    pcre2_code* code = nullptr;

    explicit CompiledRegex(pcre2_code* c) : code(c) {}
    ~CompiledRegex() { pcre2_code_free(code); }
    CompiledRegex(const CompiledRegex&) = delete;
    CompiledRegex& operator=(const CompiledRegex&) = delete;
};

namespace {

bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\r'; }

std::string_view trim(std::string_view s) {
    while (!s.empty() && isSpace(s.front())) {
        s.remove_prefix(1);
    }
    while (!s.empty() && isSpace(s.back())) {
        s.remove_suffix(1);
    }
    return s;
}

// Отделяет первый токен (до пробела) от остатка строки.
std::pair<std::string_view, std::string_view> splitToken(std::string_view s) {
    size_t end = 0;
    while (end < s.size() && !isSpace(s[end])) {
        ++end;
    }
    return {s.substr(0, end), trim(s.substr(end))};
}

std::optional<RuleType> parseType(std::string_view s) {
    if (s == "exact") {
        return RuleType::Exact;
    }
    if (s == "domain") {
        return RuleType::Domain;
    }
    if (s == "prefix") {
        return RuleType::Prefix;
    }
    if (s == "regex") {
        return RuleType::Regex;
    }
    return std::nullopt;
}

// Имя домена для правила domain: метки из букв, цифр, '-', '_', метка не начинается
// и не заканчивается дефисом.
std::optional<std::string> parseDomain(std::string_view s) {
    auto host = normalizeHost(s);
    if (!host) {
        return std::nullopt;
    }
    size_t start = 0;
    while (start <= host->size()) {
        const size_t dot = host->find('.', start);
        const std::string_view label = std::string_view(*host).substr(
            start, dot == std::string::npos ? std::string::npos : dot - start);
        if (label.empty() || label.front() == '-' || label.back() == '-') {
            return std::nullopt;
        }
        if (dot == std::string::npos) {
            break;
        }
        start = dot + 1;
    }
    return host;
}

std::shared_ptr<const CompiledRegex> compileRegex(std::string_view pattern, std::string& error) {
    int errorCode = 0;
    PCRE2_SIZE errorOffset = 0;
    pcre2_code* code = pcre2_compile(reinterpret_cast<PCRE2_SPTR>(pattern.data()), pattern.size(),
                                     0, &errorCode, &errorOffset, nullptr);
    if (code == nullptr) {
        std::array<PCRE2_UCHAR, 256> msg{};
        pcre2_get_error_message(errorCode, msg.data(), msg.size());
        error = std::string(reinterpret_cast<const char*>(msg.data())) + " at offset " +
                std::to_string(errorOffset);
        return nullptr;
    }
    // JIT ускоряет сопоставление; если он недоступен, PCRE2 работает интерпретатором.
    (void)pcre2_jit_compile(code, PCRE2_JIT_COMPLETE);
    return std::make_shared<const CompiledRegex>(code);
}

// Данные сопоставления — свои у каждого потока; нужен только факт совпадения,
// поэтому достаточно одной пары смещений для любого выражения.
pcre2_match_data* threadMatchData() {
    struct Holder {
        pcre2_match_data* data = pcre2_match_data_create(1, nullptr);
        Holder() = default;
        ~Holder() { pcre2_match_data_free(data); }
        Holder(const Holder&) = delete;
        Holder& operator=(const Holder&) = delete;
    };
    thread_local Holder holder;
    return holder.data;
}

bool regexMatches(const CompiledRegex& re, const std::string& subject) {
    const int rc = pcre2_match(re.code, reinterpret_cast<PCRE2_SPTR>(subject.data()),
                               subject.size(), 0, 0, threadMatchData(), nullptr);
    return rc >= 0;
}

std::string where(const std::string& fileName, size_t line) {
    return fileName + ":" + std::to_string(line) + ": ";
}

}  // namespace

std::string_view toString(RuleType type) {
    switch (type) {
        case RuleType::Exact:
            return "exact";
        case RuleType::Domain:
            return "domain";
        case RuleType::Prefix:
            return "prefix";
        case RuleType::Regex:
            return "regex";
    }
    return "unknown";
}

std::string FilterRule::toString() const {
    return std::string(cacheproxy::toString(type)) + " " + pattern;
}

RuleSet RuleSet::parse(std::string_view text, const std::string& fileName) {
    RuleSet rs;
    size_t lineNo = 0;
    size_t pos = 0;
    while (pos <= text.size()) {
        const size_t nl = text.find('\n', pos);
        const std::string_view raw =
            text.substr(pos, nl == std::string_view::npos ? std::string_view::npos : nl - pos);
        pos = nl == std::string_view::npos ? text.size() + 1 : nl + 1;
        ++lineNo;

        const std::string_view line = trim(raw);
        if (line.empty() || line.front() == '#') {
            continue;
        }
        const auto [typeText, afterType] = splitToken(line);
        const auto [pattern, rest] = splitToken(afterType);
        const auto type = parseType(typeText);
        if (!type) {
            throw FilterError(where(fileName, lineNo) + "unknown rule type '" +
                              std::string(typeText) +
                              "' (expected exact, domain, prefix or regex)");
        }
        if (pattern.empty()) {
            throw FilterError(where(fileName, lineNo) + "missing pattern after '" +
                              std::string(typeText) + "'");
        }
        if (!rest.empty() && rest.front() != '#') {
            throw FilterError(where(fileName, lineNo) + "unexpected text '" + std::string(rest) +
                              "' after pattern (patterns must not contain spaces)");
        }

        FilterRule rule;
        rule.type = *type;
        rule.line = lineNo;
        const size_t index = rs.rules_.size();
        switch (*type) {
            case RuleType::Exact:
            case RuleType::Prefix: {
                const auto u = Url::parse(pattern);
                if (!u) {
                    throw FilterError(where(fileName, lineNo) + "invalid URL '" +
                                      std::string(pattern) +
                                      "' (expected http://host/path without '#' and spaces)");
                }
                rule.pattern = u->toString();
                if (*type == RuleType::Exact) {
                    rs.exact_.emplace(rule.pattern, index);
                } else {
                    rs.prefixes_.push_back(index);
                }
                break;
            }
            case RuleType::Domain: {
                auto d = parseDomain(pattern);
                if (!d) {
                    throw FilterError(where(fileName, lineNo) + "invalid domain '" +
                                      std::string(pattern) + "'");
                }
                rule.pattern = std::move(*d);
                rs.domains_.emplace(rule.pattern, index);
                break;
            }
            case RuleType::Regex: {
                std::string error;
                rule.regex = compileRegex(pattern, error);
                if (!rule.regex) {
                    throw FilterError(where(fileName, lineNo) + "invalid regex '" +
                                      std::string(pattern) + "': " + error);
                }
                rule.pattern = std::string(pattern);
                rs.regexes_.push_back(index);
                break;
            }
        }
        rs.rules_.push_back(std::move(rule));
    }
    return rs;
}

std::optional<FilterRule> RuleSet::matchDomain(const std::string& host) const {
    if (domains_.empty()) {
        return std::nullopt;
    }
    // host, затем все родительские домены: a.b.c → b.c → c.
    std::string_view h = host;
    while (true) {
        if (const auto it = domains_.find(std::string(h)); it != domains_.end()) {
            return rules_[it->second];
        }
        const size_t dot = h.find('.');
        if (dot == std::string_view::npos) {
            return std::nullopt;
        }
        h.remove_prefix(dot + 1);
    }
}

std::optional<FilterRule> RuleSet::matchRegex(const std::string& subject) const {
    for (const size_t i : regexes_) {
        if (regexMatches(*rules_[i].regex, subject)) {
            return rules_[i];
        }
    }
    return std::nullopt;
}

std::optional<FilterRule> RuleSet::match(const Url& url) const {
    const std::string normalized = url.toString();
    if (const auto it = exact_.find(normalized); it != exact_.end()) {
        return rules_[it->second];
    }
    if (auto r = matchDomain(url.host)) {
        return r;
    }
    for (const size_t i : prefixes_) {
        if (normalized.compare(0, rules_[i].pattern.size(), rules_[i].pattern) == 0) {
            return rules_[i];
        }
    }
    return matchRegex(normalized);
}

std::optional<FilterRule> RuleSet::matchConnect(const HostPort& target) const {
    if (auto r = matchDomain(target.host)) {
        return r;
    }
    return matchRegex(target.toString());
}

UrlFilter::UrlFilter() : rules_(std::make_shared<const RuleSet>()) {}

void UrlFilter::load(const std::string& path) {
    std::string text;
    try {
        text = readTextFile(path);
    } catch (const FileError& e) {
        throw FilterError(e.what());
    }
    replace(RuleSet::parse(text, path));
}

void UrlFilter::replace(RuleSet rules) {
    std::atomic_store(
        &rules_, std::shared_ptr<const RuleSet>(std::make_shared<const RuleSet>(std::move(rules))));
}

std::optional<FilterRule> UrlFilter::match(const Url& url) const {
    return std::atomic_load(&rules_)->match(url);
}

std::optional<FilterRule> UrlFilter::matchConnect(const HostPort& target) const {
    return std::atomic_load(&rules_)->matchConnect(target);
}

size_t UrlFilter::size() const { return std::atomic_load(&rules_)->size(); }

}  // namespace cacheproxy
