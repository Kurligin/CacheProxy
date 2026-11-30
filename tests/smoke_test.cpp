#include <gtest/gtest.h>
#include <string>
#include <thread>

#include "cacheproxy/build_info.hpp"
#include "cacheproxy/version.hpp"

// Дымовые тесты каркаса: проверяют, что ядро собирается и линкуется
// со всеми зависимостями (PCRE2, pthreads), а тесты запускаются.

TEST(Smoke, VersionStringContainsProjectVersion) {
    const std::string v = cacheproxy::versionString();
    EXPECT_EQ(v.rfind("cacheproxy ", 0), 0U) << v;
    EXPECT_NE(v.find(cacheproxy::kVersion), std::string::npos) << v;
}

TEST(Smoke, Pcre2IsLinked) {
    const std::string v = cacheproxy::pcre2Version();
    ASSERT_FALSE(v.empty());
    EXPECT_NE(v, "unknown");
    EXPECT_EQ(v.substr(0, 3), "10.") << v;  // PCRE2 версии 10.x
}

TEST(Smoke, ThreadsWork) {
    int value = 0;
    std::thread t([&value] { value = 42; });
    t.join();
    EXPECT_EQ(value, 42);
}
