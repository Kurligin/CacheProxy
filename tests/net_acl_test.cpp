#include "cacheproxy/net_acl.hpp"

#include <arpa/inet.h>

#include <gtest/gtest.h>
#include <stdexcept>
#include <string>
#include <vector>

using cacheproxy::Cidr;
using cacheproxy::NetAcl;

namespace {

uint32_t ip(const char* text) {
    in_addr a{};
    EXPECT_EQ(inet_pton(AF_INET, text, &a), 1) << text;
    return ntohl(a.s_addr);
}

}  // namespace

TEST(Cidr, ParsesNetworkWithPrefix) {
    const auto c = Cidr::parse("10.0.0.0/8");
    ASSERT_TRUE(c.has_value());
    EXPECT_EQ(c->prefix, 8);
    EXPECT_TRUE(c->contains(ip("10.255.1.2")));
    EXPECT_FALSE(c->contains(ip("11.0.0.1")));
    EXPECT_EQ(c->toString(), "10.0.0.0/8");
}

TEST(Cidr, BareAddressIsHostRoute) {
    const auto c = Cidr::parse("127.0.0.1");
    ASSERT_TRUE(c.has_value());
    EXPECT_EQ(c->prefix, 32);
    EXPECT_TRUE(c->contains(ip("127.0.0.1")));
    EXPECT_FALSE(c->contains(ip("127.0.0.2")));
}

TEST(Cidr, ZeroPrefixMatchesEverything) {
    const auto c = Cidr::parse("0.0.0.0/0");
    ASSERT_TRUE(c.has_value());
    EXPECT_TRUE(c->contains(ip("8.8.8.8")));
    EXPECT_TRUE(c->contains(ip("255.255.255.255")));
}

TEST(Cidr, RejectsMalformedInput) {
    for (const char* bad :
         {"", "10.0.0.0/", "10.0.0.0/33", "10.0.0.0/-1", "10.0.0/8", "10.0.0.0.0/8", "abc/8",
          "10.0.0.0/8x", " 10.0.0.0/8", "10.0.0.0/08x", "::1/128", "256.0.0.0/8"}) {
        EXPECT_FALSE(Cidr::parse(bad).has_value()) << '"' << bad << '"';
    }
}

TEST(Cidr, RejectsHostBitsSet) {
    // 10.0.0.1/8 почти наверняка опечатка администратора: требуем явную запись сети.
    EXPECT_FALSE(Cidr::parse("10.0.0.1/8").has_value());
    EXPECT_TRUE(Cidr::parse("10.0.0.1/32").has_value());
}

TEST(NetAcl, ParsesListAndMatchesAnyNetwork) {
    const NetAcl acl = NetAcl::parse({"10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16"});
    EXPECT_EQ(acl.nets().size(), 3U);
    EXPECT_TRUE(acl.allows(ip("10.1.2.3")));
    EXPECT_TRUE(acl.allows(ip("172.31.255.255")));
    EXPECT_FALSE(acl.allows(ip("172.32.0.0")));
    EXPECT_TRUE(acl.allows(ip("192.168.1.71")));
    EXPECT_FALSE(acl.allows(ip("8.8.8.8")));
}

TEST(NetAcl, AcceptsInAddrInNetworkOrder) {
    const NetAcl acl = NetAcl::parse({"10.0.1.0/24"});
    in_addr a{};
    ASSERT_EQ(inet_pton(AF_INET, "10.0.1.20", &a), 1);
    EXPECT_TRUE(acl.allows(a));
    ASSERT_EQ(inet_pton(AF_INET, "10.0.2.10", &a), 1);
    EXPECT_FALSE(acl.allows(a));
}

TEST(NetAcl, EmptyListAllowsNothing) {
    const NetAcl acl = NetAcl::parse({});
    EXPECT_TRUE(acl.empty());
    EXPECT_FALSE(acl.allows(ip("127.0.0.1")));
}

TEST(NetAcl, InvalidItemThrowsWithItemText) {
    try {
        (void)NetAcl::parse({"10.0.0.0/8", "10.0.0.0/40"});
        FAIL() << "expected std::invalid_argument";
    } catch (const std::invalid_argument& e) {
        EXPECT_NE(std::string(e.what()).find("10.0.0.0/40"), std::string::npos) << e.what();
    }
}
