#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "cacheproxy/http_headers.hpp"
#include "cacheproxy/url.hpp"

namespace cacheproxy {

enum class HttpVersion : uint8_t { Http10, Http11 };

std::string_view toString(HttpVersion version);  // "HTTP/1.0" | "HTTP/1.1"

// Общая часть запроса и ответа: версия и заголовки. Тело в объекте не хранится —
// оно передаётся по частям (SRS, раздел 4.5).
class HttpMessage {
  public:
    HttpMessage() = default;
    HttpMessage(const HttpMessage&) = default;
    HttpMessage(HttpMessage&&) = default;
    HttpMessage& operator=(const HttpMessage&) = default;
    HttpMessage& operator=(HttpMessage&&) = default;
    virtual ~HttpMessage() = default;

    HttpVersion version = HttpVersion::Http11;
    HttpHeaders headers;

    // Стартовая строка, заголовки и пустая строка — готово к отправке.
    virtual std::string serializeHead() const = 0;

    // FR-2.4: удаляет hop-by-hop заголовки: Connection и перечисленные в нём, Proxy-Connection,
    // Keep-Alive, TE, Trailer, Upgrade, Proxy-Authorization. Host, Content-Length и
    // Transfer-Encoding через Connection не удаляются: от них зависят границы сообщения.
    void removeHopByHop();

    // Добавляет "<версия> cacheproxy" в конец заголовка Via (FR-2.4).
    void addVia();

  protected:
    std::string serializeHeaders() const;
};

// Форма цели запроса (RFC 9112, 3.2).
enum class TargetForm : uint8_t { Origin, Absolute, Authority, Asterisk };

class HttpRequest : public HttpMessage {
  public:
    std::string method;
    std::string target;  // как в запросе (для отправки серверу заменяется на origin-form)
    TargetForm form = TargetForm::Origin;
    std::optional<Url> url;             // для absolute-form
    std::optional<HostPort> authority;  // для CONNECT

    std::string serializeHead() const override;

    // Можно ли оставить соединение с клиентом открытым после ответа: HTTP/1.1 без
    // Connection: close / Proxy-Connection: close. Клиенту HTTP/1.0 — всегда закрывать.
    bool keepAlive() const;
};

class HttpResponse : public HttpMessage {
  public:
    int status = 200;
    std::string reason = "OK";

    std::string serializeHead() const override;
};

// Стандартная фраза для кода ответа ("Not Found"), "Unknown" для неизвестных.
std::string_view defaultReason(int status);

}  // namespace cacheproxy
