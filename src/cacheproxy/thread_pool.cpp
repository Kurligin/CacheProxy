#include "cacheproxy/thread_pool.hpp"

#include <csignal>
#include <exception>
#include <string>
#include <system_error>
#include <utility>

#include "cacheproxy/logger.hpp"

namespace cacheproxy {

ThreadPool::ThreadPool(size_t workers, size_t maxQueue, std::chrono::milliseconds maxWait)
    : maxQueue_(maxQueue), maxWait_(maxWait) {
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, kStackSize);

    // Потоки наследуют маску сигналов: блокируем всё на время создания, сигналы
    // будет принимать только главный поток (SRS 2.7).
    sigset_t all;
    sigset_t old;
    sigfillset(&all);
    pthread_sigmask(SIG_SETMASK, &all, &old);

    threads_.reserve(workers);
    int rc = 0;
    for (size_t i = 0; i < workers; ++i) {
        pthread_t t{};
        rc = pthread_create(&t, &attr, &ThreadPool::threadMain, this);
        if (rc != 0) {
            break;
        }
        threads_.push_back(t);
    }
    pthread_sigmask(SIG_SETMASK, &old, nullptr);
    pthread_attr_destroy(&attr);

    if (rc != 0) {
        shutdown();
        throw std::system_error(rc, std::generic_category(),
                                "cannot create worker thread " +
                                    std::to_string(threads_.size() + 1) + " of " +
                                    std::to_string(workers));
    }
}

ThreadPool::~ThreadPool() { shutdown(); }

void* ThreadPool::threadMain(void* self) {
    static_cast<ThreadPool*>(self)->workerLoop();
    return nullptr;
}

void ThreadPool::runSafely(const Task& task) {
    if (!task) {
        return;
    }
    // Исключение закрывает только своё соединение (SRS 2.7): поток продолжает работу.
    try {
        task();
    } catch (const std::exception& e) {
        logger().log(LogLevel::Error, std::string("unhandled exception in worker: ") + e.what());
    } catch (...) {
        logger().log(LogLevel::Error, "unhandled non-standard exception in worker");
    }
}

void ThreadPool::workerLoop() {
    while (true) {
        Item item;
        {
            std::unique_lock lock(mtx_);
            cv_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
            if (queue_.empty()) {
                return;  // stopping_
            }
            item = std::move(queue_.front());
            queue_.pop_front();
            ++busy_;
        }
        const bool expired = std::chrono::steady_clock::now() - item.enqueued > maxWait_;
        runSafely(expired ? item.onExpired : item.run);
        {
            const std::lock_guard lock(mtx_);
            --busy_;
        }
    }
}

bool ThreadPool::trySubmit(Task run, Task onExpired) {
    {
        const std::lock_guard lock(mtx_);
        if (stopping_) {
            return false;
        }
        // Задачи сначала занимают свободные потоки, затем — места в очереди.
        const size_t idle = threads_.size() - busy_;
        if (queue_.size() >= idle + maxQueue_) {
            return false;
        }
        queue_.push_back(
            Item{std::move(run), std::move(onExpired), std::chrono::steady_clock::now()});
    }
    cv_.notify_one();
    return true;
}

size_t ThreadPool::expireOlderThan(std::chrono::milliseconds age) {
    std::vector<Item> expired;
    {
        const std::lock_guard lock(mtx_);
        const auto limit = std::chrono::steady_clock::now() - age;
        // Очередь упорядочена по времени постановки: старые задачи — в начале.
        while (!queue_.empty() && queue_.front().enqueued < limit) {
            expired.push_back(std::move(queue_.front()));
            queue_.pop_front();
        }
    }
    for (const auto& item : expired) {
        runSafely(item.onExpired);
    }
    return expired.size();
}

size_t ThreadPool::busy() const {
    const std::lock_guard lock(mtx_);
    return busy_;
}

size_t ThreadPool::queued() const {
    const std::lock_guard lock(mtx_);
    return queue_.size();
}

void ThreadPool::shutdown() {
    std::deque<Item> pending;
    {
        const std::lock_guard lock(mtx_);
        if (joined_) {
            return;
        }
        stopping_ = true;
        pending.swap(queue_);
    }
    cv_.notify_all();
    for (const auto& item : pending) {
        runSafely(item.onExpired);
    }
    for (const pthread_t t : threads_) {
        pthread_join(t, nullptr);
    }
    const std::lock_guard lock(mtx_);
    joined_ = true;
}

}  // namespace cacheproxy
