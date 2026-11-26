#pragma once
// Вспомогательные классы интеграционных тестов: тестовый целевой сервер, эхо-сервер для
// туннеля, прокси на свободном порту 127.0.0.1 и HTTP-клиент поверх Socket.

#include <arpa/inet.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "cacheproxy/body_reader.hpp"
#include "cacheproxy/cache_policy.hpp"
#include "cacheproxy/client_session.hpp"
#include "cacheproxy/http_parser.hpp"
#include "cacheproxy/logger.hpp"
#include "cacheproxy/lru_cache.hpp"
#include "cacheproxy/net_acl.hpp"
#include "cacheproxy/socket.hpp"
#include "cacheproxy/upstream_client.hpp"
#include "cacheproxy/url_filter.hpp"

namespace testsupport {

using namespace std::chrono_literals;
namespace fs = std::filesystem;

inline sockaddr_in loopback(uint16_t port) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    return a;
}

class TempDir {
  public:
    TempDir() {
        std::string tmpl = (fs::temp_directory_path() / "cacheproxy-it-XXXXXX").string();
        if (mkdtemp(tmpl.data()) == nullptr) {
            throw std::runtime_error("mkdtemp failed");
        }
        path_ = tmpl;
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path_, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    fs::path operator/(const char* name) const { return path_ / name; }

  private:
    fs::path path_;
};

inline std::string readFile(const fs::path& p) {
    std::ifstream in(p);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

// Ждёт выполнения условия (строка журнала доступа пишется после отправки ответа).
template <class Pred>
bool eventually(Pred pred, std::chrono::milliseconds timeout = 2000ms) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!pred()) {
        if (std::chrono::steady_clock::now() > deadline) {
            return false;
        }
        std::this_thread::sleep_for(5ms);
    }
    return true;
}

// Некоторые DNS (VPN с fake-IP, провайдеры с перехватом NXDOMAIN) отвечают адресом на любое
// имя. Тогда проверить «имя не разрешается» в этом окружении нельзя.
inline bool dnsAnswersNonexistentNames() {
    std::string error;
    return !cacheproxy::resolveIpv4("nonexistent.invalid", 80, error).empty();
}

inline size_t countLines(const std::string& s) {
    size_t n = 0;
    for (const char c : s) {
        n += c == '\n' ? 1 : 0;
    }
    return n;
}

// Принимает соединения в отдельном потоке и обслуживает каждое в своём потоке.
class ServerBase {
  public:
    ServerBase() { listener_.bind("127.0.0.1", 0, 128); }
    virtual ~ServerBase() = default;
    ServerBase(const ServerBase&) = delete;
    ServerBase& operator=(const ServerBase&) = delete;
    ServerBase(ServerBase&&) = delete;
    ServerBase& operator=(ServerBase&&) = delete;

    uint16_t port() const { return listener_.localPort(); }

  protected:
    void start() {
        acceptor_ = std::thread([this] {
            while (!stop_) {
                if (!listener_.waitAcceptable(20ms)) {
                    continue;
                }
                while (auto s = listener_.accept()) {
                    auto sp = std::make_shared<cacheproxy::Socket>(std::move(*s));
                    const std::lock_guard lock(workersMutex_);
                    workers_.emplace_back([this, sp] { serve(*sp); });
                }
            }
        });
    }
    void stop() {
        stop_ = true;
        if (acceptor_.joinable()) {
            acceptor_.join();
        }
        const std::lock_guard lock(workersMutex_);
        for (auto& w : workers_) {
            w.join();
        }
        workers_.clear();
    }
    virtual void serve(cacheproxy::Socket& s) = 0;
    bool stopping() const { return stop_; }

  private:
    cacheproxy::TcpListener listener_;
    std::atomic<bool> stop_{false};
    std::thread acceptor_;
    std::mutex workersMutex_;
    std::vector<std::thread> workers_;
};

struct RecordedRequest {
    cacheproxy::HttpRequest head;
    std::string body;
};

// Тестовый целевой сервер: записывает запросы и отвечает тем, что вернул обработчик.
// Ответ kHang — не отвечать до остановки сервера (проверка таймаутов).
class OriginServer : public ServerBase {
  public:
    using Handler = std::function<std::string(const RecordedRequest&)>;
    static constexpr const char* kHang = "__HANG__";

    explicit OriginServer(Handler handler) : handler_(std::move(handler)) { start(); }
    ~OriginServer() override { stop(); }
    OriginServer(const OriginServer&) = delete;
    OriginServer& operator=(const OriginServer&) = delete;
    OriginServer(OriginServer&&) = delete;
    OriginServer& operator=(OriginServer&&) = delete;

    std::vector<RecordedRequest> requests() const {
        const std::lock_guard lock(m_);
        return requests_;
    }
    size_t count() const {
        const std::lock_guard lock(m_);
        return requests_.size();
    }

  private:
    void serve(cacheproxy::Socket& s) override {
        s.setTimeout(3000ms);
        std::string buf;
        std::array<char, 16384> tmp{};
        cacheproxy::RequestParseResult parsed;
        while (true) {
            parsed = cacheproxy::parseRequestHead(buf);
            if (parsed.status != cacheproxy::ParseStatus::Incomplete) {
                break;
            }
            const auto r = s.read(tmp.data(), tmp.size());
            if (r.status != cacheproxy::IoStatus::Ok) {
                return;
            }
            buf.append(tmp.data(), r.bytes);
        }
        if (parsed.status != cacheproxy::ParseStatus::Complete) {
            (void)s.writeAll("HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\n\r\n");
            return;
        }
        buf.erase(0, parsed.consumed);
        RecordedRequest rec{parsed.request, {}};
        cacheproxy::BodyReader reader(s, buf, parsed.framing);
        std::string piece;
        while (reader.next(piece) == cacheproxy::BodyReader::Status::Data) {
            rec.body += piece;
        }
        {
            const std::lock_guard lock(m_);
            requests_.push_back(rec);
        }
        const std::string response = handler_(rec);
        if (response == kHang) {
            while (!stopping()) {
                std::this_thread::sleep_for(10ms);
            }
            return;
        }
        (void)s.writeAll(response);
    }

    Handler handler_;
    mutable std::mutex m_;
    std::vector<RecordedRequest> requests_;
};

// Эхо-сервер для проверки туннеля: возвращает всё полученное, на EOF — полузакрытие.
class EchoServer : public ServerBase {
  public:
    EchoServer() { start(); }
    ~EchoServer() override { stop(); }
    EchoServer(const EchoServer&) = delete;
    EchoServer& operator=(const EchoServer&) = delete;
    EchoServer(EchoServer&&) = delete;
    EchoServer& operator=(EchoServer&&) = delete;

  private:
    void serve(cacheproxy::Socket& s) override {
        s.setTimeout(3000ms);
        std::array<char, 4096> buf{};
        while (true) {
            const auto r = s.read(buf.data(), buf.size());
            if (r.status != cacheproxy::IoStatus::Ok) {
                break;
            }
            (void)s.writeAll(std::string_view(buf.data(), r.bytes));
        }
        s.shutdownWrite();
    }
};

// Прокси (ClientSession на каждое соединение) с собственными кешем, фильтром и журналами.
class ProxyHarness : public ServerBase {
  public:
    struct Options {
        std::string rules;
        cacheproxy::NetAcl denied;  // по умолчанию пусто: тестовые серверы на 127.0.0.1
        cacheproxy::SessionSettings settings = defaultSettings();
        uint64_t cacheBytes = 64ULL * 1024 * 1024;
        bool cacheSetCookie = false;
    };

    static cacheproxy::SessionSettings defaultSettings() {
        cacheproxy::SessionSettings s;
        s.connectTimeout = 1000ms;
        s.ioTimeout = 2000ms;
        s.keepaliveTimeout = 2000ms;
        s.tunnelIdleTimeout = std::chrono::seconds(10);
        s.connectPorts = {443};
        s.maxObjectBytes = 1024 * 1024;
        return s;
    }

    ProxyHarness() : ProxyHarness(Options{}) {}
    explicit ProxyHarness(Options o)
        : settings(std::move(o.settings)),
          cache(o.cacheBytes),
          policy(std::chrono::seconds(300), o.cacheSetCookie),
          denied(std::move(o.denied)),
          services{filter, cache, policy, denied, log} {
        filter.replace(cacheproxy::RuleSet::parse(o.rules, "rules"));
        log.open((dir_ / "access.log").string(), (dir_ / "error.log").string(),
                 cacheproxy::LogLevel::Info);
        start();
    }
    ~ProxyHarness() override { stop(); }
    ProxyHarness(const ProxyHarness&) = delete;
    ProxyHarness& operator=(const ProxyHarness&) = delete;
    ProxyHarness(ProxyHarness&&) = delete;
    ProxyHarness& operator=(ProxyHarness&&) = delete;

    std::string accessLog() const { return readFile(dir_ / "access.log"); }
    std::string errorLog() const { return readFile(dir_ / "error.log"); }

    cacheproxy::SessionSettings settings;
    cacheproxy::UrlFilter filter;
    cacheproxy::LruCache cache;
    cacheproxy::CachePolicy policy;
    cacheproxy::NetAcl denied;
    cacheproxy::Logger log;
    cacheproxy::ProxyServices services;

  private:
    void serve(cacheproxy::Socket& s) override {
        cacheproxy::ClientSession session(std::move(s), settings, services);
        session.run();
    }

    TempDir dir_;
};

// --------------------------------------------------------------------- HTTP-клиент

struct Response {
    bool ok = false;
    cacheproxy::HttpResponse head;
    std::string body;
};

inline cacheproxy::Socket connectTo(uint16_t port) {
    auto s = cacheproxy::Socket::connectTo(loopback(port), 2000ms);
    s.setTimeout(5000ms);
    return s;
}

// Читает один ответ (keepInterim — вернуть и 1xx). buf — непрочитанный остаток соединения.
inline Response readResponse(cacheproxy::Socket& s, std::string& buf, const char* method = "GET",
                             bool keepInterim = false) {
    Response out;
    std::array<char, 16384> tmp{};
    cacheproxy::ResponseParseResult parsed;
    while (true) {
        parsed = cacheproxy::parseResponseHead(buf);
        if (parsed.status == cacheproxy::ParseStatus::Error) {
            return out;
        }
        if (parsed.status == cacheproxy::ParseStatus::Complete) {
            if (parsed.response.status >= 100 && parsed.response.status < 200 && !keepInterim) {
                buf.erase(0, parsed.consumed);
                continue;
            }
            break;
        }
        const auto r = s.read(tmp.data(), tmp.size());
        if (r.status != cacheproxy::IoStatus::Ok) {
            return out;
        }
        buf.append(tmp.data(), r.bytes);
    }
    buf.erase(0, parsed.consumed);
    out.head = parsed.response;
    const auto framing = cacheproxy::responseBodyFraming(out.head, method);
    if (!framing.ok) {
        return out;
    }
    cacheproxy::BodyReader reader(s, buf, framing.framing);
    std::string piece;
    while (true) {
        const auto st = reader.next(piece);
        if (st == cacheproxy::BodyReader::Status::Done) {
            break;
        }
        if (st != cacheproxy::BodyReader::Status::Data) {
            return out;
        }
        out.body += piece;
    }
    out.ok = true;
    return out;
}

// Новое соединение с прокси, один запрос, один ответ.
inline Response request(uint16_t proxyPort, const std::string& raw, const char* method = "GET") {
    auto s = connectTo(proxyPort);
    if (s.writeAll(raw).status != cacheproxy::IoStatus::Ok) {
        return {};
    }
    std::string buf;
    return readResponse(s, buf, method);
}

inline std::string get(uint16_t originPort, const std::string& path,
                       const std::string& extraHeaders = "") {
    const std::string host = "127.0.0.1:" + std::to_string(originPort);
    return "GET http://" + host + path + " HTTP/1.1\r\nHost: " + host + "\r\n" + extraHeaders +
           "\r\n";
}

inline std::string httpResponse(int status, const std::string& headers, const std::string& body) {
    return "HTTP/1.1 " + std::to_string(status) + " " +
           std::string(cacheproxy::defaultReason(status)) + "\r\n" + headers +
           "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
}

}  // namespace testsupport
