#include "cacheproxy/upstream_client.hpp"

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <netdb.h>
#include <sys/socket.h>

#include <array>
#include <cstring>
#include <memory>

namespace cacheproxy {
namespace {

std::string ipToString(uint32_t hostOrder) {
    in_addr a{};
    a.s_addr = htonl(hostOrder);
    std::array<char, INET_ADDRSTRLEN> buf{};
    inet_ntop(AF_INET, &a, buf.data(), buf.size());
    return buf.data();
}

std::string endpoint(const sockaddr_in& a) {
    return ipToString(ntohl(a.sin_addr.s_addr)) + ":" + std::to_string(ntohs(a.sin_port));
}

}  // namespace

NetAcl makeDeniedDestinations(bool blockPrivate, const std::vector<uint32_t>& ownAddresses) {
    std::vector<std::string> nets = {"127.0.0.0/8", "0.0.0.0/8", "169.254.0.0/16"};
    if (blockPrivate) {
        nets.insert(nets.end(), {"10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16"});
    }
    for (const uint32_t a : ownAddresses) {
        nets.push_back(ipToString(a) + "/32");
    }
    return NetAcl::parse(nets);
}

std::vector<uint32_t> localIpv4Addresses() {
    std::vector<uint32_t> out;
    ifaddrs* list = nullptr;
    if (getifaddrs(&list) != 0) {
        return out;
    }
    const std::unique_ptr<ifaddrs, decltype(&freeifaddrs)> guard(list, &freeifaddrs);
    for (const ifaddrs* i = list; i != nullptr; i = i->ifa_next) {
        if (i->ifa_addr != nullptr && i->ifa_addr->sa_family == AF_INET) {
            sockaddr_in a{};
            std::memcpy(&a, i->ifa_addr, sizeof a);
            out.push_back(ntohl(a.sin_addr.s_addr));
        }
    }
    return out;
}

std::vector<sockaddr_in> resolveIpv4(const std::string& host, uint16_t port, std::string& error) {
    addrinfo hints{};
    hints.ai_family = AF_INET;  // только A-записи: AAAA не приводят к ошибке (NFR-14)
    hints.ai_socktype = SOCK_STREAM;
    // Имя из URL — абсолютное: без точки в конце резолвер дописал бы домены поиска из
    // resolv.conf, и "http://intranet/" ушёл бы к intranet.org.lan во внутренней сети.
    const std::string query = parseIpv4(host) ? host : host + ".";
    addrinfo* res = nullptr;
    const int rc = getaddrinfo(query.c_str(), nullptr, &hints, &res);
    std::vector<sockaddr_in> out;
    if (rc != 0) {
        error = "cannot resolve '" + host + "': " + gai_strerror(rc);
        return out;
    }
    const std::unique_ptr<addrinfo, decltype(&freeaddrinfo)> guard(res, &freeaddrinfo);
    for (const addrinfo* r = res; r != nullptr; r = r->ai_next) {
        if (r->ai_family == AF_INET && r->ai_addrlen >= sizeof(sockaddr_in)) {
            sockaddr_in a{};
            std::memcpy(&a, r->ai_addr, sizeof a);
            a.sin_port = htons(port);
            out.push_back(a);
        }
    }
    if (out.empty()) {
        error = "no IPv4 address for '" + host + "'";
    }
    return out;
}

UpstreamClient::UpstreamClient(const NetAcl& deniedDest, std::chrono::milliseconds connectTimeout,
                               std::chrono::milliseconds ioTimeout)
    : deniedDest_(deniedDest), connectTimeout_(connectTimeout), ioTimeout_(ioTimeout) {}

UpstreamConnection UpstreamClient::connect(const std::string& host, uint16_t port) const {
    UpstreamConnection c;
    std::string error;
    const auto addrs = resolveIpv4(host, port, error);
    if (addrs.empty()) {
        c.error = UpstreamError::Resolve;
        c.detail = error;
        return c;
    }
    for (const auto& a : addrs) {
        if (deniedDest_.allows(a.sin_addr)) {
            c.error = UpstreamError::Denied;
            c.detail = "destination " + endpoint(a) + " of '" + host + "' is not allowed";
            return c;
        }
    }
    // Адреса пробуются по очереди; результат — последняя ошибка.
    for (const auto& a : addrs) {
        try {
            c.socket = Socket::connectTo(a, connectTimeout_);
            c.socket.setTimeout(ioTimeout_);
            c.address = endpoint(a);
            c.error = UpstreamError::None;
            c.detail.clear();
            return c;
        } catch (const SocketError& e) {
            c.error = e.timedOut() ? UpstreamError::Timeout : UpstreamError::Refused;
            c.detail = "cannot connect to " + endpoint(a) + " ('" + host + "'): " + e.what();
        }
    }
    return c;
}

}  // namespace cacheproxy
