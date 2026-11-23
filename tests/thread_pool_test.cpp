#include "cacheproxy/thread_pool.hpp"

#include <pthread.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <gtest/gtest.h>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

using namespace std::chrono_literals;
using cacheproxy::ThreadPool;

namespace {

// Ворота: задачи ждут, пока тест их не откроет.
class Gate {
  public:
    void wait() {
        std::unique_lock lock(m_);
        cv_.wait(lock, [this] { return open_; });
    }
    void open() {
        {
            const std::lock_guard lock(m_);
            open_ = true;
        }
        cv_.notify_all();
    }

  private:
    std::mutex m_;
    std::condition_variable cv_;
    bool open_ = false;
};

template <class Pred>
bool waitFor(Pred pred, std::chrono::milliseconds timeout = 3000ms) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!pred()) {
        if (std::chrono::steady_clock::now() > deadline) {
            return false;
        }
        std::this_thread::sleep_for(1ms);
    }
    return true;
}

}  // namespace

TEST(ThreadPool, RunsAllTasks) {
    ThreadPool pool(4, 100);
    std::atomic<int> done{0};
    for (int i = 0; i < 100; ++i) {
        ASSERT_TRUE(pool.trySubmit([&done] { ++done; }, [] {}));
    }
    EXPECT_TRUE(waitFor([&] { return done.load() == 100; }));
    pool.shutdown();
}

TEST(ThreadPool, RejectsWhenQueueFull) {
    // FR-1.3: не больше worker_threads соединений, остальные — в очереди accept_queue.
    ThreadPool pool(1, 2);
    Gate gate;
    std::atomic<int> started{0};
    ASSERT_TRUE(pool.trySubmit(
        [&] {
            ++started;
            gate.wait();
        },
        [] {}));
    ASSERT_TRUE(waitFor([&] { return started.load() == 1; }));
    EXPECT_EQ(pool.busy(), 1U);
    EXPECT_TRUE(pool.trySubmit([] {}, [] {}));
    EXPECT_TRUE(pool.trySubmit([] {}, [] {}));
    EXPECT_EQ(pool.queued(), 2U);
    EXPECT_FALSE(pool.trySubmit([] {}, [] {}));  // очередь заполнена → 503
    gate.open();
    EXPECT_TRUE(waitFor([&] { return pool.queued() == 0 && pool.busy() == 0; }));
    pool.shutdown();
}

TEST(ThreadPool, ZeroQueueMeansNoWaiting) {
    ThreadPool pool(1, 0);
    Gate gate;
    std::atomic<bool> started{false};
    ASSERT_TRUE(pool.trySubmit(
        [&] {
            started = true;
            gate.wait();
        },
        [] {}));
    ASSERT_TRUE(waitFor([&] { return started.load(); }));
    EXPECT_FALSE(pool.trySubmit([] {}, [] {}));
    gate.open();
    pool.shutdown();
}

TEST(ThreadPool, ExpiresTasksThatWaitedTooLong) {
    // FR-1.3: соединение ждёт поток не дольше 5 с, затем получает 503.
    ThreadPool pool(1, 10);
    Gate gate;
    std::atomic<bool> started{false};
    std::atomic<int> ran{0};
    std::atomic<int> expired{0};
    ASSERT_TRUE(pool.trySubmit(
        [&] {
            started = true;
            gate.wait();
        },
        [] {}));
    ASSERT_TRUE(waitFor([&] { return started.load(); }));
    for (int i = 0; i < 3; ++i) {
        ASSERT_TRUE(pool.trySubmit([&] { ++ran; }, [&] { ++expired; }));
    }
    EXPECT_EQ(pool.expireOlderThan(10s), 0U);
    std::this_thread::sleep_for(30ms);
    EXPECT_EQ(pool.expireOlderThan(20ms), 3U);
    EXPECT_EQ(expired.load(), 3);
    EXPECT_EQ(pool.queued(), 0U);
    gate.open();
    pool.shutdown();
    EXPECT_EQ(ran.load(), 0);
}

TEST(ThreadPool, WorkerExpiresStaleTaskOnDequeue) {
    ThreadPool pool(1, 10, 20ms);
    Gate gate;
    std::atomic<bool> started{false};
    std::atomic<int> ran{0};
    std::atomic<int> expired{0};
    ASSERT_TRUE(pool.trySubmit(
        [&] {
            started = true;
            gate.wait();
        },
        [] {}));
    ASSERT_TRUE(waitFor([&] { return started.load(); }));
    ASSERT_TRUE(pool.trySubmit([&] { ++ran; }, [&] { ++expired; }));
    std::this_thread::sleep_for(40ms);
    gate.open();
    EXPECT_TRUE(waitFor([&] { return expired.load() == 1; }));
    pool.shutdown();
    EXPECT_EQ(ran.load(), 0);
}

TEST(ThreadPool, ExceptionInTaskKeepsWorkerAlive) {
    // SRS 2.7: исключение закрывает только своё соединение.
    ThreadPool pool(1, 10);
    std::atomic<int> done{0};
    ASSERT_TRUE(pool.trySubmit([] { throw std::runtime_error("boom"); }, [] {}));
    ASSERT_TRUE(pool.trySubmit([&done] { ++done; }, [] {}));
    EXPECT_TRUE(waitFor([&] { return done.load() == 1; }));
    pool.shutdown();
}

TEST(ThreadPool, WorkersBlockSignals) {
    // Сигналы принимает только главный поток (SRS 2.7).
    ThreadPool pool(1, 1);
    std::atomic<int> blocked{-1};
    ASSERT_TRUE(pool.trySubmit(
        [&] {
            sigset_t set;
            sigemptyset(&set);
            pthread_sigmask(SIG_BLOCK, nullptr, &set);
            blocked = sigismember(&set, SIGTERM) && sigismember(&set, SIGHUP) &&
                              sigismember(&set, SIGUSR1)
                          ? 1
                          : 0;
        },
        [] {}));
    EXPECT_TRUE(waitFor([&] { return blocked.load() != -1; }));
    EXPECT_EQ(blocked.load(), 1);
    pool.shutdown();
}

#ifdef __linux__
TEST(ThreadPool, UsesRequestedStackSize) {
    // SRS 2.7: стек 256 КБ вместо 8 МБ по умолчанию.
    ThreadPool pool(1, 1);
    std::atomic<size_t> stack{0};
    ASSERT_TRUE(pool.trySubmit(
        [&] {
            pthread_attr_t attr;
            pthread_getattr_np(pthread_self(), &attr);
            size_t size = 0;
            pthread_attr_getstacksize(&attr, &size);
            pthread_attr_destroy(&attr);
            stack = size;
        },
        [] {}));
    EXPECT_TRUE(waitFor([&] { return stack.load() != 0; }));
    EXPECT_EQ(stack.load(), ThreadPool::kStackSize);
    pool.shutdown();
}
#endif

TEST(ThreadPool, ShutdownExpiresQueuedAndRejectsNew) {
    ThreadPool pool(1, 10);
    Gate gate;
    std::atomic<bool> started{false};
    std::atomic<int> expired{0};
    ASSERT_TRUE(pool.trySubmit(
        [&] {
            started = true;
            gate.wait();
        },
        [] {}));
    ASSERT_TRUE(waitFor([&] { return started.load(); }));
    ASSERT_TRUE(pool.trySubmit([] {}, [&] { ++expired; }));
    std::thread closer([&] {
        std::this_thread::sleep_for(20ms);
        gate.open();
    });
    pool.shutdown();
    closer.join();
    EXPECT_EQ(expired.load(), 1);
    EXPECT_FALSE(pool.trySubmit([] {}, [] {}));
}
