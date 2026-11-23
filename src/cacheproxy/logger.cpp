#include "cacheproxy/logger.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstdio>
#include <ctime>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace cacheproxy {
namespace {

constexpr mode_t kLogMode = 0640;

int openLog(const std::string& path) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, kLogMode);
    if (fd < 0) {
        const int e = errno;
        throw std::runtime_error(path +
                                 ": cannot open log file: " + std::generic_category().message(e));
    }
    return fd;
}

// Управляющие символы (и в журнале доступа — кавычка и обратная косая черта) заменяются
// на \xNN: строку журнала нельзя разорвать или подделать содержимым запроса.
std::string escape(std::string_view s, bool forQuotes) {
    constexpr std::string_view kHex = "0123456789abcdef";
    std::string out;
    out.reserve(s.size());
    for (const char ch : s) {
        const auto c = static_cast<unsigned char>(ch);
        if (c < 0x20 || c == 0x7F || (forQuotes && (c == '"' || c == '\\'))) {
            out.append("\\x");
            out.push_back(kHex[c >> 4]);
            out.push_back(kHex[c & 0x0F]);
        } else {
            out.push_back(ch);
        }
    }
    return out;
}

std::tm localTime(std::chrono::system_clock::time_point t) {
    const time_t tt = std::chrono::system_clock::to_time_t(t);
    std::tm tm{};
    localtime_r(&tt, &tm);
    return tm;
}

std::string strftimeString(const char* format, const std::tm& tm) {
    std::array<char, 64> buf{};
    const size_t n = std::strftime(buf.data(), buf.size(), format, &tm);
    return {buf.data(), n};
}

}  // namespace

std::string_view toString(CacheStatus status) {
    switch (status) {
        case CacheStatus::Hit:
            return "HIT";
        case CacheStatus::Miss:
            return "MISS";
        case CacheStatus::Blocked:
            return "BLOCKED";
        case CacheStatus::Tunnel:
            return "TUNNEL";
        case CacheStatus::Admin:
            return "ADMIN";
        case CacheStatus::Error:
            return "ERROR";
    }
    return "-";
}

Logger::~Logger() {
    if (accessFd_ >= 0) {
        ::close(accessFd_);
    }
    if (errorFd_ >= 0) {
        ::close(errorFd_);
    }
}

void Logger::open(const std::string& accessPath, const std::string& errorPath, LogLevel level) {
    const int a = openLog(accessPath);
    int e = -1;
    try {
        e = openLog(errorPath);
    } catch (...) {
        ::close(a);
        throw;
    }
    const std::lock_guard lock(mtx_);
    if (accessFd_ >= 0) {
        ::close(accessFd_);
    }
    if (errorFd_ >= 0) {
        ::close(errorFd_);
    }
    accessPath_ = accessPath;
    errorPath_ = errorPath;
    accessFd_ = a;
    errorFd_ = e;
    level_.store(level);
}

void Logger::reopen() {
    int a = -1;
    int e = -1;
    try {
        a = openLog(accessPath_);
        e = openLog(errorPath_);
    } catch (const std::exception& ex) {
        if (a >= 0) {
            ::close(a);
        }
        log(LogLevel::Error, std::string("cannot reopen logs: ") + ex.what());
        return;
    }
    {
        const std::lock_guard lock(mtx_);
        std::swap(accessFd_, a);
        std::swap(errorFd_, e);
    }
    // Старые дескрипторы закрываются после замены: строки не теряются (SRS 2.8).
    if (a >= 0) {
        ::close(a);
    }
    if (e >= 0) {
        ::close(e);
    }
}

std::string Logger::formatAccess(const AccessRecord& r) {
    std::string line;
    line.reserve(160 + r.requestLine.size());
    line.append(r.clientIp.empty() ? "-" : r.clientIp)
        .append(" - - [")
        .append(strftimeString("%d/%b/%Y:%H:%M:%S %z", localTime(r.time)))
        .append("] \"")
        .append(r.requestLine.empty() ? "-" : escape(r.requestLine, true))
        .append("\" ")
        .append(std::to_string(r.status))
        .append(" ")
        .append(std::to_string(r.bytesSent))
        .append(" ")
        .append(toString(r.cacheStatus))
        .append(" ")
        .append(std::to_string(r.durationMs))
        .append(" ")
        .append(std::to_string(r.bytesReceived));
    return line;
}

std::string Logger::formatError(std::chrono::system_clock::time_point time, LogLevel level,
                                std::string_view message) {
    const auto ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(time.time_since_epoch()) % 1000;
    const std::tm tm = localTime(time);
    std::array<char, 8> frac{};
    (void)std::snprintf(frac.data(), frac.size(), ".%03d", static_cast<int>(ms.count()));
    return strftimeString("%Y-%m-%dT%H:%M:%S", tm) + frac.data() + strftimeString("%z", tm) + " [" +
           std::string(toString(level)) + "] " + escape(message, false);
}

void Logger::log(LogLevel level, std::string_view message) {
    if (!enabled(level)) {
        return;
    }
    const std::string line = formatError(std::chrono::system_clock::now(), level, message) + "\n";
    const std::lock_guard lock(mtx_);
    writeLine(errorFd_ >= 0 ? errorFd_ : STDERR_FILENO, line);
}

void Logger::access(const AccessRecord& record) {
    const std::string line = formatAccess(record) + "\n";
    const std::lock_guard lock(mtx_);
    if (accessFd_ >= 0) {
        writeLine(accessFd_, line);
    }
}

void Logger::writeLine(int fd, const std::string& line) {
    size_t done = 0;
    while (done < line.size()) {
        const ssize_t n = ::write(fd, line.data() + done, line.size() - done);
        if (n > 0) {
            done += static_cast<size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        reportWriteError(n < 0 ? errno : EIO);
        return;
    }
}

void Logger::reportWriteError(int err) {
    // FR-6.2: ошибка записи журнала не останавливает обработку и выводится в stderr
    // не чаще раза в минуту. Вызывается под mtx_.
    const auto now = std::chrono::steady_clock::now();
    if (lastReport_.time_since_epoch().count() != 0 &&
        now - lastReport_ < std::chrono::minutes(1)) {
        return;
    }
    lastReport_ = now;
    const std::string msg =
        "cacheproxy: log write error: " + std::generic_category().message(err) + "\n";
    const ssize_t written = ::write(STDERR_FILENO, msg.data(), msg.size());
    (void)written;  // stderr недоступен — сообщить больше некуда
}

Logger& logger() {
    static Logger instance;
    return instance;
}

}  // namespace cacheproxy
