#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "cacheproxy/url.hpp"

namespace cacheproxy {

// Ошибка в файле правил: "<файл>:<строка>: <причина>" (FR-4.1).
class FilterError : public std::runtime_error {
  public:
    using std::runtime_error::runtime_error;
};

enum class RuleType : uint8_t { Exact, Domain, Prefix, Regex };

std::string_view toString(RuleType type);

struct CompiledRegex;  // обёртка над pcre2_code (url_filter.cpp)

// Одно правило файла filter_rules.
struct FilterRule {
    RuleType type = RuleType::Exact;
    std::string pattern;  // шаблон в нормализованном виде (для regex — как в файле)
    size_t line = 0;  // номер строки в файле — для журнала и страницы блокировки
    std::shared_ptr<const CompiledRegex> regex;  // только для RuleType::Regex

    std::string toString() const;  // "domain ads.example.com"
};

// Неизменяемый набор правил. Методы match* потокобезопасны.
class RuleSet {
  public:
    // Строка: "<тип> <шаблон>" [пробел "# комментарий"]; пустые строки и строки,
    // начинающиеся с '#', пропускаются. Шаблон не содержит пробелов. Шаблоны exact и
    // prefix — URL http(s), нормализуются; domain — имя хоста; regex — выражение PCRE2,
    // компилируется один раз. Ошибка — FilterError с именем файла и номером строки.
    static RuleSet parse(std::string_view text, const std::string& fileName);

    // Правило, которому соответствует нормализованный URL HTTP-запроса (exact, domain,
    // prefix, regex — в этом порядке), или nullopt.
    std::optional<FilterRule> match(const Url& url) const;

    // Для CONNECT: domain сравнивается с host, regex — со строкой host:port;
    // exact и prefix не применяются.
    std::optional<FilterRule> matchConnect(const HostPort& target) const;

    size_t size() const { return rules_.size(); }

  private:
    std::optional<FilterRule> matchDomain(const std::string& host) const;
    std::optional<FilterRule> matchRegex(const std::string& subject) const;

    std::vector<FilterRule> rules_;
    std::unordered_map<std::string, size_t> exact_;    // URL -> индекс в rules_
    std::unordered_map<std::string, size_t> domains_;  // домен -> индекс
    std::vector<size_t> prefixes_;
    std::vector<size_t> regexes_;
};

// Фильтр URL (FR-4.1, FR-4.2): текущий набор правил, который можно атомарно заменить
// (перечитывание по SIGHUP — Релиз 2) без блокировки проверяющих потоков.
class UrlFilter {
  public:
    UrlFilter();

    // Читает и разбирает файл; при ошибке бросает FilterError, текущие правила не меняются.
    void load(const std::string& path);
    void replace(RuleSet rules);

    std::optional<FilterRule> match(const Url& url) const;
    std::optional<FilterRule> matchConnect(const HostPort& target) const;
    size_t size() const;

  private:
    std::shared_ptr<const RuleSet> rules_;  // доступ только через std::atomic_load/store
};

}  // namespace cacheproxy
