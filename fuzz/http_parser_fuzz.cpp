// Фаззинг-тест разбора HTTP (NFR-5): 1 000 000 случайных входов не должны приводить к аварии.
// Сборка и запуск:
//   cmake --preset fuzz && cmake --build --preset fuzz
//   ./build/fuzz/fuzz/http_parser_fuzz -runs=1000000 -max_len=4096 fuzz/corpus
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "cacheproxy/http_parser.hpp"

using namespace cacheproxy;

namespace {

void check(bool condition) {
    if (!condition) {
        __builtin_trap();
    }
}

void fuzzRequest(std::string_view in) {
    const auto r = parseRequestHead(in);
    if (r.status != ParseStatus::Complete) {
        return;
    }
    check(r.consumed <= in.size());
    // Разобранный запрос после сериализации должен разбираться снова тем же образом.
    HttpRequest req = r.request;
    const ParseLimits relaxed{1U << 20, 1U << 20, 1000};
    const auto again = parseRequestHead(req.serializeHead(), relaxed);
    check(again.status == ParseStatus::Complete);
    check(again.request.method == req.method && again.request.target == req.target);
    check(again.framing.kind == r.framing.kind && again.framing.length == r.framing.length);

    req.removeHopByHop();
    req.addVia();
    (void)req.keepAlive();
    (void)req.serializeHead();
    if (req.url) {
        (void)req.url->toString();
    }
}

void fuzzResponse(std::string_view in) {
    const auto r = parseResponseHead(in);
    if (r.status != ParseStatus::Complete) {
        return;
    }
    check(r.consumed <= in.size());
    for (const char* method : {"GET", "HEAD"}) {
        (void)responseBodyFraming(r.response, method);
    }
    HttpResponse resp = r.response;
    resp.removeHopByHop();
    (void)resp.serializeHead();
}

void fuzzChunked(std::string_view in) {
    // Целиком и кусками по 7 байт результат должен совпадать.
    ChunkedDecoder whole;
    std::string a;
    const auto ra = whole.feed(in, &a);

    ChunkedDecoder parts;
    std::string b;
    size_t consumed = 0;
    bool error = false;
    for (size_t pos = 0; pos < in.size() && !parts.done() && !error; pos += 7) {
        const auto rb = parts.feed(in.substr(pos, 7), &b);
        consumed += rb.consumed;
        error = rb.error;
    }
    check(ra.error == error);
    if (!error) {
        check(a == b && ra.consumed == consumed && whole.done() == parts.done());
    }
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    const std::string_view in(reinterpret_cast<const char*>(data), size);
    fuzzRequest(in);
    fuzzResponse(in);
    fuzzChunked(in);
    return 0;
}
