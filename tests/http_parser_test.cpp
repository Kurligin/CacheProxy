#include "cacheproxy/http_parser.hpp"

#include <gtest/gtest.h>
#include <string>

using cacheproxy::BodyKind;
using cacheproxy::HttpVersion;
using cacheproxy::ParseLimits;
using cacheproxy::parseRequestHead;
using cacheproxy::parseResponseHead;
using cacheproxy::ParseStatus;
using cacheproxy::responseBodyFraming;
using cacheproxy::TargetForm;

namespace {

// Код ошибки разбора запроса (0 — разобран полностью, -1 — нужно больше данных).
int requestError(const std::string& text) {
    const auto r = parseRequestHead(text);
    if (r.status == ParseStatus::Complete) {
        return 0;
    }
    return r.status == ParseStatus::Incomplete ? -1 : r.errorStatus;
}

const char* kGet = "GET http://example.com/a?b=1 HTTP/1.1\r\nHost: example.com\r\n\r\n";

}  // namespace

TEST(RequestParser, ParsesAbsoluteFormGet) {
    const std::string text = std::string(kGet) + "NEXT";
    const auto r = parseRequestHead(text);
    ASSERT_EQ(r.status, ParseStatus::Complete) << r.error;
    EXPECT_EQ(r.consumed, text.size() - 4);
    EXPECT_EQ(r.request.method, "GET");
    EXPECT_EQ(r.request.target, "http://example.com/a?b=1");
    EXPECT_EQ(r.request.form, TargetForm::Absolute);
    ASSERT_TRUE(r.request.url.has_value());
    EXPECT_EQ(r.request.url->host, "example.com");
    EXPECT_EQ(r.request.version, HttpVersion::Http11);
    EXPECT_EQ(r.framing.kind, BodyKind::None);
}

TEST(RequestParser, IncompleteUntilEmptyLine) {
    const std::string full = kGet;
    for (size_t n = 0; n < full.size(); ++n) {
        EXPECT_EQ(requestError(full.substr(0, n)), -1) << n;
    }
    EXPECT_EQ(requestError(full), 0);
}

TEST(RequestParser, SkipsLeadingEmptyLines) {
    const auto r = parseRequestHead(std::string("\r\n\r\n") + kGet);
    EXPECT_EQ(r.status, ParseStatus::Complete) << r.error;
}

TEST(RequestParser, ConnectAuthorityForm) {
    const auto r =
        parseRequestHead("CONNECT Example.com:443 HTTP/1.1\r\nHost: example.com:443\r\n\r\n");
    ASSERT_EQ(r.status, ParseStatus::Complete) << r.error;
    EXPECT_EQ(r.request.form, TargetForm::Authority);
    ASSERT_TRUE(r.request.authority.has_value());
    EXPECT_EQ(r.request.authority->toString(), "example.com:443");
    EXPECT_EQ(requestError("CONNECT example.com HTTP/1.1\r\nHost: x\r\n\r\n"), 400);
    EXPECT_EQ(requestError("CONNECT http://example.com/ HTTP/1.1\r\nHost: x\r\n\r\n"), 400);
}

TEST(RequestParser, OriginAndAsteriskForms) {
    // Разбор допускает origin-form; решение (400 в Релизе 1) принимает обработчик соединения.
    auto r = parseRequestHead("GET /index.html HTTP/1.1\r\nHost: h\r\n\r\n");
    ASSERT_EQ(r.status, ParseStatus::Complete);
    EXPECT_EQ(r.request.form, TargetForm::Origin);
    r = parseRequestHead("OPTIONS * HTTP/1.1\r\nHost: h\r\n\r\n");
    ASSERT_EQ(r.status, ParseStatus::Complete);
    EXPECT_EQ(r.request.form, TargetForm::Asterisk);
}

TEST(RequestParser, Http10WithoutHost) {
    const auto r = parseRequestHead("GET http://h/ HTTP/1.0\r\n\r\n");
    ASSERT_EQ(r.status, ParseStatus::Complete) << r.error;
    EXPECT_EQ(r.request.version, HttpVersion::Http10);
}

TEST(RequestParser, SyntaxErrorsGive400) {
    for (const char* bad : {
             "GET http://h/ HTTP/1.1\r\n\r\n",                        // нет Host в HTTP/1.1
             "GET http://h/ HTTP/1.1\r\nHost: a\r\nHost: b\r\n\r\n",  // два Host
             "GET  http://h/ HTTP/1.1\r\nHost: h\r\n\r\n",            // двойной пробел
             "GET http://h/ HTTP/2.0\r\nHost: h\r\n\r\n",  // неизвестная версия
             "GET http://h/ http/1.1\r\nHost: h\r\n\r\n",  // версия в нижнем регистре
             "GET http://h/\r\nHost: h\r\n\r\n",           // нет версии
             "G(T http://h/ HTTP/1.1\r\nHost: h\r\n\r\n",             // метод не token
             "GET http://h/ HTTP/1.1\nHost: h\r\n\r\n",               // голый LF
             "GET http://h/ HTTP/1.1\r\nHost : h\r\n\r\n",            // пробел перед ':'
             "GET http://h/ HTTP/1.1\r\nHost: h\r\n folded\r\n\r\n",  // obs-fold
             "GET http://h/ HTTP/1.1\r\nNoColon\r\n\r\n",             // нет ':'
             "GET http://h/ HTTP/1.1\r\n: v\r\nHost: h\r\n\r\n",      // пустое имя
             "GET http://h/ HTTP/1.1\r\nHost: h\rx\r\n\r\n",          // CR в значении
             "GET http://us er@h/ HTTP/1.1\r\nHost: h\r\n\r\n",       // три пробела
             "GET http://user@h/ HTTP/1.1\r\nHost: h\r\n\r\n",        // userinfo
             "GET ftp://h/ HTTP/1.1\r\nHost: h\r\n\r\n",              // схема
             "GET h/x HTTP/1.1\r\nHost: h\r\n\r\n",                   // не URL
         }) {
        EXPECT_EQ(requestError(bad), 400) << bad;
    }
    const std::string nul = std::string("GET http://h/ HTTP/1.1\r\nHost: h\0x\r\n\r\n", 37);
    EXPECT_EQ(requestError(nul), 400);
}

TEST(RequestParser, StartLineLimitGives414) {
    // NFR-8: стартовая строка не длиннее 8 КБ.
    const std::string head = "GET http://h/";
    const std::string tail = " HTTP/1.1\r\nHost: h\r\n\r\n";
    const std::string atLimit = head + std::string(8192 - head.size() - 9, 'a') + tail;
    EXPECT_EQ(requestError(atLimit), 0);
    const std::string over = head + std::string(8192 - head.size() - 8, 'a') + tail;
    EXPECT_EQ(requestError(over), 414);
    // Ошибка видна до получения конца строки.
    EXPECT_EQ(requestError("GET http://h/" + std::string(9000, 'a')), 414);
}

TEST(RequestParser, HeaderLimitsGive431) {
    // NFR-8: заголовки не больше 64 КБ суммарно и не больше 100 штук.
    std::string many = "GET http://h/ HTTP/1.1\r\nHost: h\r\n";
    for (int i = 0; i < 99; ++i) {
        many += "X-" + std::to_string(i) + ": v\r\n";
    }
    EXPECT_EQ(requestError(many + "\r\n"), 0);
    EXPECT_EQ(requestError(many + "X-Last: v\r\n\r\n"), 431);

    const std::string big =
        "GET http://h/ HTTP/1.1\r\nHost: h\r\nX-Big: " + std::string(70000, 'b') + "\r\n\r\n";
    EXPECT_EQ(requestError(big), 431);
    EXPECT_EQ(requestError(big.substr(0, 66000)), 431);  // ещё не весь заголовок получен

    ParseLimits small;
    small.maxHeaderBytes = 64;
    const auto r = parseRequestHead(
        "GET http://h/ HTTP/1.1\r\nHost: h\r\nX: " + std::string(64, 'x') + "\r\n\r\n", small);
    EXPECT_EQ(r.errorStatus, 431);
}

TEST(RequestFraming, ContentLength) {
    const auto r =
        parseRequestHead("POST http://h/ HTTP/1.1\r\nHost: h\r\nContent-Length: 42\r\n\r\n");
    ASSERT_EQ(r.status, ParseStatus::Complete) << r.error;
    EXPECT_EQ(r.framing.kind, BodyKind::ContentLength);
    EXPECT_EQ(r.framing.length, 42U);
    // Одинаковые значения, в том числе списком, допустимы (RFC 9110, 8.6).
    const auto same = parseRequestHead(
        "POST http://h/ HTTP/1.1\r\nHost: h\r\nContent-Length: 7, 7\r\nContent-Length: 7\r\n\r\n");
    ASSERT_EQ(same.status, ParseStatus::Complete) << same.error;
    EXPECT_EQ(same.framing.length, 7U);
}

TEST(RequestFraming, Chunked) {
    const auto r = parseRequestHead(
        "POST http://h/ HTTP/1.1\r\nHost: h\r\nTransfer-Encoding: Chunked\r\n\r\n");
    ASSERT_EQ(r.status, ParseStatus::Complete) << r.error;
    EXPECT_EQ(r.framing.kind, BodyKind::Chunked);
}

TEST(RequestFraming, SmugglingDefenses) {
    // NFR-9: Content-Length вместе с Transfer-Encoding и различающиеся Content-Length — 400.
    for (const char* bad : {
             "POST http://h/ HTTP/1.1\r\nHost: h\r\nContent-Length: 5\r\n"
             "Transfer-Encoding: chunked\r\n\r\n",
             "POST http://h/ HTTP/1.1\r\nHost: h\r\nTransfer-Encoding: chunked\r\n"
             "Content-Length: 5\r\n\r\n",
             "POST http://h/ HTTP/1.1\r\nHost: h\r\nContent-Length: 5\r\nContent-Length: 6\r\n\r\n",
             "POST http://h/ HTTP/1.1\r\nHost: h\r\nContent-Length: 5, 6\r\n\r\n",
             "POST http://h/ HTTP/1.1\r\nHost: h\r\nContent-Length: -1\r\n\r\n",
             "POST http://h/ HTTP/1.1\r\nHost: h\r\nContent-Length: 0x10\r\n\r\n",
             "POST http://h/ HTTP/1.1\r\nHost: h\r\nContent-Length: 99999999999999999999\r\n\r\n",
             "POST http://h/ HTTP/1.1\r\nHost: h\r\nContent-Length:\r\n\r\n",
             "POST http://h/ HTTP/1.1\r\nHost: h\r\nTransfer-Encoding: gzip\r\n\r\n",
             "POST http://h/ HTTP/1.1\r\nHost: h\r\nTransfer-Encoding: chunked, gzip\r\n\r\n",
             "POST http://h/ HTTP/1.1\r\nHost: h\r\nTransfer-Encoding: chunked\r\n"
             "Transfer-Encoding: chunked\r\n\r\n",
             "POST http://h/ HTTP/1.0\r\nTransfer-Encoding: chunked\r\n\r\n",
         }) {
        EXPECT_EQ(requestError(bad), 400) << bad;
    }
}

TEST(ResponseParser, ParsesStatusLineAndHeaders) {
    const std::string text = "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhello";
    const auto r = parseResponseHead(text);
    ASSERT_EQ(r.status, ParseStatus::Complete) << r.error;
    EXPECT_EQ(r.consumed, text.size() - 5);
    EXPECT_EQ(r.response.status, 200);
    EXPECT_EQ(r.response.reason, "OK");
    EXPECT_EQ(r.response.headers.get("content-length"), "5");
}

TEST(ResponseParser, ReasonMayBeEmptyOrHaveSpaces) {
    auto r = parseResponseHead("HTTP/1.0 404 Not Found Here\r\n\r\n");
    ASSERT_EQ(r.status, ParseStatus::Complete);
    EXPECT_EQ(r.response.reason, "Not Found Here");
    EXPECT_EQ(r.response.version, HttpVersion::Http10);
    r = parseResponseHead("HTTP/1.1 204 \r\n\r\n");
    ASSERT_EQ(r.status, ParseStatus::Complete);
    EXPECT_EQ(r.response.reason, "");
    r = parseResponseHead("HTTP/1.1 204\r\n\r\n");
    ASSERT_EQ(r.status, ParseStatus::Complete) << r.error;
}

TEST(ResponseParser, RejectsBadStatusLines) {
    for (const char* bad :
         {"HTTP/1.1 20 OK\r\n\r\n", "HTTP/1.1 2000 OK\r\n\r\n", "HTTP/1.1 099 X\r\n\r\n",
          "HTTP/1.1 600 X\r\n\r\n", "HTTP/3 200 OK\r\n\r\n", "ICY 200 OK\r\n\r\n",
          "HTTP/1.1 abc\r\n\r\n", "HTTP/1.1 200 OK\r\nBad Header\r\n\r\n"}) {
        EXPECT_EQ(parseResponseHead(bad).status, ParseStatus::Error) << bad;
    }
    EXPECT_EQ(parseResponseHead("HTTP/1.1 200 OK\r\n").status, ParseStatus::Incomplete);
}

TEST(ResponseFraming, Rules) {
    const auto framing = [](const char* head, const char* method = "GET") {
        const auto r = parseResponseHead(head);
        EXPECT_EQ(r.status, ParseStatus::Complete) << head;
        return responseBodyFraming(r.response, method);
    };
    auto f = framing("HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\n");
    ASSERT_TRUE(f.ok);
    EXPECT_EQ(f.framing.kind, BodyKind::ContentLength);
    EXPECT_EQ(f.framing.length, 10U);

    f = framing("HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\n", "HEAD");
    EXPECT_EQ(f.framing.kind, BodyKind::None);
    for (const char* noBody : {"HTTP/1.1 204 No Content\r\nContent-Length: 3\r\n\r\n",
                               "HTTP/1.1 304 Not Modified\r\nContent-Length: 3\r\n\r\n",
                               "HTTP/1.1 100 Continue\r\n\r\n"}) {
        EXPECT_EQ(framing(noBody).framing.kind, BodyKind::None) << noBody;
    }

    f = framing("HTTP/1.1 200 OK\r\nTransfer-Encoding: gzip, chunked\r\n\r\n");
    EXPECT_EQ(f.framing.kind, BodyKind::Chunked);
    // Transfer-Encoding важнее Content-Length (RFC 9112, 6.3).
    f = framing("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nContent-Length: 4\r\n\r\n");
    EXPECT_EQ(f.framing.kind, BodyKind::Chunked);
    f = framing("HTTP/1.1 200 OK\r\nTransfer-Encoding: gzip\r\n\r\n");
    EXPECT_EQ(f.framing.kind, BodyKind::UntilClose);
    f = framing("HTTP/1.1 200 OK\r\n\r\n");
    EXPECT_EQ(f.framing.kind, BodyKind::UntilClose);

    f = framing("HTTP/1.1 200 OK\r\nContent-Length: 4\r\nContent-Length: 5\r\n\r\n");
    EXPECT_FALSE(f.ok);
}
