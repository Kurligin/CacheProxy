#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cacheproxy {

// Сравнение строк без учёта регистра ASCII (имена заголовков, токены).
bool iequals(std::string_view a, std::string_view b);

// token = 1*tchar (RFC 9110, 5.6.2) — имена методов и заголовков.
bool isToken(std::string_view s);

// Заголовки HTTP-сообщения: порядок и регистр имён сохраняются как получены,
// поиск — без учёта регистра.
class HttpHeaders {
  public:
    struct Field {
        std::string name;
        std::string value;
    };

    void add(std::string name, std::string value);
    void set(std::string name, std::string value);  // удаляет все одноимённые и добавляет
    size_t remove(std::string_view name);  // возвращает число удалённых

    std::optional<std::string_view> get(std::string_view name) const;  // первое значение
    std::vector<std::string_view> getAll(std::string_view name) const;
    size_t count(std::string_view name) const;
    bool has(std::string_view name) const { return count(name) > 0; }

    // Элементы списков "a, b" из всех одноимённых полей, без пробелов, пустые пропускаются.
    std::vector<std::string> listValues(std::string_view name) const;
    bool hasToken(std::string_view name, std::string_view token) const;

    const std::vector<Field>& fields() const { return fields_; }
    size_t size() const { return fields_.size(); }

  private:
    std::vector<Field> fields_;
};

}  // namespace cacheproxy
