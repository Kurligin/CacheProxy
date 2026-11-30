#pragma once

#include <netinet/in.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cacheproxy {

// Подсеть IPv4 в записи CIDR. Адреса хранятся в порядке байтов хоста.
struct Cidr {
    uint32_t network = 0;
    uint32_t mask = 0;
    uint8_t prefix = 0;

    // Разбирает "a.b.c.d/len" или "a.b.c.d" (= /32). Возвращает nullopt при ошибке,
    // в том числе если в адресе заданы биты узла (10.0.0.1/8): это почти всегда опечатка.
    static std::optional<Cidr> parse(std::string_view text);

    bool contains(uint32_t addrHostOrder) const { return (addrHostOrder & mask) == network; }
    std::string toString() const;
};

// Список подсетей и проверка адреса на вхождение в любую из них.
// Используется для client_allow, admin_allow и запрещённых адресов назначения.
// Объект неизменяемый: при перечитывании конфигурации (Релиз 2) заменяется целиком.
class NetAcl {
  public:
    NetAcl() = default;

    // Бросает std::invalid_argument с текстом неверного элемента.
    static NetAcl parse(const std::vector<std::string>& items);

    bool allows(uint32_t addrHostOrder) const;
    bool allows(const in_addr& addr) const;  // адрес в сетевом порядке байтов, как в sockaddr_in

    bool empty() const { return nets_.empty(); }
    const std::vector<Cidr>& nets() const { return nets_; }

  private:
    std::vector<Cidr> nets_;
};

// Разбирает IPv4-адрес в точечной записи; nullopt при ошибке. Порядок байтов хоста.
std::optional<uint32_t> parseIpv4(std::string_view text);

}  // namespace cacheproxy
