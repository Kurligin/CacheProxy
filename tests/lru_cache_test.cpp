#include "cacheproxy/lru_cache.hpp"

#include <atomic>
#include <chrono>
#include <gtest/gtest.h>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "cacheproxy/cache.hpp"

using namespace std::chrono_literals;
using cacheproxy::CacheEntry;
using cacheproxy::LruCache;
using SteadyClock = std::chrono::steady_clock;

namespace {

std::shared_ptr<CacheEntry> entry(const std::string& key, size_t bodySize,
                                  std::chrono::seconds ttl = 60s) {
    auto e = std::make_shared<CacheEntry>();
    e->key = key;
    e->status = 200;
    e->reason = "OK";
    e->headers.add("Content-Type", "text/plain");
    e->body.assign(bodySize, 'x');
    e->storedAt = SteadyClock::now();
    e->expiresAt = e->storedAt + ttl;
    return e;
}

// Резервирует место под запись и кладёт её в кеш, как это делает обработчик соединения.
bool store(LruCache& cache, const std::shared_ptr<CacheEntry>& e) {
    if (!cache.reserve(e->size())) {
        return false;
    }
    cache.put(e->key, e);
    return true;
}

}  // namespace

TEST(CacheEntry, SizeCountsKeyHeadersBodyAndOverhead) {
    const auto e = entry("http://h/a", 1000);
    EXPECT_GT(e->size(), 1000U + e->key.size());
    EXPECT_LT(e->size(), 1000U + 1024U);
}

TEST(CacheEntry, FreshnessAndAge) {
    auto e = entry("k", 1, 60s);
    e->initialAge = 5s;
    EXPECT_TRUE(e->isFresh(e->storedAt + 59s));
    EXPECT_FALSE(e->isFresh(e->storedAt + 60s));
    EXPECT_EQ(e->currentAge(e->storedAt + 10s), 15s);
}

TEST(CacheEntry, MakesHitResponse) {
    // FR-3.5: свежая запись отдаётся с заголовками Age и X-Cache: HIT.
    auto e = entry("k", 5);
    e->headers.add("Content-Length", "999");  // лишний — будет заменён фактической длиной
    const auto r = e->makeResponse(e->storedAt + 3s);
    EXPECT_EQ(r.status, 200);
    EXPECT_EQ(r.headers.get("Age"), "3");
    EXPECT_EQ(r.headers.get("X-Cache"), "HIT");
    EXPECT_EQ(r.headers.get("Content-Length"), "5");
    EXPECT_EQ(r.headers.count("Content-Length"), 1U);
}

TEST(LruCache, PutGetRemove) {
    LruCache cache(1 << 20);
    const auto e = entry("http://h/a", 100);
    ASSERT_TRUE(store(cache, e));
    EXPECT_EQ(cache.entries(), 1U);
    EXPECT_EQ(cache.usedBytes(), e->size());
    const auto got = cache.get("http://h/a");
    ASSERT_NE(got, nullptr);
    EXPECT_EQ(got->body.size(), 100U);
    EXPECT_EQ(cache.get("http://h/missing"), nullptr);
    EXPECT_TRUE(cache.remove("http://h/a"));
    EXPECT_FALSE(cache.remove("http://h/a"));
    EXPECT_EQ(cache.entries(), 0U);
    EXPECT_EQ(cache.usedBytes(), 0U);
}

TEST(LruCache, EvictsLeastRecentlyUsed) {
    const auto probe = entry("http://h/0", 1000);
    LruCache cache(probe->size() * 3);  // помещается ровно три записи
    std::vector<std::shared_ptr<CacheEntry>> items;
    for (int i = 0; i < 3; ++i) {
        items.push_back(entry("http://h/" + std::to_string(i), 1000));
        ASSERT_TRUE(store(cache, items.back()));
    }
    ASSERT_NE(cache.get("http://h/0"), nullptr);  // 0 становится самым свежим
    ASSERT_TRUE(store(cache, entry("http://h/3", 1000)));
    EXPECT_EQ(cache.entries(), 3U);
    EXPECT_NE(cache.get("http://h/0"), nullptr);
    EXPECT_EQ(cache.get("http://h/1"), nullptr);  // вытеснен
    EXPECT_NE(cache.get("http://h/2"), nullptr);
    EXPECT_NE(cache.get("http://h/3"), nullptr);
    EXPECT_LE(cache.usedBytes(), cache.maxBytes());
}

TEST(LruCache, ReserveFailsWhenLargerThanCache) {
    LruCache cache(10000);
    EXPECT_FALSE(cache.reserve(10001));
    EXPECT_TRUE(cache.reserve(10000));
    EXPECT_FALSE(cache.reserve(1));  // всё занято резервом, вытеснять нечего
    cache.release(10000);
    EXPECT_EQ(cache.usedBytes(), 0U);
    EXPECT_TRUE(cache.reserve(1));
}

TEST(LruCache, ReservationEvictsEntries) {
    const auto probe = entry("http://h/x", 1000);
    LruCache cache(probe->size() * 2);
    ASSERT_TRUE(store(cache, entry("http://h/a", 1000)));
    ASSERT_TRUE(store(cache, entry("http://h/b", 1000)));
    // Резерв под новый ответ вытесняет старые записи (SRS, раздел 2.7).
    EXPECT_TRUE(cache.reserve(probe->size() + 10));
    EXPECT_EQ(cache.entries(), 0U);
}

TEST(LruCache, ReplacingKeyFreesOldEntry) {
    LruCache cache(1 << 20);
    const auto a = entry("http://h/a", 100);
    const auto b = entry("http://h/a", 500);
    ASSERT_TRUE(store(cache, a));
    ASSERT_TRUE(store(cache, b));
    EXPECT_EQ(cache.entries(), 1U);
    EXPECT_EQ(cache.usedBytes(), b->size());
    EXPECT_EQ(cache.get("http://h/a")->body.size(), 500U);
}

TEST(LruCache, ReaderKeepsEvictedEntryAlive) {
    // get() возвращает shared_ptr: тело передаётся клиенту без мьютекса, даже если
    // запись тем временем вытеснена.
    const auto probe = entry("http://h/x", 1000);
    LruCache cache(probe->size());
    ASSERT_TRUE(store(cache, entry("http://h/a", 1000)));
    const auto held = cache.get("http://h/a");
    ASSERT_TRUE(store(cache, entry("http://h/b", 1000)));
    EXPECT_EQ(cache.get("http://h/a"), nullptr);
    EXPECT_EQ(held->body.size(), 1000U);
}

TEST(LruCache, ReleaseNeverUnderflows) {
    LruCache cache(1000);
    ASSERT_TRUE(cache.reserve(100));
    cache.release(500);
    EXPECT_EQ(cache.usedBytes(), 0U);
}

TEST(LruCache, ConcurrentAccessKeepsAccounting) {
    // Ключи одной длины (http://h/10 … http://h/59), чтобы все записи были одного размера.
    const auto probe = entry("http://h/10", 200);
    LruCache cache(probe->size() * 20);
    std::atomic<int> stored{0};
    std::vector<std::thread> threads;
    threads.reserve(8);
    for (int t = 0; t < 8; ++t) {
        threads.emplace_back([&cache, &stored, t] {
            for (int i = 0; i < 2000; ++i) {
                const std::string key = "http://h/" + std::to_string(10 + (i * 7 + t) % 50);
                if (i % 3 == 0) {
                    if (store(cache, entry(key, 200))) {
                        ++stored;
                    }
                } else if (i % 11 == 0) {
                    cache.remove(key);
                } else if (const auto e = cache.get(key)) {
                    EXPECT_EQ(e->key, key);
                }
            }
        });
    }
    for (auto& th : threads) {
        th.join();
    }
    EXPECT_GT(stored.load(), 0);
    EXPECT_LE(cache.entries(), 20U);
    EXPECT_EQ(cache.usedBytes(), cache.entries() * probe->size());
}
