#include "cacheproxy/logger.hpp"

#include <sys/stat.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <regex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using cacheproxy::AccessRecord;
using cacheproxy::CacheStatus;
using cacheproxy::Logger;
using cacheproxy::LogLevel;

namespace {

class TempDir {
  public:
    TempDir() {
        std::string tmpl = (fs::temp_directory_path() / "cacheproxy-log-XXXXXX").string();
        if (mkdtemp(tmpl.data()) == nullptr) {
            throw std::runtime_error("mkdtemp failed");
        }
        path_ = tmpl;
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path_, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    fs::path operator/(const char* name) const { return path_ / name; }

  private:
    fs::path path_;
};

std::vector<std::string> lines(const fs::path& p) {
    std::ifstream in(p);
    std::vector<std::string> out;
    for (std::string l; std::getline(in, l);) {
        out.push_back(l);
    }
    return out;
}

AccessRecord record() {
    AccessRecord r;
    r.time = std::chrono::system_clock::from_time_t(1795435200);
    r.clientIp = "10.0.1.20";
    r.requestLine = "GET http://example.com/a HTTP/1.1";
    r.status = 200;
    r.bytesSent = 10240;
    r.bytesReceived = 87;
    r.cacheStatus = CacheStatus::Miss;
    r.durationMs = 12;
    return r;
}

}  // namespace

TEST(Logger, AccessLineIsCommonLogFormatWithExtras) {
    // FR-6.1: время, IP, запрос, код, объём, статус, время обработки (мс).
    const std::string line = Logger::formatAccess(record());
    const std::regex clf(R"(^10\.0\.1\.20 - - \[\d{2}/Nov/2026:\d{2}:\d{2}:\d{2} [+-]\d{4}\] )"
                         R"("GET http://example\.com/a HTTP/1\.1" 200 10240 MISS 12 87$)");
    EXPECT_TRUE(std::regex_match(line, clf)) << line;
}

TEST(Logger, UnparsedRequestAndEscaping) {
    AccessRecord r = record();
    r.requestLine = "";
    r.status = 400;
    r.cacheStatus = CacheStatus::Error;
    EXPECT_NE(Logger::formatAccess(r).find("\"-\" 400"), std::string::npos);
    // Кавычки и управляющие символы экранируются: запись нельзя подделать.
    r.requestLine = "GET /\"x\nFAKE";
    const std::string line = Logger::formatAccess(r);
    EXPECT_EQ(line.find('\n'), std::string::npos);
    EXPECT_NE(line.find(R"(GET /\x22x\x0aFAKE)"), std::string::npos) << line;
}

TEST(Logger, CacheStatusNames) {
    for (const auto& [s, name] :
         {std::pair{CacheStatus::Hit, "HIT"}, std::pair{CacheStatus::Miss, "MISS"},
          std::pair{CacheStatus::Blocked, "BLOCKED"}, std::pair{CacheStatus::Tunnel, "TUNNEL"},
          std::pair{CacheStatus::Admin, "ADMIN"}, std::pair{CacheStatus::Error, "ERROR"}}) {
        EXPECT_EQ(cacheproxy::toString(s), name);
    }
}

TEST(Logger, WritesFilesFiltersLevelAndSetsMode) {
    TempDir dir;
    Logger log;
    log.open((dir / "access.log").string(), (dir / "error.log").string(), LogLevel::Info);
    log.log(LogLevel::Debug, "hidden");
    log.log(LogLevel::Info, "started");
    log.log(LogLevel::Error, "bad thing\nsecond line");
    log.access(record());

    const auto err = lines(dir / "error.log");
    ASSERT_EQ(err.size(), 2U);
    EXPECT_NE(err[0].find("[INFO] started"), std::string::npos) << err[0];
    EXPECT_NE(err[1].find("[ERROR] bad thing\\x0asecond line"), std::string::npos) << err[1];
    EXPECT_EQ(lines(dir / "access.log").size(), 1U);

    struct stat st {};
    ASSERT_EQ(stat((dir / "access.log").c_str(), &st), 0);
    // Журналы содержат IP и URL (риск R-8): права не шире 0640.
    EXPECT_EQ(st.st_mode & 0777 & ~0640U, 0U) << std::oct << st.st_mode;

    log.setLevel(LogLevel::Warn);
    log.log(LogLevel::Info, "now hidden");
    EXPECT_EQ(lines(dir / "error.log").size(), 2U);
}

TEST(Logger, AppendsToExistingFile) {
    TempDir dir;
    std::ofstream(dir / "error.log") << "old line\n";
    Logger log;
    log.open((dir / "access.log").string(), (dir / "error.log").string(), LogLevel::Info);
    log.log(LogLevel::Warn, "new");
    const auto err = lines(dir / "error.log");
    ASSERT_EQ(err.size(), 2U);
    EXPECT_EQ(err[0], "old line");
}

TEST(Logger, ReopenAfterRotation) {
    // FR-6.3: по SIGUSR1 файлы закрываются и открываются заново (logrotate).
    TempDir dir;
    Logger log;
    log.open((dir / "access.log").string(), (dir / "error.log").string(), LogLevel::Info);
    log.access(record());
    fs::rename(dir / "access.log", dir / "access.log.1");
    log.access(record());  // ещё в старый файл
    log.reopen();
    log.access(record());
    EXPECT_EQ(lines(dir / "access.log.1").size(), 2U);
    EXPECT_EQ(lines(dir / "access.log").size(), 1U);
}

TEST(Logger, OpenFailureThrows) {
    Logger log;
    EXPECT_THROW(log.open("/nonexistent-dir/a.log", "/nonexistent-dir/e.log", LogLevel::Info),
                 std::runtime_error);
}

TEST(Logger, ConcurrentWritesKeepLinesWhole) {
    TempDir dir;
    Logger log;
    log.open((dir / "access.log").string(), (dir / "error.log").string(), LogLevel::Info);
    std::vector<std::thread> threads;
    threads.reserve(8);
    for (int t = 0; t < 8; ++t) {
        threads.emplace_back([&log] {
            for (int i = 0; i < 200; ++i) {
                log.access(record());
            }
        });
    }
    for (auto& th : threads) {
        th.join();
    }
    const auto all = lines(dir / "access.log");
    ASSERT_EQ(all.size(), 1600U);
    for (const auto& l : all) {
        ASSERT_EQ(l, all[0]);
    }
}
