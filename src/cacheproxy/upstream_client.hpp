#pragma once

#include <netinet/in.h>

#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

#include "cacheproxy/net_acl.hpp"
#include "cacheproxy/socket.hpp"

namespace cacheproxy {

// Запрещённые адреса назначения (FR-2.6): 127.0.0.0/8, 0.0.0.0/8, 169.254.0.0/16, адреса
// самого сервера и, при blockPrivate, частные сети 10/8, 172.16/12, 192.168/16.
NetAcl makeDeniedDestinations(bool blockPrivate, const std::vector<uint32_t>& ownAddresses);

// IPv4-адреса интерфейсов сервера (getifaddrs), порядок байтов хоста.
std::vector<uint32_t> localIpv4Addresses();

// Разрешает имя только в IPv4-адреса (A-записи, NFR-14). Пусто — имя не разрешено,
// причина в error.
std::vector<sockaddr_in> resolveIpv4(const std::string& host, uint16_t port, std::string& error);

enum class UpstreamError : uint8_t {
    None,
    Denied,   // адрес назначения запрещён → 403
    Resolve,  // имя не разрешено → 502
    Refused,  // соединение отклонено или недоступно → 502
    Timeout,  // не установлено за connect_timeout_ms → 504
};

struct UpstreamConnection {
    Socket socket;
    UpstreamError error = UpstreamError::None;
    std::string detail;  // описание ошибки для журнала
    std::string address;  // a.b.c.d:port, с которым установлено соединение
};

// Соединение с целевым сервером (диаграмма классов): разрешение имени, проверка адресов
// назначения, соединение с таймаутом. Если запрещён хотя бы один из адресов имени, запрос
// отклоняется целиком — иначе обход возможен подменой DNS-ответа.
class UpstreamClient {
  public:
    UpstreamClient(const NetAcl& deniedDest, std::chrono::milliseconds connectTimeout,
                   std::chrono::milliseconds ioTimeout);

    UpstreamConnection connect(const std::string& host, uint16_t port) const;

  private:
    const NetAcl& deniedDest_;
    std::chrono::milliseconds connectTimeout_;
    std::chrono::milliseconds ioTimeout_;
};

}  // namespace cacheproxy
