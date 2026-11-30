#pragma once

#include <string>

namespace cacheproxy {

// Строка вида "cacheproxy 1.0.0 (PCRE2 10.42)" для --version и журнала запуска.
std::string versionString();

// Версия библиотеки PCRE2, с которой собран прокси.
std::string pcre2Version();

}  // namespace cacheproxy
