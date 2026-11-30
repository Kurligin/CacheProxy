#pragma once

#include <pthread.h>

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <mutex>
#include <vector>

// Санитайзерам нужен больший стек, чем рабочему потоку в Release.
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define CACHEPROXY_SANITIZED 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define CACHEPROXY_SANITIZED 1
#endif
#endif

namespace cacheproxy {

// Пул рабочих потоков с ограниченной очередью (SRS 2.7, FR-1.3).
//
// Поток обслуживает одно соединение целиком, поэтому одновременно обслуживается не больше
// workers соединений. Остальные ждут в очереди длиной maxQueue не дольше maxWait: при
// переполнении trySubmit() возвращает false (приёмник отвечает 503), а задача, прождавшая
// дольше maxWait, вместо run выполняет onExpired (тоже 503). Потоки создаются через
// pthread_create со стеком kStackSize и с заблокированными сигналами. Исключение в задаче
// перехватывается и не останавливает поток.
class ThreadPool {
  public:
    using Task = std::function<void()>;

#ifdef CACHEPROXY_SANITIZED
    static constexpr size_t kStackSize = size_t{1024} * 1024;
#else
    static constexpr size_t kStackSize = size_t{256} * 1024;
#endif

    ThreadPool(size_t workers, size_t maxQueue,
               std::chrono::milliseconds maxWait = std::chrono::seconds(5));
    ~ThreadPool();
    ThreadPool(const ThreadPool&) = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;
    ThreadPool(ThreadPool&&) = delete;
    ThreadPool& operator=(ThreadPool&&) = delete;

    // false — свободных потоков нет и очередь заполнена, либо пул остановлен.
    bool trySubmit(Task run, Task onExpired);

    // Снимает с очереди задачи, ждущие дольше age, и вызывает их onExpired в текущем потоке.
    // Вызывается главным потоком раз в секунду. Возвращает число таких задач.
    size_t expireOlderThan(std::chrono::milliseconds age);

    size_t busy() const;    // потоков, выполняющих задачу
    size_t queued() const;  // задач в очереди
    size_t size() const { return threads_.size(); }

    // Прекращает приём задач, вызывает onExpired у ожидающих и ждёт завершения потоков.
    // Задачи, которые уже выполняются, должен завершить их владелец (например, закрыв сокет).
    void shutdown();

  private:
    struct Item {
        Task run;
        Task onExpired;
        std::chrono::steady_clock::time_point enqueued;
    };

    static void* threadMain(void* self);
    void workerLoop();
    static void runSafely(const Task& task);

    const size_t maxQueue_;
    const std::chrono::milliseconds maxWait_;
    std::vector<pthread_t> threads_;
    mutable std::mutex mtx_;
    std::condition_variable cv_;
    std::deque<Item> queue_;
    size_t busy_ = 0;
    bool stopping_ = false;
    bool joined_ = false;
};

}  // namespace cacheproxy
