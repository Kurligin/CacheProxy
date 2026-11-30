#include "cacheproxy/command_line.hpp"

#include <string_view>

namespace cacheproxy {

CommandLine parseCommandLine(int argc, char** argv) {
    CommandLine cl;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "-c") {
            if (i + 1 >= argc) {
                throw UsageError("option -c requires a path to the configuration file");
            }
            cl.configPath = argv[++i];
            if (cl.configPath.empty()) {
                throw UsageError("option -c requires a non-empty path");
            }
        } else if (arg == "--check") {
            cl.check = true;
        } else if (arg == "--help" || arg == "-h") {
            cl.help = true;
        } else if (arg == "--version") {
            cl.version = true;
        } else {
            throw UsageError("unknown argument '" + std::string(arg) + "'");
        }
    }
    return cl;
}

std::string usageText() {
    return std::string(
               "Usage: cacheproxy [-c PATH] [--check]\n"
               "       cacheproxy --help | --version\n"
               "\n"
               "HTTP caching forward proxy. Runs in the foreground (as a systemd service).\n"
               "\n"
               "Options:\n"
               "  -c PATH     configuration file (default: ") +
           kDefaultConfigPath +
           ")\n"
           "  --check     validate the configuration and rules files, then exit:\n"
           "              0 if they are valid, 1 otherwise\n"
           "  -h, --help  show this help and exit\n"
           "  --version   show version and exit\n"
           "\n"
           "Exit codes: 0 normal stop (SIGTERM/SIGINT), 1 configuration error, other - failure.\n";
}

}  // namespace cacheproxy
