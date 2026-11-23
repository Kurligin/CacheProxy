#include "cacheproxy/proxy_server.hpp"

#include <sys/socket.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <memory>
#include <string>
#include <utility>

#include "cacheproxy/build_info.hpp"
#include "cacheproxy/upstream_client.hpp"

namespace cacheproxy {
namespace {

// Обработчик сигнала только выставляет флаг; действие выполняет главный цикл. Флаги —
// lock-free atomic: их можно менять в обработчике сигнала (C++17, [support.signal]) и
// безопасно читать из другого потока, если сигнал доставлен не главному потоку.
std::atomic<int> gStopSignal{0};
std::atomic<int> gReopenSignal{0};
std::atomic<int> gHupSignal{0};
static_assert(std::atomic<int>::is_always_lock_free, "signal flags must be lock-free");

extern "C" void onSignal(int sig) {
    switch (sig) {
        case SIGTERM:
        case SIGINT:
            gStopSignal = sig;
            break;
        case SIGUSR1:
            gReopenSignal = 1;
            break;
        case SIGHUP:
            gHupSignal = 1;
            break;
        default:
            break;
    }
}

constexpr auto kAcceptPoll = std::chrono::milliseconds(1000);
constexpr auto kMaxQueueWait = std::chrono::seconds(5);  // FR-1.3
constexpr int kListenBacklog = 1024;

}  // namespace

ProxyServer::ProxyServer(const Config& config, UrlFilter& filter, Logger& log, Options options)
    : config_(config),
      filter_(filter),
      log_(log),
      cache_(config.cacheMaxBytes),
      policy_(config.defaultTtlSec, config.cacheSetCookie),
      clients_(NetAcl::parse(config.clientAllow)),
      deniedDest_(options.deniedDestOverride
                      ? std::move(*options.deniedDestOverride)
                      : makeDeniedDestinations(config.blockPrivateDest, localIpv4Addresses())),
      settings_(SessionSettings::fromConfig(config)),
      services_{filter_, cache_, policy_, deniedDest_, log_},
      pool_(config.workerThreads, config.acceptQueue, kMaxQueueWait) {}

ProxyServer::~ProxyServer() {
    closeActiveConnections();
    pool_.shutdown();
}

void ProxyServer::bind() {
    listener_.bind(config_.listenAddress, config_.listenPort, kListenBacklog);
}

void ProxyServer::installSignalHandlers() {
    gStopSignal = 0;
    gReopenSignal = 0;
    gHupSignal = 0;
    struct sigaction sa {};
    sa.sa_handler = &onSignal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;  // без SA_RESTART: poll() прерывается и цикл сразу видит флаг
    for (const int sig : {SIGTERM, SIGINT, SIGHUP, SIGUSR1}) {
        sigaction(sig, &sa, nullptr);
    }
    // Запись в закрытый клиентом сокет — ошибка только этого соединения (SRS 2.7).
    struct sigaction ignore {};
    ignore.sa_handler = SIG_IGN;
    sigemptyset(&ignore.sa_mask);
    sigaction(SIGPIPE, &ignore, nullptr);
}

int ProxyServer::run() {
    log_.log(LogLevel::Info, versionString() + " listening on " + config_.listenAddress + ":" +
                                 std::to_string(port()) + ", " +
                                 std::to_string(config_.workerThreads) + " worker threads, " +
                                 std::to_string(filter_.size()) + " filter rules");
    while (!stop_.load() && gStopSignal == 0) {
        handleSignals();
        pool_.expireOlderThan(kMaxQueueWait);
        if (listener_.waitAcceptable(kAcceptPoll)) {
            acceptConnections();
        }
    }
    handleSignals();
    const int sig = gStopSignal;
    log_.log(LogLevel::Info, std::string("stopping") +
                                 (sig != 0 ? " on signal " + std::to_string(sig) : std::string()));
    listener_.close();
    // Релиз 1: по SIGTERM соединения закрываются сразу (плавная остановка — FR-5.4, Релиз 2).
    closeActiveConnections();
    pool_.shutdown();
    log_.log(LogLevel::Info, "stopped");
    return 0;
}

void ProxyServer::handleSignals() {
    if (gReopenSignal != 0) {
        gReopenSignal = 0;
        log_.reopen();
        log_.log(LogLevel::Info, "log files reopened (SIGUSR1)");
    }
    if (gHupSignal != 0) {
        gHupSignal = 0;
        log_.log(LogLevel::Warn,
                 "SIGHUP ignored: reloading configuration is not supported in this release; "
                 "use systemctl restart cacheproxy");
    }
}

void ProxyServer::acceptConnections() {
    while (auto accepted = listener_.accept()) {
        auto client = std::make_shared<Socket>(std::move(*accepted));
        // FR-1.2: только подсети client_allow; остальным — закрытие без ответа.
        if (!clients_.allows(client->peer().sin_addr)) {
            log_.log(LogLevel::Warn, "connection from " + client->peerAddress() +
                                         " rejected: address is not in client_allow");
            continue;
        }
        const auto run = [this, client] {
            const int fd = client->fd();
            {
                const std::lock_guard lock(activeMutex_);
                active_.insert(fd);
            }
            {
                ClientSession session(std::move(*client), settings_, services_);
                {
                    // Остановка, начавшаяся до регистрации, не должна пропустить соединение.
                    const std::lock_guard lock(activeMutex_);
                    if (stop_.load() || gStopSignal != 0) {
                        active_.erase(fd);
                        return;
                    }
                }
                session.run();
                const std::lock_guard lock(activeMutex_);
                active_.erase(fd);
            }  // сокет закрывается здесь, уже снятый с учёта
        };
        const auto expired = [this, client] {
            sendServiceUnavailable(*client, log_, "waited for a worker thread longer than 5 s");
        };
        if (!pool_.trySubmit(run, expired)) {
            sendServiceUnavailable(*client, log_,
                                   "all worker threads are busy and accept_queue is full");
        }
    }
}

void ProxyServer::closeActiveConnections() {
    const std::lock_guard lock(activeMutex_);
    for (const int fd : active_) {
        ::shutdown(fd, SHUT_RDWR);  // будит поток, заблокированный в чтении или записи
    }
}

}  // namespace cacheproxy
