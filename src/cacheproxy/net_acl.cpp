#include "cacheproxy/net_acl.hpp"

#include <arpa/inet.h>

#include <array>
#include <charconv>
#include <stdexcept>

namespace cacheproxy {

std::optional<uint32_t> parseIpv4(std::string_view text) {
    // inet_pton принимает только четыре десятичных октета (без сокращений вида 10.1).
    if (text.empty() || text.size() > 15) {
        return std::nullopt;
    }
    const std::string s(text);
    in_addr a{};
    if (inet_pton(AF_INET, s.c_str(), &a) != 1) {
        return std::nullopt;
    }
    return ntohl(a.s_addr);
}

std::optional<Cidr> Cidr::parse(std::string_view text) {
    const auto slash = text.find('/');
    const std::string_view addrPart = text.substr(0, slash);
    const auto addr = parseIpv4(addrPart);
    if (!addr) {
        return std::nullopt;
    }

    unsigned prefix = 32;
    if (slash != std::string_view::npos) {
        const std::string_view lenPart = text.substr(slash + 1);
        if (lenPart.empty() || lenPart.size() > 2) {
            return std::nullopt;
        }
        const char* begin = lenPart.data();
        const char* end = begin + lenPart.size();
        const auto [ptr, ec] = std::from_chars(begin, end, prefix);
        if (ec != std::errc{} || ptr != end || prefix > 32) {
            return std::nullopt;
        }
    }

    Cidr c;
    c.prefix = static_cast<uint8_t>(prefix);
    c.mask = prefix == 0 ? 0U : ~uint32_t{0} << (32U - prefix);
    c.network = *addr & c.mask;
    if (c.network != *addr) {
        return std::nullopt;  // заданы биты узла
    }
    return c;
}

std::string Cidr::toString() const {
    in_addr a{};
    a.s_addr = htonl(network);
    std::array<char, INET_ADDRSTRLEN> buf{};
    inet_ntop(AF_INET, &a, buf.data(), buf.size());
    return std::string(buf.data()) + "/" + std::to_string(prefix);
}

NetAcl NetAcl::parse(const std::vector<std::string>& items) {
    NetAcl acl;
    acl.nets_.reserve(items.size());
    for (const auto& item : items) {
        const auto c = Cidr::parse(item);
        if (!c) {
            throw std::invalid_argument("invalid IPv4 network '" + item +
                                        "' (expected a.b.c.d/len with host bits zero)");
        }
        acl.nets_.push_back(*c);
    }
    return acl;
}

bool NetAcl::allows(uint32_t addrHostOrder) const {
    for (const auto& c : nets_) {
        if (c.contains(addrHostOrder)) {
            return true;
        }
    }
    return false;
}

bool NetAcl::allows(const in_addr& addr) const { return allows(ntohl(addr.s_addr)); }

}  // namespace cacheproxy
