#include "cacheproxy/build_info.hpp"

#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>

#include <array>
#include <string>

#include "cacheproxy/version.hpp"

namespace cacheproxy {

std::string pcre2Version() {
    std::array<char, 64> buf{};
    const int n = pcre2_config(PCRE2_CONFIG_VERSION, buf.data());
    if (n <= 0) {
        return "unknown";
    }
    return {buf.data()};
}

std::string versionString() {
    return std::string("cacheproxy ") + kVersion + " (PCRE2 " + pcre2Version() + ")";
}

}  // namespace cacheproxy
