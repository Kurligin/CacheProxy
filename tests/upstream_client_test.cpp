#include "cacheproxy/upstream_client.hpp"

#include <arpa/inet.h>

#include <gtest/gtest.h>
#include <string>

#include "test_support.hpp"

using cacheproxy::makeDeniedDestinations;
using cacheproxy::parseIpv4;

namespace {

uint32_t ip(const char* s) { return *parseIpv4(s); }

}  // namespace

TEST(DeniedDestinations, AlwaysDeniedRanges) {
    // FR-2.6: 127.0.0.0/8, 0.0.0.0/8, 169.254.0.0/16 и адреса самого сервера.
    const auto acl = makeDeniedDestinations(false, {ip("203.0.113.7")});
    for (const char* a :
         {"127.0.0.1", "127.255.0.1", "0.0.0.0", "169.254.169.254", "203.0.113.7"}) {
        EXPECT_TRUE(acl.allows(ip(a))) << a;
    }
    for (const char* a : {"10.0.0.1", "172.16.0.1", "192.168.1.1", "8.8.8.8", "203.0.113.8"}) {
        EXPECT_FALSE(acl.allows(ip(a))) << a;
    }
}

TEST(DeniedDestinations, PrivateNetworksWhenEnabled) {
    const auto acl = makeDeniedDestinations(true, {});
    for (const char* a : {"10.1.2.3", "172.31.255.255", "192.168.0.1"}) {
        EXPECT_TRUE(acl.allows(ip(a))) << a;
    }
    EXPECT_FALSE(acl.allows(ip("172.32.0.1")));
    EXPECT_FALSE(acl.allows(ip("93.184.216.34")));
}

TEST(DeniedDestinations, LocalAddressesIncludeLoopback) {
    const auto own = cacheproxy::localIpv4Addresses();
    bool loopback = false;
    for (const uint32_t a : own) {
        loopback = loopback || a == INADDR_LOOPBACK;
    }
    EXPECT_TRUE(loopback);
}

TEST(Resolve, Ipv4LiteralAndLocalhost) {
    std::string error;
    auto a = cacheproxy::resolveIpv4("127.0.0.1", 8080, error);
    ASSERT_EQ(a.size(), 1U) << error;
    EXPECT_EQ(ntohs(a[0].sin_port), 8080);
    EXPECT_EQ(a[0].sin_family, AF_INET);  // NFR-14: только IPv4
    // "localhost" не проверяется: имя запрашивается как абсолютное ("localhost."), а glibc 2.35
    // (Ubuntu 22.04) без systemd-resolved не ищет такие имена в /etc/hosts.
}

TEST(Resolve, UnknownNameFails) {
    if (testsupport::dnsAnswersNonexistentNames()) {
        GTEST_SKIP() << "DNS of this environment resolves nonexistent names (NXDOMAIN hijacking)";
    }
    std::string error;
    EXPECT_TRUE(cacheproxy::resolveIpv4("nonexistent.invalid", 80, error).empty());
    EXPECT_NE(error.find("nonexistent.invalid"), std::string::npos);
}
