#include <cstring>
#include <iostream>

#include "cacheproxy/build_info.hpp"

// Этап 0: каркас. Разбор аргументов (-c, --check, --help) и запуск сервера
// появятся на следующих этапах (FR-5.1 – FR-5.3).
int main(int argc, char* argv[]) {
    if (argc == 2 && std::strcmp(argv[1], "--version") == 0) {
        std::cout << cacheproxy::versionString() << '\n';
        return 0;
    }
    std::cerr << "cacheproxy: not implemented yet (skeleton build). Use --version.\n";
    return 2;
}
