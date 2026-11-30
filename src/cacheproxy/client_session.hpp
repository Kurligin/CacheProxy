#pragma once

#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

#include "cacheproxy/cache.hpp"
#include "cacheproxy/cache_policy.hpp"
#include "cacheproxy/config.hpp"
#include "cacheproxy/http_parser.hpp"
#include "cacheproxy/logger.hpp"
#include "cacheproxy/net_acl.hpp"
#include "cacheproxy/socket.hpp"
#include "cacheproxy/upstream_client.hpp"
#include "cacheproxy/url_filter.hpp"

namespace cacheproxy {

// Параметры обработки соединения (выборка из Config).
struct SessionSettings {
    std::chrono::milliseconds connectTimeout{5000};
    std::chrono::milliseconds ioTimeout{15000};
    std::chrono::milliseconds keepaliveTimeout{5000};
    std::chrono::seconds tunnelIdleTimeout{60};
    std::vector<uint16_t> connectPorts{443};
    uint64_t maxObjectBytes = 10ULL * 1024 * 1024;

    static SessionSettings fromConfig(const Config& config);
};

// Общие для всех соединений компоненты (принадлежат ProxyServer).
struct ProxyServices {
    UrlFilter& filter;
    ICache& cache;
    const CachePolicy& policy;
    const NetAcl& deniedDest;
    Logger& log;
};

// Обработка одного клиентского соединения в одном рабочем потоке (SRS 2.7, UC-1, UC-2):
// цикл keep-alive, разбор запроса, фильтр, кеш, пересылка целевому серверу с передачей
// ответа по частям, туннель CONNECT, ответы с ошибками и журнал доступа.
class ClientSession {
  public:
    ClientSession(Socket client, const SessionSettings& settings, ProxyServices& services);

    // Обслуживает соединение до закрытия. Исключения перехватываются и журналируются.
    void run();

  private:
    struct Exchange;  // состояние текущего запроса для журнала

    enum class HeadStatus : uint8_t { Ready, Closed, Failed };

    void serve();
    HeadStatus readRequestHead(bool waitingForNext, RequestParseResult& parsed);
    bool handleHttp(const HttpRequest& request, const BodyFraming& framing, Exchange& ex);
    void handleConnect(const HttpRequest& request, Exchange& ex);
    bool serveFromCache(const HttpRequest& request, const CacheEntry& entry, Exchange& ex);
    bool forwardRequestBody(Socket& upstream, const BodyFraming& framing, Exchange& ex);
    bool discardRequestBody(const BodyFraming& framing);
    void tunnel(Socket& upstream, Exchange& ex);

    void respondError(int status, const std::string& detail, Exchange& ex);
    void respondBlocked(const std::string& detail, Exchange& ex);
    void respondUpstreamError(const UpstreamConnection& up, Exchange& ex);
    void sendSimpleResponse(int status, const std::string& body, Exchange& ex);
    void logAccess(Exchange& ex);

    Socket client_;
    const SessionSettings& settings_;
    ProxyServices& services_;
    std::string clientIp_;
    std::string buffer_;  // принятые от клиента, но ещё не обработанные байты
};

// Ответ 503 при переполнении очереди пула (FR-1.3): отправляется до разбора запроса,
// пишется только в журнал ошибок (SRS 3.8).
void sendServiceUnavailable(Socket& client, Logger& log, const std::string& reason);

}  // namespace cacheproxy
