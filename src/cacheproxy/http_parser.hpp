#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "cacheproxy/http_message.hpp"

namespace cacheproxy {

// Лимиты заголовка сообщения (NFR-8).
struct ParseLimits {
    size_t maxStartLine = size_t{8} * 1024;     // стартовая строка без CRLF
    size_t maxHeaderBytes = size_t{64} * 1024;  // поля заголовков вместе с CRLF
    size_t maxHeaderCount = 100;
};

enum class ParseStatus : uint8_t { Incomplete, Complete, Error };

// Как определяется конец тела (RFC 9112, 6.3).
enum class BodyKind : uint8_t { None, ContentLength, Chunked, UntilClose };

struct BodyFraming {
    BodyKind kind = BodyKind::None;
    uint64_t length = 0;  // для ContentLength
};

struct RequestParseResult {
    ParseStatus status = ParseStatus::Incomplete;
    size_t consumed = 0;  // длина заголовка сообщения в буфере (при Complete)
    int errorStatus = 0;  // 400, 414 или 431 (при Error)
    std::string error;    // описание для журнала ошибок
    HttpRequest request;  // при Complete
    BodyFraming framing;  // при Complete
};

// Разбирает заголовок запроса (стартовая строка + поля + пустая строка) в начале буфера.
// Буфер можно дополнять и вызывать снова: Incomplete означает, что данных пока мало.
// Нарушение лимитов обнаруживается и до получения конца строки или заголовка.
// Ошибки: 400 — синтаксис (FR-2.1), в том числе Content-Length вместе с Transfer-Encoding
// и различающиеся Content-Length (NFR-9); 414 — стартовая строка; 431 — заголовки (NFR-8).
RequestParseResult parseRequestHead(std::string_view buf, const ParseLimits& limits = {});

struct ResponseParseResult {
    ParseStatus status = ParseStatus::Incomplete;
    size_t consumed = 0;
    std::string error;
    HttpResponse response;
};

// Разбирает заголовок ответа целевого сервера. Ошибка означает 502 для клиента.
ResponseParseResult parseResponseHead(std::string_view buf, const ParseLimits& limits = {});

struct FramingResult {
    bool ok = true;
    BodyFraming framing;
    std::string error;
};

// Границы тела ответа на запрос с методом requestMethod (HEAD, 1xx, 204, 304 — без тела).
FramingResult responseBodyFraming(const HttpResponse& response, std::string_view requestMethod);

// Потоковый декодер тела Transfer-Encoding: chunked (RFC 9112, 7.1). Трейлеры проверяются
// и отбрасываются. Можно подавать данные любыми кусками.
class ChunkedDecoder {
  public:
    struct Result {
        size_t consumed = 0;  // сколько байт входа принадлежит телу
        bool error = false;
        std::string errorText;
    };

    // Добавляет полезные данные к *out (если out != nullptr). Останавливается после
    // последнего куска и трейлеров: остальной вход телу не принадлежит.
    Result feed(std::string_view in, std::string* out);

    bool done() const { return state_ == State::Done; }

  private:
    enum class State : uint8_t { SizeLine, Data, DataCrlf, Trailer, Done, Error };

    bool finishSizeLine(std::string& error);
    bool finishTrailerLine(std::string& error);

    State state_ = State::SizeLine;
    uint64_t remaining_ = 0;
    std::string line_;  // накапливаемая строка размера или трейлера
    size_t trailerBytes_ = 0;
};

// Кодирует кусок тела для Transfer-Encoding: chunked. Пустой вход — пустая строка
// (кусок нулевой длины означал бы конец тела).
std::string encodeChunk(std::string_view data);
inline constexpr std::string_view kLastChunk = "0\r\n\r\n";

}  // namespace cacheproxy
