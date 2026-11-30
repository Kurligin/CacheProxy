#include "cacheproxy/client_session.hpp"

#include <poll.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <exception>
#include <memory>
#include <string_view>
#include <utility>

#include "cacheproxy/body_reader.hpp"

namespace cacheproxy {
namespace {

using SteadyClock = std::chrono::steady_clock;

constexpr size_t kReadChunk = size_t{16} * 1024;
constexpr uint64_t kReserveStep = uint64_t{64} * 1024;  // шаг резерва памяти кеша
constexpr uint64_t kHeaderAllowance = uint64_t{4} * 1024;  // запас на заголовки записи

// FR-2.2: пересылаемые методы; остальные (кроме CONNECT) — 501.
bool isForwardedMethod(std::string_view m) {
    return m == "GET" || m == "HEAD" || m == "POST" || m == "PUT" || m == "DELETE" ||
           m == "OPTIONS" || m == "PATCH";
}

std::string hostHeader(const Url& url) {
    return url.port == url.defaultPort() ? url.host : url.host + ":" + std::to_string(url.port);
}

}  // namespace

// Состояние текущего запроса — для журнала доступа.
struct ClientSession::Exchange {
    SteadyClock::time_point start = SteadyClock::now();
    std::string requestLine;  // пусто — запрос не разобран
    int status = 0;
    uint64_t bytesSent = 0;
    uint64_t bytesReceived = 0;
    CacheStatus cacheStatus = CacheStatus::Miss;
    bool logged = false;
};

SessionSettings SessionSettings::fromConfig(const Config& c) {
    SessionSettings s;
    s.connectTimeout = c.connectTimeoutMs;
    s.ioTimeout = c.ioTimeoutMs;
    s.keepaliveTimeout = c.keepaliveTimeoutMs;
    s.tunnelIdleTimeout = c.tunnelIdleTimeoutSec;
    s.connectPorts = c.connectPorts;
    s.maxObjectBytes = c.maxObjectBytes;
    return s;
}

ClientSession::ClientSession(Socket client, const SessionSettings& settings,
                             ProxyServices& services)
    : client_(std::move(client)),
      settings_(settings),
      services_(services),
      clientIp_(client_.peerAddress()) {}

void ClientSession::run() {
    // Исключение закрывает только это соединение (SRS 2.7, NFR-5).
    try {
        serve();
    } catch (const std::exception& e) {
        services_.log.log(LogLevel::Error, clientIp_ + ": connection aborted: " + e.what());
    } catch (...) {
        services_.log.log(LogLevel::Error, clientIp_ + ": connection aborted: unknown exception");
    }
    // Сокет закрывается в деструкторе: ProxyServer успевает снять дескриптор с учёта до
    // закрытия, иначе при остановке можно было бы закрыть уже переиспользованный номер.
}

void ClientSession::serve() {
    bool waitingForNext = false;
    while (true) {
        RequestParseResult parsed;
        if (readRequestHead(waitingForNext, parsed) != HeadStatus::Ready) {
            return;
        }
        const HttpRequest& req = parsed.request;
        Exchange ex;
        ex.requestLine = req.method + " " + req.target + " " + std::string(toString(req.version));
        ex.bytesReceived = parsed.consumed;
        buffer_.erase(0, parsed.consumed);

        if (req.method == "CONNECT") {
            handleConnect(req, ex);
            return;
        }
        // FR-2.1: в Релизе 1 принимается только absolute-form (запрос к прокси).
        if (req.form != TargetForm::Absolute || !req.url.has_value()) {
            respondError(
                400, "request target must be an absolute URL (origin-form is not supported)", ex);
            return;
        }
        if (req.url->scheme != "http") {
            respondError(400, "only http:// URLs are forwarded; use CONNECT for HTTPS", ex);
            return;
        }
        if (!isForwardedMethod(req.method)) {
            respondError(501, "method " + req.method + " is not supported", ex);
            return;
        }
        if (!handleHttp(req, parsed.framing, ex) || settings_.keepaliveTimeout.count() == 0) {
            return;
        }
        waitingForNext = true;
    }
}

ClientSession::HeadStatus ClientSession::readRequestHead(bool waitingForNext,
                                                         RequestParseResult& parsed) {
    std::array<char, kReadChunk> buf{};
    while (true) {
        if (!buffer_.empty()) {
            parsed = parseRequestHead(buffer_);
            if (parsed.status == ParseStatus::Complete) {
                return HeadStatus::Ready;
            }
            if (parsed.status == ParseStatus::Error) {
                Exchange ex;
                ex.bytesReceived = buffer_.size();
                respondError(parsed.errorStatus, parsed.error, ex);
                return HeadStatus::Failed;
            }
        }
        const bool idle = buffer_.empty();
        // Простаивающее keep-alive соединение закрывается через keepalive_timeout_ms (FR-1.4).
        client_.setTimeout(idle && waitingForNext ? settings_.keepaliveTimeout
                                                  : settings_.ioTimeout);
        const auto r = client_.read(buf.data(), buf.size());
        if (r.status == IoStatus::Ok) {
            buffer_.append(buf.data(), r.bytes);
            continue;
        }
        if (idle) {
            return HeadStatus::Closed;  // клиент закрыл соединение или молчит — без ответа
        }
        if (r.status == IoStatus::Timeout) {
            // FR-1.5: ни одного байта за io_timeout_ms, ответ ещё не начат — 504.
            Exchange ex;
            ex.bytesReceived = buffer_.size();
            respondError(504, "timed out waiting for the request header", ex);
            return HeadStatus::Failed;
        }
        return HeadStatus::Closed;
    }
}

bool ClientSession::handleHttp(const HttpRequest& req, const BodyFraming& framing, Exchange& ex) {
    if (!req.url.has_value()) {
        respondError(400, "request target must be an absolute URL", ex);
        return false;
    }
    const Url& url = *req.url;

    // FR-4.2: правила проверяются до кеша и целевого сервера.
    if (const auto rule = services_.filter.match(url)) {
        respondBlocked(url.toString() + " matches rule '" + rule->toString() + "' (line " +
                           std::to_string(rule->line) + ")",
                       ex);
        return false;
    }

    const std::string key = cacheKey(url);
    const bool getOrHead = req.method == "GET" || req.method == "HEAD";
    if (getOrHead && !CachePolicy::bypassesCache(req)) {
        if (const auto entry = services_.cache.get(key)) {
            if (entry->isFresh(SteadyClock::now())) {
                return discardRequestBody(framing) && serveFromCache(req, *entry, ex) &&
                       req.keepAlive();
            }
            services_.cache.remove(key);  // FR-3.5: устаревшая запись удаляется
        }
    }

    // FR-2.5, FR-2.6: разрешение имени, проверка адреса назначения, соединение.
    const UpstreamClient upstreamClient(services_.deniedDest, settings_.connectTimeout,
                                        settings_.ioTimeout);
    UpstreamConnection up = upstreamClient.connect(url.host, url.port);
    if (up.error != UpstreamError::None) {
        respondUpstreamError(up, ex);
        return false;
    }

    // Запрос целевому серверу: origin-form, без hop-by-hop заголовков, с Via (FR-2.4),
    // одно соединение на запрос (FR-1.4).
    HttpRequest out = req;
    out.target = url.originForm();
    out.version = HttpVersion::Http11;
    const bool expectContinue = out.headers.hasToken("Expect", "100-continue");
    if (expectContinue) {
        out.headers.remove("Expect");  // FR-2.3: 100 Continue отвечает сам прокси
    }
    out.removeHopByHop();
    out.headers.remove("Content-Length");
    out.headers.remove("Transfer-Encoding");
    out.headers.set("Host", hostHeader(url));
    if (framing.kind == BodyKind::ContentLength) {
        out.headers.add("Content-Length", std::to_string(framing.length));
    } else if (framing.kind == BodyKind::Chunked) {
        out.headers.add("Transfer-Encoding", "chunked");
    }
    out.addVia();
    out.headers.set("Connection", "close");

    if (up.socket.writeAll(out.serializeHead()).status != IoStatus::Ok) {
        respondError(502, "cannot send request to " + up.address, ex);
        return false;
    }
    if (framing.kind != BodyKind::None) {
        if (expectContinue) {
            (void)client_.writeAll("HTTP/1.1 100 Continue\r\n\r\n");
        }
        if (!forwardRequestBody(up.socket, framing, ex)) {
            return false;
        }
    }

    // Заголовок ответа; промежуточные ответы 1xx пропускаются.
    std::string upBuffer;
    ResponseParseResult parsed;
    std::array<char, kReadChunk> buf{};
    while (true) {
        if (!upBuffer.empty()) {
            parsed = parseResponseHead(upBuffer);
            if (parsed.status == ParseStatus::Complete) {
                const int s = parsed.response.status;
                if (s >= 100 && s < 200 && s != 101) {
                    upBuffer.erase(0, parsed.consumed);
                    continue;
                }
                break;
            }
            if (parsed.status == ParseStatus::Error) {
                respondError(502, "invalid response from " + up.address + ": " + parsed.error, ex);
                return false;
            }
        }
        const auto r = up.socket.read(buf.data(), buf.size());
        if (r.status == IoStatus::Ok) {
            upBuffer.append(buf.data(), r.bytes);
            continue;
        }
        if (r.status == IoStatus::Timeout) {
            respondError(504, "no response from " + up.address + " within io_timeout_ms", ex);
        } else {
            respondError(502, up.address + " closed the connection without a response", ex);
        }
        return false;
    }
    upBuffer.erase(0, parsed.consumed);
    const HttpResponse& resp = parsed.response;
    const auto received = std::chrono::system_clock::now();
    if (resp.status == 101) {
        respondError(502, "unexpected 101 Switching Protocols from " + up.address, ex);
        return false;
    }
    const FramingResult fr = responseBodyFraming(resp, req.method);
    if (!fr.ok) {
        respondError(502, "invalid response framing from " + up.address + ": " + fr.error, ex);
        return false;
    }
    const BodyFraming rf = fr.framing;

    bool store = services_.policy.isCacheable(req, resp, received) &&
                 !(rf.kind == BodyKind::ContentLength && rf.length > settings_.maxObjectBytes);

    // Ответ клиенту: по частям, с X-Cache: MISS (FR-3.5). Тело неизвестной длины клиенту
    // HTTP/1.1 передаётся chunked, клиенту HTTP/1.0 — до закрытия соединения (FR-2.3).
    HttpResponse toClient = resp;
    toClient.version = HttpVersion::Http11;
    toClient.removeHopByHop();
    toClient.addVia();
    toClient.headers.set("X-Cache", "MISS");
    bool keep = req.keepAlive();
    bool chunkedToClient = false;
    if (rf.kind == BodyKind::ContentLength) {
        toClient.headers.remove("Transfer-Encoding");
        toClient.headers.set("Content-Length", std::to_string(rf.length));
    } else if (rf.kind == BodyKind::Chunked || rf.kind == BodyKind::UntilClose) {
        toClient.headers.remove("Content-Length");
        toClient.headers.remove("Transfer-Encoding");
        if (keep) {
            toClient.headers.add("Transfer-Encoding", "chunked");
            chunkedToClient = true;
        }
    }
    if (!keep) {
        toClient.headers.set("Connection", "close");
    }
    ex.status = resp.status;
    ex.cacheStatus = CacheStatus::Miss;
    const auto headResult = client_.writeAll(toClient.serializeHead());
    ex.bytesSent += headResult.bytes;
    if (headResult.status != IoStatus::Ok) {
        logAccess(ex);
        return false;
    }

    // Тело: передаётся клиенту по мере получения и, если ответ кешируется, накапливается
    // с резервом памяти из бюджета кеша (SRS 2.7).
    BodyReader reader(up.socket, upBuffer, rf);
    std::string piece;
    std::string stored;
    uint64_t reserved = 0;
    const auto dropStore = [&] {
        if (reserved > 0) {
            services_.cache.release(reserved);
            reserved = 0;
        }
        std::string().swap(stored);
        store = false;
    };
    while (true) {
        const auto st = reader.next(piece);
        if (st == BodyReader::Status::Done) {
            break;
        }
        if (st != BodyReader::Status::Data) {
            dropStore();
            services_.log.log(
                LogLevel::Warn,
                clientIp_ + ": response body from " + up.address +
                    (st == BodyReader::Status::Timeout ? " timed out" : " is incomplete") + ": " +
                    ex.requestLine);
            logAccess(ex);
            return false;  // ответ уже начат: соединение закрывается
        }
        if (store) {
            if (stored.size() + piece.size() > settings_.maxObjectBytes) {
                dropStore();
            } else {
                const uint64_t need = stored.size() + piece.size() + kHeaderAllowance;
                while (store && reserved < need) {
                    if (services_.cache.reserve(kReserveStep)) {
                        reserved += kReserveStep;
                    } else {
                        dropStore();  // резерв не получен — передаём без кеширования
                    }
                }
                if (store) {
                    stored += piece;
                }
            }
        }
        const auto w =
            chunkedToClient ? client_.writeAll(encodeChunk(piece)) : client_.writeAll(piece);
        ex.bytesSent += w.bytes;
        if (w.status != IoStatus::Ok) {
            dropStore();
            logAccess(ex);
            return false;
        }
    }
    if (chunkedToClient) {
        const auto w = client_.writeAll(kLastChunk);
        ex.bytesSent += w.bytes;
        if (w.status != IoStatus::Ok) {
            dropStore();
            logAccess(ex);
            return false;
        }
    }

    if (store) {
        // Via прокси в запись не сохраняется: его добавляет serveFromCache при выдаче.
        HttpResponse saved = resp;
        saved.removeHopByHop();
        saved.headers.remove("Content-Length");
        saved.headers.remove("Transfer-Encoding");
        saved.headers.remove("Age");
        auto entry = std::make_shared<CacheEntry>();
        entry->key = key;
        entry->status = resp.status;
        entry->reason = resp.reason;
        entry->headers = std::move(saved.headers);
        entry->body = std::move(stored);
        entry->storedAt = SteadyClock::now();
        entry->expiresAt = entry->storedAt + services_.policy.ttl(resp, received);
        entry->initialAge = CachePolicy::initialAge(resp);
        const uint64_t size = entry->size();
        if (size > reserved && !services_.cache.reserve(size - reserved)) {
            services_.cache.release(reserved);
        } else {
            if (size < reserved) {
                services_.cache.release(reserved - size);
            }
            services_.cache.put(key, std::move(entry));
        }
    }
    // FR-3.7: успешный POST/PUT/PATCH/DELETE делает запись для URL недействительной.
    if (CachePolicy::invalidates(req.method, resp.status)) {
        services_.cache.remove(key);
    }
    logAccess(ex);
    return keep;
}

bool ClientSession::serveFromCache(const HttpRequest& req, const CacheEntry& entry, Exchange& ex) {
    HttpResponse resp = entry.makeResponse(SteadyClock::now());
    resp.addVia();
    if (!req.keepAlive()) {
        resp.headers.set("Connection", "close");
    }
    ex.status = resp.status;
    ex.cacheStatus = CacheStatus::Hit;
    std::string data = resp.serializeHead();
    if (req.method != "HEAD") {
        data += entry.body;  // FR-3.1: HEAD получает заголовки записи GET без тела
    }
    const auto w = client_.writeAll(data);
    ex.bytesSent += w.bytes;
    logAccess(ex);
    return w.status == IoStatus::Ok;
}

bool ClientSession::forwardRequestBody(Socket& upstream, const BodyFraming& framing, Exchange& ex) {
    client_.setTimeout(settings_.ioTimeout);
    BodyReader reader(client_, buffer_, framing);
    std::string piece;
    while (true) {
        const auto st = reader.next(piece);
        if (st == BodyReader::Status::Done) {
            break;
        }
        if (st != BodyReader::Status::Data) {
            ex.bytesReceived += reader.wireBytes();
            if (st == BodyReader::Status::Timeout) {
                respondError(504, "timed out reading the request body", ex);
            } else if (st == BodyReader::Status::Malformed) {
                respondError(400, "malformed chunked request body", ex);
            }
            return false;  // Truncated: клиент ушёл, отвечать некому
        }
        const auto w = framing.kind == BodyKind::Chunked ? upstream.writeAll(encodeChunk(piece))
                                                         : upstream.writeAll(piece);
        if (w.status != IoStatus::Ok) {
            ex.bytesReceived += reader.wireBytes();
            respondError(502, "cannot send request body upstream", ex);
            return false;
        }
    }
    ex.bytesReceived += reader.wireBytes();
    if (framing.kind == BodyKind::Chunked && upstream.writeAll(kLastChunk).status != IoStatus::Ok) {
        respondError(502, "cannot send request body upstream", ex);
        return false;
    }
    return true;
}

bool ClientSession::discardRequestBody(const BodyFraming& framing) {
    if (framing.kind == BodyKind::None) {
        return true;
    }
    BodyReader reader(client_, buffer_, framing);
    std::string piece;
    while (true) {
        const auto st = reader.next(piece);
        if (st == BodyReader::Status::Done) {
            return true;
        }
        if (st != BodyReader::Status::Data) {
            return false;
        }
    }
}

void ClientSession::handleConnect(const HttpRequest& req, Exchange& ex) {
    if (!req.authority.has_value()) {
        respondError(400, "CONNECT target must be host:port", ex);
        return;
    }
    const HostPort& target = *req.authority;
    const auto& ports = settings_.connectPorts;
    // FR-2.7: порт → правила (FR-4.2) → адрес назначения (FR-2.6).
    if (std::find(ports.begin(), ports.end(), target.port) == ports.end()) {
        respondBlocked(
            "CONNECT to port " + std::to_string(target.port) + " is not allowed (connect_ports)",
            ex);
        return;
    }
    if (const auto rule = services_.filter.matchConnect(target)) {
        respondBlocked(target.toString() + " matches rule '" + rule->toString() + "' (line " +
                           std::to_string(rule->line) + ")",
                       ex);
        return;
    }
    const UpstreamClient upstreamClient(services_.deniedDest, settings_.connectTimeout,
                                        settings_.ioTimeout);
    UpstreamConnection up = upstreamClient.connect(target.host, target.port);
    if (up.error != UpstreamError::None) {
        respondUpstreamError(up, ex);
        return;
    }
    const auto w = client_.writeAll("HTTP/1.1 200 Connection Established\r\n\r\n");
    ex.bytesSent += w.bytes;
    ex.status = 200;
    ex.cacheStatus = CacheStatus::Tunnel;
    if (w.status == IoStatus::Ok) {
        client_.setTimeout(settings_.ioTimeout);
        tunnel(up.socket, ex);
    }
    logAccess(ex);  // FR-6.1: туннель — одна строка при закрытии, объём в обе стороны
}

void ClientSession::tunnel(Socket& upstream, Exchange& ex) {
    // Байты, пришедшие вслед за запросом CONNECT (например, начало TLS), — серверу.
    if (!buffer_.empty()) {
        const auto w = upstream.writeAll(buffer_);
        ex.bytesReceived += w.bytes;
        buffer_.clear();
        if (w.status != IoStatus::Ok) {
            return;
        }
    }
    std::array<char, kReadChunk> buf{};
    bool clientOpen = true;    // клиент ещё может присылать данные
    bool upstreamOpen = true;  // сервер ещё может присылать данные
    const auto idleMs = static_cast<int>(
        std::chrono::duration_cast<std::chrono::milliseconds>(settings_.tunnelIdleTimeout).count());
    while (clientOpen || upstreamOpen) {
        std::array<pollfd, 2> fds{};
        nfds_t n = 0;
        int clientIdx = -1;
        int upstreamIdx = -1;
        if (clientOpen) {
            fds[n] = pollfd{client_.fd(), POLLIN, 0};
            clientIdx = static_cast<int>(n++);
        }
        if (upstreamOpen) {
            fds[n] = pollfd{upstream.fd(), POLLIN, 0};
            upstreamIdx = static_cast<int>(n++);
        }
        const int rc = ::poll(fds.data(), n, idleMs);
        if (rc == 0) {
            services_.log.log(LogLevel::Debug,
                              clientIp_ + ": tunnel idle timeout: " + ex.requestLine);
            return;  // FR-2.7: нет данных дольше tunnel_idle_timeout_sec
        }
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            return;
        }
        // Чтение с одной стороны, запись в другую; EOF — полузакрытие другой стороны.
        const auto pump = [&buf](Socket& from, Socket& to, bool& open, uint64_t& counter) {
            const auto r = from.read(buf.data(), buf.size());
            if (r.status != IoStatus::Ok) {
                open = false;
                to.shutdownWrite();
                return r.status == IoStatus::Closed;
            }
            const auto w = to.writeAll(std::string_view(buf.data(), r.bytes));
            counter += w.bytes;
            return w.status == IoStatus::Ok;
        };
        constexpr short kReady = POLLIN | POLLHUP | POLLERR;
        if (clientIdx >= 0 && (fds[static_cast<size_t>(clientIdx)].revents & kReady) != 0 &&
            !pump(client_, upstream, clientOpen, ex.bytesReceived)) {
            return;
        }
        if (upstreamIdx >= 0 && (fds[static_cast<size_t>(upstreamIdx)].revents & kReady) != 0 &&
            !pump(upstream, client_, upstreamOpen, ex.bytesSent)) {
            return;
        }
    }
}

void ClientSession::sendSimpleResponse(int status, const std::string& body, Exchange& ex) {
    HttpResponse r;
    r.status = status;
    r.reason = std::string(defaultReason(status));
    r.headers.add("Content-Type", "text/plain; charset=utf-8");
    r.headers.add("Content-Length", std::to_string(body.size()));
    r.headers.add("Connection", "close");
    r.addVia();
    client_.setTimeout(settings_.ioTimeout);
    const auto w = client_.writeAll(r.serializeHead() + body);
    ex.status = status;
    ex.bytesSent += w.bytes;
}

void ClientSession::respondError(int status, const std::string& detail, Exchange& ex) {
    ex.cacheStatus = CacheStatus::Error;
    // FR-6.2: каждый ответ с ошибкой, сформированный прокси, — WARN, если виноват запрос
    // (4xx, 501), или ERROR при сбое связи с сервером (502, 503, 504).
    services_.log.log(
        status >= 502 ? LogLevel::Error : LogLevel::Warn,
        clientIp_ + ": " + std::to_string(status) + " " + std::string(defaultReason(status)) +
            ": " + (ex.requestLine.empty() ? std::string("-") : ex.requestLine) + ": " + detail);
    sendSimpleResponse(
        status,
        std::to_string(status) + " " + std::string(defaultReason(status)) + "\n" + detail + "\n",
        ex);
    logAccess(ex);
}

void ClientSession::respondBlocked(const std::string& detail, Exchange& ex) {
    ex.cacheStatus = CacheStatus::Blocked;
    sendSimpleResponse(403, "403 Forbidden\nAccess to this resource is denied by proxy policy.\n",
                       ex);
    services_.log.log(LogLevel::Debug, clientIp_ + ": blocked: " + detail);
    logAccess(ex);
}

void ClientSession::respondUpstreamError(const UpstreamConnection& up, Exchange& ex) {
    switch (up.error) {
        case UpstreamError::Denied:
            respondBlocked(up.detail, ex);  // FR-2.6
            return;
        case UpstreamError::Timeout:
            respondError(504, up.detail, ex);  // FR-1.5
            return;
        case UpstreamError::Resolve:
        case UpstreamError::Refused:
        case UpstreamError::None:
            respondError(502, up.detail, ex);  // FR-2.5
            return;
    }
}

void ClientSession::logAccess(Exchange& ex) {
    if (ex.logged) {
        return;
    }
    ex.logged = true;
    AccessRecord r;
    r.time = std::chrono::system_clock::now();
    r.clientIp = clientIp_;
    r.requestLine = ex.requestLine;
    r.status = ex.status;
    r.bytesSent = ex.bytesSent;
    r.bytesReceived = ex.bytesReceived;
    r.cacheStatus = ex.cacheStatus;
    r.durationMs = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(SteadyClock::now() - ex.start)
            .count());
    services_.log.access(r);
}

void sendServiceUnavailable(Socket& client, Logger& log, const std::string& reason) {
    const std::string body = "503 Service Unavailable\nThe proxy is overloaded, try again later.\n";
    HttpResponse r;
    r.status = 503;
    r.reason = "Service Unavailable";
    r.headers.add("Content-Type", "text/plain; charset=utf-8");
    r.headers.add("Content-Length", std::to_string(body.size()));
    r.headers.add("Connection", "close");
    r.headers.add("Retry-After", "5");
    client.setTimeout(std::chrono::milliseconds(1000));
    (void)client.writeAll(r.serializeHead() + body);
    log.log(LogLevel::Error, client.peerAddress() + ": 503 Service Unavailable: " + reason);
    client.close();
}

}  // namespace cacheproxy
