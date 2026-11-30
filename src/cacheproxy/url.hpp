#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace cacheproxy {

// URL запроса в absolute-form (http://host[:port]/path?query), уже нормализованный
// (SRS, раздел 1.3): схема и хост в нижнем регистре, без точки в конце имени хоста,
// незарезервированные символы раскодированы (%41 → A), прочие %XX — в верхнем регистре.
// Нормализованная запись (toString) — ключ кеша (FR-3.4) и строка для правил фильтра (FR-4.1).
struct Url {
    std::string scheme;  // "http" или "https"
    std::string host;    // имя или IPv4-адрес
    uint16_t port = 0;   // фактический порт (80 / 443 по умолчанию)
    std::string path;    // всегда начинается с '/'
    std::string query;   // без '?'
    bool hasQuery = false;

    // nullopt, если строка не является допустимым absolute-form URL со схемой http/https:
    // нет схемы или хоста, userinfo (user@host), IPv6, фрагмент '#', пробелы и управляющие
    // символы, неверный порт.
    static std::optional<Url> parse(std::string_view text);

    uint16_t defaultPort() const { return scheme == "https" ? 443 : 80; }
    std::string toString() const;  // нормализованный абсолютный URL
    std::string originForm() const;  // path[?query] — цель запроса к целевому серверу
};

// Цель запроса CONNECT в authority-form (host:port); порт обязателен.
struct HostPort {
    std::string host;
    uint16_t port = 0;

    std::string toString() const { return host + ":" + std::to_string(port); }
};

// Разбирает и нормализует "host:port" (хост в нижнем регистре, без точки в конце).
std::optional<HostPort> parseAuthority(std::string_view text);

// Нормализует имя хоста: нижний регистр, без одной точки в конце. nullopt, если имя
// пустое или содержит недопустимые символы (допустимы буквы, цифры, '-', '_', '.').
std::optional<std::string> normalizeHost(std::string_view host);

}  // namespace cacheproxy
