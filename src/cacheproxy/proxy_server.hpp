#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <unordered_set>

#include "cacheproxy/cache_policy.hpp"
#include "cacheproxy/client_session.hpp"
#include "cacheproxy/config.hpp"
#include "cacheproxy/logger.hpp"
#include "cacheproxy/lru_cache.hpp"
#include "cacheproxy/net_acl.hpp"
#include "cacheproxy/socket.hpp"
#include "cacheproxy/thread_pool.hpp"
#include "cacheproxy/url_filter.hpp"

namespace cacheproxy {

// Точка входа сервера (диаграмма классов): владеет компонентами, принимает соединения,
// обрабатывает сигналы и останавливается.
//
// Главный поток ждёт соединений через poll() с таймаутом 1 с и в каждом цикле проверяет
// флаги сигналов (обработчики только выставляют флаги) и снимает с очереди пула соединения,
// ждущие дольше 5 с (503). Соединение с адреса вне client_allow закрывается без ответа
// с записью WARN (FR-1.2). Сигналы (FR-5.3, Релиз 1): SIGTERM / SIGINT — остановка с кодом 0,
// активные соединения закрываются сразу; SIGUSR1 — переоткрыть журналы (FR-6.3);
// SIGHUP — запись WARN, процесс продолжает работу (перечитывание — Релиз 2).
class ProxyServer {
  public:
    struct Options {
        // Только для тестов: другой список запрещённых адресов назначения
        // (по умолчанию — makeDeniedDestinations(block_private_dest, адреса сервера)).
        std::optional<NetAcl> deniedDestOverride;
    };

    ProxyServer(const Config& config, UrlFilter& filter, Logger& log, Options options = {});
    ~ProxyServer();
    ProxyServer(const ProxyServer&) = delete;
    ProxyServer& operator=(const ProxyServer&) = delete;
    ProxyServer(ProxyServer&&) = delete;
    ProxyServer& operator=(ProxyServer&&) = delete;

    // Привязывается к listen_address:listen_port (SocketError при неудаче).
    void bind();

    // Обработчики SIGTERM, SIGINT, SIGHUP, SIGUSR1 и игнорирование SIGPIPE.
    static void installSignalHandlers();

    // Цикл приёма соединений до остановки. Возвращает код завершения (0).
    int run();

    void requestStop() { stop_.store(true); }
    uint16_t port() const { return listener_.localPort(); }
    const ICache& cache() const { return cache_; }

  private:
    void acceptConnections();
    void handleSignals();
    void closeActiveConnections();

    Config config_;
    UrlFilter& filter_;
    Logger& log_;
    LruCache cache_;
    CachePolicy policy_;
    NetAcl clients_;
    NetAcl deniedDest_;
    SessionSettings settings_;
    ProxyServices services_;
    TcpListener listener_;
    ThreadPool pool_;
    std::atomic<bool> stop_{false};

    std::mutex activeMutex_;
    std::unordered_set<int> active_;  // дескрипторы обслуживаемых соединений
};

}  // namespace cacheproxy
