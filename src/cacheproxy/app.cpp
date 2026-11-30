#include "cacheproxy/app.hpp"

#include <sys/resource.h>

#include <limits>
#include <string>

#include "cacheproxy/build_info.hpp"
#include "cacheproxy/command_line.hpp"
#include "cacheproxy/config.hpp"
#include "cacheproxy/url_filter.hpp"

namespace cacheproxy {
namespace {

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

    // Файл правил должен существовать и быть синтаксически верным (FR-4.1, FR-5.1).
    UrlFilter filter;
    try {
        filter.load(config.filterRules);
    } catch (const FilterError& e) {
        err << "cacheproxy: " << e.what() << '\n';
        return kExitConfigError;
    }

    if (cl.check) {
        // systemctl reload выполняет --check перед SIGHUP; вывод попадает в журнал.
        out << "cacheproxy: configuration " << cl.configPath << " is valid (" << filter.size()
            << " filter rules)\n";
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
