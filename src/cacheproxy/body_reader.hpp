#pragma once

#include <cstdint>
#include <string>

#include "cacheproxy/http_parser.hpp"
#include "cacheproxy/socket.hpp"

namespace cacheproxy {

// Чтение тела сообщения по частям (тело целиком в памяти соединения не хранится, SRS 2.7).
//
// Данные берутся сначала из буфера соединения (байты, прочитанные вместе с заголовком),
// затем из сокета. Байты после конца тела остаются в буфере — это начало следующего запроса
// keep-alive. Для chunked возвращаются уже раскодированные данные.
class BodyReader {
  public:
    enum class Status : uint8_t {
        Data,  // в out — очередная часть тела
        Done,  // тело полностью прочитано
        Truncated,  // соединение закрыто или оборвано до конца тела
        Timeout,    // за io_timeout_ms не пришло ни байта
        Malformed,  // ошибка в кодировании chunked
    };

    BodyReader(Socket& socket, std::string& buffer, BodyFraming framing);

    Status next(std::string& out);

    uint64_t wireBytes() const { return wireBytes_; }  // байт тела, полученных из сети

  private:
    // Дочитывает данные из сокета в буфер; Data — что-то прочитано.
    Status fill();

    Socket& socket_;
    std::string& buffer_;
    BodyFraming framing_;
    uint64_t remaining_ = 0;
    ChunkedDecoder decoder_;
    bool done_ = false;
    uint64_t wireBytes_ = 0;
};

}  // namespace cacheproxy
