#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

namespace cacheproxy {

// Уровни журнала ошибок (FR-6.2), в порядке возрастания важности.
enum class LogLevel : uint8_t { Debug, Info, Warn, Error };

// "DEBUG" | "INFO" | "WARN" | "ERROR" (регистр важен, как в образце proxy.conf).
std::optional<LogLevel> parseLogLevel(std::string_view text);
std::string_view toString(LogLevel level);

}  // namespace cacheproxy
