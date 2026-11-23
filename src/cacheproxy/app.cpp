#include "cacheproxy/app.hpp"

#include <sys/resource.h>

#include <cerrno>
#include <fstream>
#include <limits>
#include <optional>
#include <string>
#include <system_error>

#include "cacheproxy/build_info.hpp"
#include "cacheproxy/command_line.hpp"
#include "cacheproxy/config.hpp"

namespace cacheproxy {
namespace {

// Файл правил должен существовать и читаться (FR-5.1). Синтаксис правил проверяет
// UrlFilter (FR-4.1) — добавится вместе с фильтром.
std::optional<std::string> checkRulesFile(const std::string& path) {
    std::ifstream in(path);
    if (!in) {
        const int e = errno;
        return path + ": cannot open filter rules file (filter_rules): " +
               std::generic_category().message(e);
    }
    return std::nullopt;
}

uint64_t softOpenFilesLimit() {
    rlimit rl{};
    if (getrlimit(RLIMIT_NOFILE, &rl) != 0 || rl.rlim_cur == RLIM_INFINITY) {
        return std::numeric_limits<uint64_t>::max();
    }
    return static_cast<uint64_t>(rl.rlim_cur);
}

}  // namespace

int runApp(int argc, char** argv, std::ostream& out, std::ostream& err) {
    CommandLine cl;
    try {
        cl = parseCommandLine(argc, argv);
    } catch (const UsageError& e) {
        err << "cacheproxy: " << e.what() << "\nTry 'cacheproxy --help'.\n";
        return kExitConfigError;
    }
    if (cl.help) {
        out << usageText();
        return kExitOk;
    }
    if (cl.version) {
        out << versionString() << '\n';
        return kExitOk;
    }

    Config config;
    try {
        config = Config::loadFromFile(cl.configPath);
    } catch (const ConfigError& e) {
        err << "cacheproxy: " << e.what() << '\n';
        return kExitConfigError;
    }
    if (const auto rulesError = checkRulesFile(config.filterRules)) {
        err << "cacheproxy: " << *rulesError << '\n';
        return kExitConfigError;
    }
    if (cl.check) {
        // systemctl reload выполняет --check перед SIGHUP; вывод попадает в журнал.
        out << "cacheproxy: configuration " << cl.configPath << " is valid\n";
        return kExitOk;
    }

    // Лимит дескрипторов проверяется только при запуске службы (FR-5.2).
    if (const auto limitError = checkOpenFilesLimit(config, softOpenFilesLimit())) {
        err << "cacheproxy: " << *limitError << '\n';
        return kExitConfigError;
    }

    err << "cacheproxy: serving is not implemented yet (configuration loaded)\n";
    return kExitFailure;
}

}  // namespace cacheproxy
