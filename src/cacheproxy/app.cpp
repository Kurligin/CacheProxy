#include "cacheproxy/app.hpp"

#include <sys/resource.h>

#include <exception>
#include <limits>
#include <string>

#include "cacheproxy/build_info.hpp"
#include "cacheproxy/command_line.hpp"
#include "cacheproxy/config.hpp"
#include "cacheproxy/logger.hpp"
#include "cacheproxy/proxy_server.hpp"
#include "cacheproxy/socket.hpp"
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

    // Журналы (FR-6.1 – 6.3). Нет каталога или прав — ошибка установки, код 1, чтобы systemd
    // не перезапускал службу впустую (RestartPreventExitStatus=1).
    try {
        logger().open(config.accessLog, config.errorLog, config.logLevel);
    } catch (const std::exception& e) {
        err << "cacheproxy: " << e.what() << '\n';
        return kExitConfigError;
    }

    ProxyServer::installSignalHandlers();
    try {
        ProxyServer server(config, filter, logger());
        server.bind();
        return server.run();
    } catch (const SocketError& e) {
        // Например, порт занят: сбой окружения, systemd перезапустит службу (код ≠ 0, 1).
        err << "cacheproxy: " << e.what() << '\n';
        logger().log(LogLevel::Error, e.what());
        return kExitFailure;
    } catch (const std::exception& e) {
        err << "cacheproxy: startup failed: " << e.what() << '\n';
        logger().log(LogLevel::Error, std::string("startup failed: ") + e.what());
        return kExitFailure;
    }
}

}  // namespace cacheproxy
