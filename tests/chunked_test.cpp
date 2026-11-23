#include <gtest/gtest.h>
#include <string>

#include "cacheproxy/http_parser.hpp"

using cacheproxy::ChunkedDecoder;
using cacheproxy::encodeChunk;
using cacheproxy::kLastChunk;

namespace {

struct Decoded {
    std::string body;
    size_t consumed = 0;
    bool done = false;
    bool error = false;
};

// Подаёт вход кусками по step байт, как он приходит из сокета.
Decoded decode(const std::string& in, size_t step) {
    ChunkedDecoder d;
    Decoded r;
    size_t pos = 0;
    while (pos < in.size() && !d.done()) {
        const size_t n = std::min(step, in.size() - pos);
        const auto res = d.feed(std::string_view(in).substr(pos, n), &r.body);
        r.consumed += res.consumed;
        pos += res.consumed;
        if (res.error) {
            r.error = true;
            return r;
        }
        if (res.consumed < n && !d.done()) {
            ADD_FAILURE() << "decoder stopped early without error";
            return r;
        }
    }
    r.done = d.done();
    return r;
}

}  // namespace

TEST(ChunkedDecoder, DecodesInAnySplit) {
    const std::string in =
        "5\r\nhello\r\n"
        "6;name=val\r\n world\r\n"
        "A \r\n0123456789\r\n"
        "0\r\nX-Trailer: t\r\n\r\n";
    for (size_t step : {1U, 2U, 3U, 7U, 64U, 1000U}) {
        const Decoded d = decode(in + "TAIL", step);
        EXPECT_FALSE(d.error) << step;
        EXPECT_TRUE(d.done) << step;
        EXPECT_EQ(d.body, "hello world0123456789") << step;
        EXPECT_EQ(d.consumed, in.size()) << step;  // "TAIL" не принадлежит телу
    }
}

TEST(ChunkedDecoder, EmptyBody) {
    const Decoded d = decode("0\r\n\r\n", 1);
    EXPECT_TRUE(d.done);
    EXPECT_EQ(d.body, "");
}

TEST(ChunkedDecoder, NullOutputOnlyValidates) {
    ChunkedDecoder d;
    const auto r = d.feed("3\r\nabc\r\n0\r\n\r\n", nullptr);
    EXPECT_FALSE(r.error);
    EXPECT_TRUE(d.done());
}

TEST(ChunkedDecoder, RejectsMalformed) {
    for (const char* bad : {
             "g\r\n",                     // не hex
             "\r\n",                      // пустой размер
             "5\r\nhelloX\r\n",           // нет CRLF после данных
             "5\nhello\r\n",              // голый LF
             "11111111111111111\r\n",     // переполнение (17 hex-цифр)
             "-1\r\n",                    // знак
             "5 x\r\n",                   // мусор после размера
             "0\r\nBad Trailer\r\n\r\n",  // трейлер без ':'
         }) {
        EXPECT_TRUE(decode(bad, 1).error) << bad;
    }
    EXPECT_TRUE(decode("1;" + std::string(5000, 'e') + "\r\nx\r\n0\r\n\r\n", 100).error);
}

TEST(ChunkedDecoder, EncoderRoundTrip) {
    const std::string encoded =
        encodeChunk("hello") + encodeChunk("") + encodeChunk(" world") + std::string(kLastChunk);
    EXPECT_EQ(encodeChunk("hello"), "5\r\nhello\r\n");
    EXPECT_EQ(encodeChunk(""), "");  // пустой кусок означал бы конец тела
    const Decoded d = decode(encoded, 3);
    EXPECT_TRUE(d.done);
    EXPECT_EQ(d.body, "hello world");
}

TEST(ChunkedDecoder, LargeChunk) {
    const std::string payload(100000, 'z');
    const Decoded d = decode(encodeChunk(payload) + std::string(kLastChunk), 4096);
    EXPECT_TRUE(d.done);
    EXPECT_EQ(d.body.size(), payload.size());
}
