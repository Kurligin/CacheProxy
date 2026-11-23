#pragma once

#include <stdexcept>
#include <string>

namespace cacheproxy {

inline constexpr const char* kDefaultConfigPath = "/etc/cacheproxy/proxy.conf";

// Аргументы командной строки (FR-5.1, FR-5.2).
struct CommandLine {
    std::string configPath = kDefaultConfigPath;  // -c PATH
    bool check = false;    // --check: только проверить файлы
    bool help = false;     // --help, -h
    bool version = false;  // --version
};

class UsageError : public std::runtime_error {
  public:
    using std::runtime_error::runtime_error;
};

// Бросает UsageError при неизвестном параметре или отсутствующем значении.
CommandLine parseCommandLine(int argc, char** argv);

// Текст справки для --help.
std::string usageText();

}  // namespace cacheproxy
