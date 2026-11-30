#include "cacheproxy/config.hpp"

#include <chrono>
#include <gtest/gtest.h>
#include <string>

using cacheproxy::Config;
using cacheproxy::ConfigError;
using cacheproxy::LogLevel;
using namespace std::chrono_literals;

namespace {

// Разбирает текст и возвращает сообщение об ошибке (пустое, если ошибки нет).
std::string parseError(const std::string& text) {
    try {
        (void)Config::parse(text, "proxy.conf");
    } catch (const ConfigError& e) {
        return e.what();
    }
    return {};
}

bool contains(const std::string& haystack, const std::string& needle) {
    return haystack.find(needle) != std::string::npos;
}

}  // namespace

TEST(Config, DefaultsMatchSrs) {
    const Config c;  // значения по умолчанию — SRS, раздел 3.9
    EXPECT_EQ(c.listenAddress, "0.0.0.0");
    EXPECT_EQ(c.listenPort, 8080);
    EXPECT_EQ(c.clientAllow,
              (std::vector<std::string>{"10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16"}));
    EXPECT_EQ(c.adminAllow, (std::vector<std::string>{"127.0.0.1/32"}));
    EXPECT_TRUE(c.blockPrivateDest);
    EXPECT_EQ(c.workerThreads, 1280U);
    EXPECT_EQ(c.acceptQueue, 256U);
    EXPECT_EQ(c.connectTimeoutMs, 5000ms);
    EXPECT_EQ(c.ioTimeoutMs, 15000ms);
    EXPECT_EQ(c.keepaliveTimeoutMs, 5000ms);
    EXPECT_EQ(c.tunnelIdleTimeoutSec, 60s);
    EXPECT_EQ(c.connectPorts, (std::vector<uint16_t>{443}));
    EXPECT_EQ(c.shutdownTimeoutSec, 10s);
    EXPECT_EQ(c.cacheMaxBytes, 512ULL * 1024 * 1024);
    EXPECT_EQ(c.maxObjectBytes, 10ULL * 1024 * 1024);
    EXPECT_EQ(c.defaultTtlSec, 300s);
    EXPECT_FALSE(c.cacheSetCookie);
    EXPECT_EQ(c.filterRules, "/etc/cacheproxy/blacklist.txt");
    EXPECT_EQ(c.accessLog, "/var/log/cacheproxy/access.log");
    EXPECT_EQ(c.errorLog, "/var/log/cacheproxy/error.log");
    EXPECT_EQ(c.logLevel, LogLevel::Info);
    EXPECT_NO_THROW(c.validate());
}

TEST(Config, EmptyFileGivesDefaults) {
    const Config c = Config::parse("", "proxy.conf");
    EXPECT_EQ(c.listenPort, 8080);
    EXPECT_EQ(c.workerThreads, 1280U);
}

TEST(Config, ParsesAllKeysWithCommentsAndSpacing) {
    const Config c = Config::parse(R"(# пример
listen_address          = 10.0.1.5
listen_port=3128
client_allow            = 10.0.1.0/24 ,10.0.2.0/24
admin_allow             =
block_private_dest      = false
worker_threads          = 384
accept_queue            = 0
connect_timeout_ms      = 100
io_timeout_ms           = 300000
keepalive_timeout_ms    = 0
tunnel_idle_timeout_sec = 600
connect_ports           = 443, 8443
shutdown_timeout_sec    = 25

cache_max_bytes  = 16777216        # 16 МБ
max_object_bytes = 1024
default_ttl_sec  = 0
cache_set_cookie = true
	filter_rules = /tmp/rules.txt
access_log   = /tmp/a.log
error_log    = /tmp/e.log
log_level    = DEBUG
)",
                                   "proxy.conf");
    EXPECT_EQ(c.listenAddress, "10.0.1.5");
    EXPECT_EQ(c.listenPort, 3128);
    EXPECT_EQ(c.clientAllow, (std::vector<std::string>{"10.0.1.0/24", "10.0.2.0/24"}));
    EXPECT_TRUE(c.adminAllow.empty());
    EXPECT_FALSE(c.blockPrivateDest);
    EXPECT_EQ(c.workerThreads, 384U);
    EXPECT_EQ(c.acceptQueue, 0U);
    EXPECT_EQ(c.connectTimeoutMs, 100ms);
    EXPECT_EQ(c.ioTimeoutMs, 300000ms);
    EXPECT_EQ(c.keepaliveTimeoutMs, 0ms);
    EXPECT_EQ(c.tunnelIdleTimeoutSec, 600s);
    EXPECT_EQ(c.connectPorts, (std::vector<uint16_t>{443, 8443}));
    EXPECT_EQ(c.shutdownTimeoutSec, 25s);
    EXPECT_EQ(c.cacheMaxBytes, 16777216ULL);
    EXPECT_EQ(c.maxObjectBytes, 1024ULL);
    EXPECT_EQ(c.defaultTtlSec, 0s);
    EXPECT_TRUE(c.cacheSetCookie);
    EXPECT_EQ(c.filterRules, "/tmp/rules.txt");
    EXPECT_EQ(c.accessLog, "/tmp/a.log");
    EXPECT_EQ(c.errorLog, "/tmp/e.log");
    EXPECT_EQ(c.logLevel, LogLevel::Debug);
}

TEST(Config, AcceptsWindowsLineEndings) {
    const Config c = Config::parse("listen_port = 3128\r\nlog_level = WARN\r\n", "proxy.conf");
    EXPECT_EQ(c.listenPort, 3128);
    EXPECT_EQ(c.logLevel, LogLevel::Warn);
}

TEST(Config, OutOfRangeValueNamesKeyValueRangeAndLine) {
    // FR-5.2: имя параметра, значение и допустимый диапазон.
    const std::string e = parseError("# comment\nworker_threads = 10\n");
    EXPECT_TRUE(contains(e, "proxy.conf:2")) << e;
    EXPECT_TRUE(contains(e, "worker_threads")) << e;
    EXPECT_TRUE(contains(e, "10")) << e;
    EXPECT_TRUE(contains(e, "16") && contains(e, "4096")) << e;
}

TEST(Config, RangeBoundaries) {
    EXPECT_TRUE(parseError("worker_threads = 16").empty());
    EXPECT_TRUE(parseError("worker_threads = 4096").empty());
    EXPECT_FALSE(parseError("worker_threads = 15").empty());
    EXPECT_FALSE(parseError("worker_threads = 4097").empty());
    EXPECT_FALSE(parseError("listen_port = 1024").empty());
    EXPECT_FALSE(parseError("listen_port = 65536").empty());
    EXPECT_TRUE(parseError("listen_port = 65535").empty());
    EXPECT_FALSE(parseError("accept_queue = 4097").empty());
    EXPECT_FALSE(parseError("connect_timeout_ms = 99").empty());
    EXPECT_FALSE(parseError("connect_timeout_ms = 60001").empty());
    EXPECT_FALSE(parseError("io_timeout_ms = 300001").empty());
    EXPECT_FALSE(parseError("keepalive_timeout_ms = 60001").empty());
    EXPECT_FALSE(parseError("tunnel_idle_timeout_sec = 9").empty());
    EXPECT_FALSE(parseError("shutdown_timeout_sec = 26").empty());
    EXPECT_FALSE(parseError("default_ttl_sec = 86401").empty());
    EXPECT_FALSE(parseError("cache_max_bytes = 16777215").empty());
    EXPECT_TRUE(parseError("cache_max_bytes = 68719476736").empty());  // 64 ГБ
    EXPECT_FALSE(parseError("cache_max_bytes = 68719476737").empty());
    EXPECT_FALSE(parseError("max_object_bytes = 1023").empty());
    EXPECT_FALSE(parseError("connect_ports = 0").empty());
    EXPECT_FALSE(parseError("connect_ports = 65536").empty());
}

TEST(Config, MaxObjectMustNotExceedCacheSize) {
    const std::string e = parseError("cache_max_bytes = 16777216\nmax_object_bytes = 16777217\n");
    EXPECT_TRUE(contains(e, "proxy.conf:2")) << e;
    EXPECT_TRUE(contains(e, "max_object_bytes")) << e;
    EXPECT_TRUE(contains(e, "cache_max_bytes")) << e;
}

TEST(Config, RejectsNonNumbers) {
    for (const char* text : {"worker_threads = abc", "worker_threads = 12abc",
                             "worker_threads = -16", "worker_threads = +16", "worker_threads = 1 6",
                             "worker_threads = 99999999999999999999999"}) {
        EXPECT_TRUE(contains(parseError(text), "worker_threads")) << text;
    }
}

TEST(Config, RejectsBadBooleansAndLevels) {
    EXPECT_TRUE(contains(parseError("block_private_dest = yes"), "true / false"));
    EXPECT_TRUE(contains(parseError("log_level = info"), "DEBUG"));
}

TEST(Config, ClientAllowMustBeNonEmptyValidCidrList) {
    EXPECT_TRUE(contains(parseError("client_allow ="), "client_allow"));
    const std::string e = parseError("client_allow = 10.0.0.0/8, 10.0.0.1/8");
    EXPECT_TRUE(contains(e, "client_allow")) << e;
    EXPECT_TRUE(contains(e, "10.0.0.1/8")) << e;
    EXPECT_FALSE(parseError("admin_allow = 127.0.0.1/33").empty());
}

TEST(Config, RejectsBadListenAddress) {
    EXPECT_FALSE(parseError("listen_address = localhost").empty());
    EXPECT_FALSE(parseError("listen_address = 10.0.0.0/8").empty());
    EXPECT_TRUE(parseError("listen_address = 127.0.0.1").empty());
}

TEST(Config, RejectsUnknownDuplicateAndMalformedLines) {
    EXPECT_TRUE(contains(parseError("worker_thread = 64"), "unknown key")) << "typo";
    EXPECT_TRUE(contains(parseError("listen_port = 3128\nlisten_port = 3129"), "proxy.conf:2"));
    EXPECT_TRUE(contains(parseError("listen_port 3128"), "proxy.conf:1"));
    EXPECT_TRUE(contains(parseError("= 3128"), "proxy.conf:1"));
    EXPECT_TRUE(contains(parseError("filter_rules ="), "filter_rules"));
}

TEST(Config, ValidateChecksProgrammaticConfig) {
    Config c;
    c.workerThreads = 8;
    EXPECT_THROW(c.validate(), ConfigError);
    c = Config{};
    c.maxObjectBytes = c.cacheMaxBytes + 1;
    EXPECT_THROW(c.validate(), ConfigError);
}

TEST(Config, LoadFromMissingFileFails) {
    try {
        (void)Config::loadFromFile("/nonexistent/dir/proxy.conf");
        FAIL() << "expected ConfigError";
    } catch (const ConfigError& e) {
        EXPECT_TRUE(contains(e.what(), "/nonexistent/dir/proxy.conf")) << e.what();
    }
}

TEST(Config, ShippedSampleIsValid) {
    // Образец из комплекта поставки должен проходить проверку без правок.
    const Config c = Config::loadFromFile(CACHEPROXY_SOURCE_DIR "/config/proxy.conf");
    EXPECT_EQ(c.listenPort, 8080);
    EXPECT_EQ(c.filterRules, "/etc/cacheproxy/blacklist.txt");
}

TEST(Config, DevConfigFitsDefaultFileLimit) {
    // config/dev.conf из «Быстрого старта» запускается без ulimit: хватает 1024 дескрипторов.
    const Config c = Config::loadFromFile(CACHEPROXY_SOURCE_DIR "/config/dev.conf");
    EXPECT_EQ(c.listenPort, 3128);
    EXPECT_FALSE(cacheproxy::checkOpenFilesLimit(c, 1024).has_value());
}

TEST(Config, RequiredOpenFiles) {
    Config c;  // 2 × 1280 + 256 + 64 = 2880 (SRS, раздел 2.7)
    EXPECT_EQ(cacheproxy::requiredOpenFiles(c), 2880U);
    EXPECT_FALSE(cacheproxy::checkOpenFilesLimit(c, 16384).has_value());
    EXPECT_FALSE(cacheproxy::checkOpenFilesLimit(c, 2880).has_value());
    const auto err = cacheproxy::checkOpenFilesLimit(c, 1024);
    ASSERT_TRUE(err.has_value());
    EXPECT_TRUE(contains(*err, "1024") && contains(*err, "2880")) << *err;
}
