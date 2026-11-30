#include "cacheproxy/http_parser.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <optional>
#include <utility>
#include <vector>

namespace cacheproxy {
namespace {

constexpr size_t kMaxChunkLine = 4096;
constexpr size_t kMaxTrailerBytes = size_t{64} * 1024;

// Разбор общей части заголовка: поиск строк, лимиты, разбор полей.
struct HeadError {
    int status;  // 400 / 414 / 431
    std::string text;
};

struct Head {
    std::string_view startLine;
    HttpHeaders headers;
    size_t consumed = 0;
};

// Значение поля: VCHAR, obs-text, SP, HTAB. Запрещены CR, LF, NUL и прочие управляющие.
bool isValidFieldValue(std::string_view v) {
    for (const char ch : v) {
        const auto c = static_cast<unsigned char>(ch);
        if ((c < 0x20 && c != '\t') || c == 0x7F) {
            return false;
        }
    }
    return true;
}

std::string_view trimOws(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) {
        s.remove_suffix(1);
    }
    return s;
}

// Находит конец строки, начинающейся с pos. Возвращает позицию '\n' или npos.
// Строка обязана заканчиваться CRLF: голый LF — ошибка (возвращается через bareLf).
size_t findLineEnd(std::string_view buf, size_t pos, bool& bareLf) {
    const size_t nl = buf.find('\n', pos);
    bareLf = nl != std::string_view::npos && (nl == pos || buf[nl - 1] != '\r');
    return nl;
}

// Incomplete — std::nullopt и err пустой; Error — nullopt и err заполнен.
std::optional<Head> parseHead(std::string_view buf, const ParseLimits& limits, int startLineStatus,
                              std::optional<HeadError>& err) {
    size_t pos = 0;
    // RFC 9112, 2.2: пустые строки перед стартовой строкой игнорируются.
    while (buf.substr(pos, 2) == "\r\n") {
        pos += 2;
        if (pos > limits.maxStartLine) {
            err = HeadError{400, "too many empty lines before start line"};
            return std::nullopt;
        }
    }
    bool bareLf = false;
    size_t nl = findLineEnd(buf, pos, bareLf);
    if (nl == std::string_view::npos) {
        if (buf.size() - pos > limits.maxStartLine + 1) {
            err = HeadError{startLineStatus, "start line is longer than " +
                                                 std::to_string(limits.maxStartLine) + " bytes"};
        }
        return std::nullopt;
    }
    if (bareLf) {
        err = HeadError{400, "line terminated by bare LF"};
        return std::nullopt;
    }
    Head head;
    head.startLine = buf.substr(pos, nl - 1 - pos);
    if (head.startLine.size() > limits.maxStartLine) {
        err = HeadError{startLineStatus, "start line is longer than " +
                                             std::to_string(limits.maxStartLine) + " bytes"};
        return std::nullopt;
    }

    const size_t headersStart = nl + 1;
    pos = headersStart;
    while (true) {
        nl = findLineEnd(buf, pos, bareLf);
        if (nl == std::string_view::npos) {
            if (buf.size() - headersStart > limits.maxHeaderBytes) {
                err = HeadError{431, "header section is larger than " +
                                         std::to_string(limits.maxHeaderBytes) + " bytes"};
            }
            return std::nullopt;
        }
        if (bareLf) {
            err = HeadError{400, "line terminated by bare LF"};
            return std::nullopt;
        }
        if (nl + 1 - headersStart > limits.maxHeaderBytes + 2) {
            err = HeadError{431, "header section is larger than " +
                                     std::to_string(limits.maxHeaderBytes) + " bytes"};
            return std::nullopt;
        }
        const std::string_view line = buf.substr(pos, nl - 1 - pos);
        pos = nl + 1;
        if (line.empty()) {
            break;
        }
        if (head.headers.size() >= limits.maxHeaderCount) {
            err = HeadError{
                431, "more than " + std::to_string(limits.maxHeaderCount) + " header fields"};
            return std::nullopt;
        }
        if (line.front() == ' ' || line.front() == '\t') {
            err = HeadError{400, "obsolete line folding in header"};
            return std::nullopt;
        }
        const size_t colon = line.find(':');
        const std::string_view name = line.substr(0, colon);
        if (colon == std::string_view::npos || !isToken(name)) {
            err =
                HeadError{400, "malformed header field '" + std::string(line.substr(0, 64)) + "'"};
            return std::nullopt;
        }
        const std::string_view value = trimOws(line.substr(colon + 1));
        if (!isValidFieldValue(value)) {
            err = HeadError{400, "invalid characters in header '" + std::string(name) + "'"};
            return std::nullopt;
        }
        head.headers.add(std::string(name), std::string(value));
    }
    head.consumed = pos;
    return head;
}

std::optional<HttpVersion> parseVersion(std::string_view s) {
    if (s == "HTTP/1.1") {
        return HttpVersion::Http11;
    }
    if (s == "HTTP/1.0") {
        return HttpVersion::Http10;
    }
    return std::nullopt;
}

// Content-Length: одно или несколько полей, каждое — список одинаковых десятичных чисел.
// Пусто — nullopt без ошибки; различающиеся или неверные значения — ошибка.
std::optional<uint64_t> parseContentLength(const HttpHeaders& headers, std::string& error) {
    const auto fields = headers.getAll("Content-Length");
    if (fields.empty()) {
        return std::nullopt;
    }
    std::optional<uint64_t> length;
    for (const auto field : fields) {
        size_t start = 0;
        while (true) {
            const size_t comma = field.find(',', start);
            const std::string_view item = trimOws(field.substr(start, comma - start));
            uint64_t v = 0;
            const char* end = item.data() + item.size();
            const auto [ptr, ec] = std::from_chars(item.data(), end, v);
            if (item.empty() || ec != std::errc{} || ptr != end) {
                error = "invalid Content-Length '" + std::string(field) + "'";
                return std::nullopt;
            }
            if (length && *length != v) {
                error = "conflicting Content-Length values";
                return std::nullopt;
            }
            length = v;
            if (comma == std::string_view::npos) {
                break;
            }
            start = comma + 1;
        }
    }
    return length;
}

// Последнее кодирование в Transfer-Encoding — chunked, и chunked встречается один раз.
bool isChunkedFinal(const std::vector<std::string>& codings) {
    if (codings.empty() || !iequals(codings.back(), "chunked")) {
        return false;
    }
    for (size_t i = 0; i + 1 < codings.size(); ++i) {
        if (iequals(codings[i], "chunked")) {
            return false;
        }
    }
    return true;
}

bool hasForbiddenTargetChars(std::string_view s) {
    for (const char ch : s) {
        const auto c = static_cast<unsigned char>(ch);
        if (c <= 0x20 || c == 0x7F) {
            return true;
        }
    }
    return false;
}

}  // namespace

RequestParseResult parseRequestHead(std::string_view buf, const ParseLimits& limits) {
    RequestParseResult r;
    std::optional<HeadError> err;
    auto head = parseHead(buf, limits, 414, err);
    const auto fail = [&r](int status, std::string text) {
        r.status = ParseStatus::Error;
        r.errorStatus = status;
        r.error = std::move(text);
        return r;
    };
    if (!head) {
        if (err) {
            return fail(err->status, err->text);
        }
        return r;  // Incomplete
    }

    // request-line = method SP request-target SP HTTP-version
    const std::string_view line = head->startLine;
    const size_t sp1 = line.find(' ');
    const size_t sp2 = sp1 == std::string_view::npos ? sp1 : line.find(' ', sp1 + 1);
    if (sp2 == std::string_view::npos || line.find(' ', sp2 + 1) != std::string_view::npos) {
        return fail(400, "malformed request line");
    }
    const std::string_view method = line.substr(0, sp1);
    const std::string_view target = line.substr(sp1 + 1, sp2 - sp1 - 1);
    const auto version = parseVersion(line.substr(sp2 + 1));
    if (!isToken(method)) {
        return fail(400, "invalid method");
    }
    if (!version) {
        return fail(400, "unsupported HTTP version");
    }
    if (target.empty() || hasForbiddenTargetChars(target)) {
        return fail(400, "invalid request target");
    }

    HttpRequest& req = r.request;
    req.method = std::string(method);
    req.target = std::string(target);
    req.version = *version;
    req.headers = std::move(head->headers);

    if (method == "CONNECT") {
        req.form = TargetForm::Authority;
        req.authority = parseAuthority(target);
        if (!req.authority) {
            return fail(400, "CONNECT target must be host:port");
        }
    } else if (target == "*") {
        req.form = TargetForm::Asterisk;
    } else if (target.front() == '/') {
        req.form = TargetForm::Origin;
    } else {
        req.form = TargetForm::Absolute;
        req.url = Url::parse(target);
        if (!req.url) {
            return fail(400, "invalid absolute URL in request target");
        }
    }

    const size_t hosts = req.headers.count("Host");
    if (hosts > 1 || (hosts == 0 && req.version == HttpVersion::Http11)) {
        return fail(400, hosts > 1 ? "multiple Host headers" : "missing Host header");
    }

    // Границы тела запроса (RFC 9112, 6.3) и защита от request smuggling (NFR-9).
    const bool hasTe = req.headers.has("Transfer-Encoding");
    const bool hasCl = req.headers.has("Content-Length");
    if (hasTe && hasCl) {
        return fail(400, "both Content-Length and Transfer-Encoding present");
    }
    if (hasTe) {
        if (req.version == HttpVersion::Http10) {
            return fail(400, "Transfer-Encoding in HTTP/1.0 request");
        }
        if (!isChunkedFinal(req.headers.listValues("Transfer-Encoding"))) {
            return fail(400, "unsupported Transfer-Encoding");
        }
        r.framing.kind = BodyKind::Chunked;
    } else if (hasCl) {
        std::string clError;
        const auto length = parseContentLength(req.headers, clError);
        if (!length) {
            return fail(400, clError);
        }
        r.framing.kind = BodyKind::ContentLength;
        r.framing.length = *length;
    }

    r.status = ParseStatus::Complete;
    r.consumed = head->consumed;
    return r;
}

ResponseParseResult parseResponseHead(std::string_view buf, const ParseLimits& limits) {
    ResponseParseResult r;
    std::optional<HeadError> err;
    auto head = parseHead(buf, limits, 502, err);
    const auto fail = [&r](std::string text) {
        r.status = ParseStatus::Error;
        r.error = std::move(text);
        return r;
    };
    if (!head) {
        if (err) {
            return fail(err->text);
        }
        return r;
    }

    // status-line = HTTP-version SP status-code SP [ reason-phrase ]
    const std::string_view line = head->startLine;
    const auto version = parseVersion(line.substr(0, 8));
    if (!version || line.size() < 12 || line[8] != ' ') {
        return fail("malformed status line");
    }
    const std::string_view code = line.substr(9, 3);
    int status = 0;
    const auto [ptr, ec] = std::from_chars(code.data(), code.data() + 3, status);
    if (ec != std::errc{} || ptr != code.data() + 3 || status < 100 || status > 599 ||
        (line.size() > 12 && line[12] != ' ')) {
        return fail("malformed status code");
    }
    const std::string_view reason = line.size() > 13 ? line.substr(13) : std::string_view{};
    if (!isValidFieldValue(reason)) {
        return fail("invalid reason phrase");
    }

    HttpResponse& resp = r.response;
    resp.version = *version;
    resp.status = status;
    resp.reason = std::string(reason);
    resp.headers = std::move(head->headers);
    r.status = ParseStatus::Complete;
    r.consumed = head->consumed;
    return r;
}

FramingResult responseBodyFraming(const HttpResponse& response, std::string_view requestMethod) {
    FramingResult f;
    const int s = response.status;
    if (requestMethod == "HEAD" || (s >= 100 && s < 200) || s == 204 || s == 304) {
        return f;  // без тела
    }
    if (response.headers.has("Transfer-Encoding")) {
        // Transfer-Encoding важнее Content-Length; без chunked в конце — до закрытия.
        f.framing.kind = isChunkedFinal(response.headers.listValues("Transfer-Encoding"))
                             ? BodyKind::Chunked
                             : BodyKind::UntilClose;
        return f;
    }
    if (response.headers.has("Content-Length")) {
        std::string error;
        const auto length = parseContentLength(response.headers, error);
        if (!length) {
            f.ok = false;
            f.error = error;
            return f;
        }
        f.framing.kind = BodyKind::ContentLength;
        f.framing.length = *length;
        return f;
    }
    f.framing.kind = BodyKind::UntilClose;
    return f;
}

// ---------------------------------------------------------------- ChunkedDecoder

bool ChunkedDecoder::finishSizeLine(std::string& error) {
    // chunk-size [ BWS ";" chunk-ext ] — размер в hex, не больше 16 цифр.
    size_t digits = 0;
    uint64_t size = 0;
    while (digits < line_.size()) {
        const char c = line_[digits];
        int v = -1;
        if (c >= '0' && c <= '9') {
            v = c - '0';
        } else if (c >= 'a' && c <= 'f') {
            v = c - 'a' + 10;
        } else if (c >= 'A' && c <= 'F') {
            v = c - 'A' + 10;
        }
        if (v < 0) {
            break;
        }
        if (digits == 16) {
            error = "chunk size is too large";
            return false;
        }
        size = size * 16 + static_cast<uint64_t>(v);
        ++digits;
    }
    if (digits == 0) {
        error = "invalid chunk size";
        return false;
    }
    std::string_view rest = std::string_view(line_).substr(digits);
    while (!rest.empty() && (rest.front() == ' ' || rest.front() == '\t')) {
        rest.remove_prefix(1);
    }
    if (!rest.empty() && rest.front() != ';') {
        error = "invalid characters after chunk size";
        return false;
    }
    if (!isValidFieldValue(rest)) {
        error = "invalid chunk extension";
        return false;
    }
    remaining_ = size;
    state_ = size == 0 ? State::Trailer : State::Data;
    return true;
}

bool ChunkedDecoder::finishTrailerLine(std::string& error) {
    if (line_.empty()) {
        state_ = State::Done;
        return true;
    }
    const size_t colon = line_.find(':');
    if (colon == std::string::npos || !isToken(std::string_view(line_).substr(0, colon)) ||
        !isValidFieldValue(std::string_view(line_).substr(colon + 1))) {
        error = "malformed trailer field";
        return false;
    }
    return true;
}

ChunkedDecoder::Result ChunkedDecoder::feed(std::string_view in, std::string* out) {
    Result r;
    size_t i = 0;
    const auto fail = [&](std::string text) {
        state_ = State::Error;
        r.error = true;
        r.errorText = std::move(text);
        r.consumed = i;
        return r;
    };
    while (i < in.size() && state_ != State::Done) {
        switch (state_) {
            case State::SizeLine:
            case State::Trailer: {
                const char c = in[i++];
                if (state_ == State::Trailer && ++trailerBytes_ > kMaxTrailerBytes) {
                    return fail("trailer section is too large");
                }
                if (c == '\n') {
                    if (line_.empty() || line_.back() != '\r') {
                        return fail("line terminated by bare LF");
                    }
                    line_.pop_back();
                    std::string error;
                    const bool ok = state_ == State::SizeLine ? finishSizeLine(error)
                                                              : finishTrailerLine(error);
                    if (!ok) {
                        return fail(error);
                    }
                    line_.clear();
                } else {
                    if (!line_.empty() && line_.back() == '\r') {
                        return fail("bare CR in chunked framing");
                    }
                    line_.push_back(c);
                    if (line_.size() > kMaxChunkLine) {
                        return fail("chunk line is too long");
                    }
                }
                break;
            }
            case State::Data: {
                const size_t n = static_cast<size_t>(std::min<uint64_t>(remaining_, in.size() - i));
                if (out != nullptr) {
                    out->append(in.substr(i, n));
                }
                i += n;
                remaining_ -= n;
                if (remaining_ == 0) {
                    state_ = State::DataCrlf;
                }
                break;
            }
            case State::DataCrlf: {
                // Ровно CRLF после данных куска; первый байт проверяется, затем второй.
                const char c = in[i++];
                if (line_.empty()) {
                    if (c != '\r') {
                        return fail("missing CRLF after chunk data");
                    }
                    line_.push_back(c);
                } else {
                    line_.clear();
                    if (c != '\n') {
                        return fail("missing CRLF after chunk data");
                    }
                    state_ = State::SizeLine;
                }
                break;
            }
            case State::Done:
                break;
            case State::Error:
                return fail("decoder is in error state");
        }
    }
    r.consumed = i;
    return r;
}

std::string encodeChunk(std::string_view data) {
    if (data.empty()) {
        return {};
    }
    std::array<char, 16> hex{};
    const auto [end, ec] = std::to_chars(hex.data(), hex.data() + hex.size(), data.size(), 16);
    (void)ec;
    std::string out(hex.data(), end);
    out.append("\r\n").append(data).append("\r\n");
    return out;
}

}  // namespace cacheproxy
