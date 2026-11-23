#include "cacheproxy/log_level.hpp"

namespace cacheproxy {

std::optional<LogLevel> parseLogLevel(std::string_view text) {
    if (text == "DEBUG") {
        return LogLevel::Debug;
    }
    if (text == "INFO") {
        return LogLevel::Info;
    }
    if (text == "WARN") {
        return LogLevel::Warn;
    }
    if (text == "ERROR") {
        return LogLevel::Error;
    }
    return std::nullopt;
}

std::string_view toString(LogLevel level) {
    switch (level) {
        case LogLevel::Debug:
            return "DEBUG";
        case LogLevel::Info:
            return "INFO";
        case LogLevel::Warn:
            return "WARN";
        case LogLevel::Error:
            return "ERROR";
    }
    return "UNKNOWN";
}

}  // namespace cacheproxy
