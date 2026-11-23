#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>

#include "cacheproxy/log_level.hpp"

namespace cacheproxy {

// Статус запроса в журнале доступа (FR-6.1).
enum class CacheStatus : uint8_t {
    Hit,      // ответ из кеша
    Miss,     // ответ от целевого сервера
    Blocked,  // 403 по правилам, адресу назначения или порту CONNECT
    Tunnel,  // туннель CONNECT
    Admin,   // служебный запрос (Релиз 2)
    Error,   // ответ с ошибкой, сформированный прокси
};

std::string_view toString(CacheStatus status);

// Одна строка журнала доступа.
struct AccessRecord {
    std::chrono::system_clock::time_point time = std::chrono::system_clock::now();
    std::string clientIp;
    std::string requestLine;  // пусто — запрос не разобран, пишется "-"
    int status = 0;           // код ответа клиенту
    uint64_t bytesSent = 0;  // байт клиенту (для туннеля — от сервера к клиенту)
    uint64_t bytesReceived = 0;  // байт от клиента (для туннеля — от клиента к серверу)
    CacheStatus cacheStatus = CacheStatus::Miss;
    uint64_t durationMs = 0;
};

// Журналы доступа и ошибок (FR-6.1 – FR-6.3, диаграмма классов).
//
// Файлы открываются в режиме дозаписи с правами 0640; каждая строка записывается одним
// вызовом write() под мьютексом. По reopen() (SIGUSR1 от logrotate) файлы открываются заново.
// Ошибка записи не прерывает работу и сообщается в stderr не чаще раза в минуту.
// До open() записи журнала ошибок идут в stderr.
class Logger {
  public:
    Logger() = default;
    ~Logger();
    Logger(const Logger&) = delete;
    Logger& operator=(const Logger&) = delete;
    Logger(Logger&&) = delete;
    Logger& operator=(Logger&&) = delete;

    // std::runtime_error, если файл не открывается (каталог не существует, нет прав).
    void open(const std::string& accessPath, const std::string& errorPath, LogLevel level);

    // Закрывает и открывает файлы заново. При ошибке остаются прежние дескрипторы.
    void reopen();

    void setLevel(LogLevel level) { level_.store(level); }
    LogLevel level() const { return level_.load(); }
    bool enabled(LogLevel level) const { return level >= level_.load(); }

    void log(LogLevel level, std::string_view message);
    void access(const AccessRecord& record);

    // Формат журнала доступа — Common Log Format и дополнительные поля:
    // ip - - [время] "запрос" код байт_клиенту статус мс байт_от_клиента
    static std::string formatAccess(const AccessRecord& record);
    static std::string formatError(std::chrono::system_clock::time_point time, LogLevel level,
                                   std::string_view message);

  private:
    void writeLine(int fd, const std::string& line);
    void reportWriteError(int err);

    std::string accessPath_;
    std::string errorPath_;
    int accessFd_ = -1;
    int errorFd_ = -1;
    std::atomic<LogLevel> level_{LogLevel::Info};
    std::mutex mtx_;
    std::chrono::steady_clock::time_point lastReport_{};
};

// Журнал процесса (одиночка по диаграмме классов).
Logger& logger();

}  // namespace cacheproxy
