#pragma once

#include <netinet/in.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace cacheproxy {

// Ошибка сокета с кодом errno; timedOut() — истёк таймаут соединения.
class SocketError : public std::runtime_error {
  public:
    SocketError(const std::string& what, int code, bool timedOut = false);
    int code() const { return code_; }
    bool timedOut() const { return timedOut_; }

  private:
    int code_;
    bool timedOut_;
};

enum class IoStatus : uint8_t {
    Ok,      // передано bytes байт
    Closed,  // собеседник закрыл соединение (EOF при чтении, EPIPE / ECONNRESET)
    Timeout,  // за время таймаута не передано ни байта
    Error,
};

struct IoResult {
    IoStatus status = IoStatus::Ok;
    size_t bytes = 0;
    int error = 0;  // errno при Error
};

// RAII-обёртка над блокирующим TCP-сокетом с таймаутами (SRS 2.7, диаграмма классов).
// Копирование запрещено, перемещение разрешено. Запись не порождает SIGPIPE.
class Socket {
  public:
    Socket() = default;
    explicit Socket(int fd, sockaddr_in peer = {});
    ~Socket();
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    Socket(Socket&& other) noexcept;
    Socket& operator=(Socket&& other) noexcept;

    // Соединение с адресом не дольше timeout; SocketError при отказе или таймауте.
    static Socket connectTo(const sockaddr_in& addr, std::chrono::milliseconds timeout);

    bool valid() const { return fd_ >= 0; }
    int fd() const { return fd_; }
    const sockaddr_in& peer() const { return peer_; }
    std::string peerAddress() const;  // "a.b.c.d"

    // Таймаут одной операции чтения и записи (SO_RCVTIMEO / SO_SNDTIMEO); 0 — без таймаута.
    void setTimeout(std::chrono::milliseconds timeout);

    // Читает до n байт: Ok (bytes > 0), Closed (EOF), Timeout, Error.
    IoResult read(char* buf, size_t n);
    // Записывает всё; при ошибке bytes — сколько успели записать.
    IoResult writeAll(std::string_view data);

    void shutdownWrite();  // полузакрытие: собеседник получит EOF, чтение продолжается
    void shutdownBoth();  // будит поток, заблокированный в read/write на этом сокете
    void close();

  private:
    int fd_ = -1;
    sockaddr_in peer_{};
};

// Слушающий сокет: привязка, ожидание и приём соединений.
class TcpListener {
  public:
    TcpListener() = default;
    ~TcpListener();
    TcpListener(const TcpListener&) = delete;
    TcpListener& operator=(const TcpListener&) = delete;
    TcpListener(TcpListener&&) = delete;
    TcpListener& operator=(TcpListener&&) = delete;

    // SocketError: неверный адрес, порт занят, нет прав и т. п.
    void bind(const std::string& address, uint16_t port, int backlog);

    // Ждёт входящее соединение не дольше timeout (poll); false — таймаут или прерывание.
    bool waitAcceptable(std::chrono::milliseconds timeout) const;

    // Принимает соединение без блокировки; nullopt — соединений нет.
    std::optional<Socket> accept();

    uint16_t localPort() const;
    void close();

  private:
    int fd_ = -1;
};

}  // namespace cacheproxy
