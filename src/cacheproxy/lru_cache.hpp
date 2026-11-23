#pragma once

#include <cstdint>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

#include "cacheproxy/cache.hpp"

namespace cacheproxy {

// Потокобезопасный кеш в памяти с вытеснением LRU (FR-3.6): хеш-таблица + двусвязный список.
// Используется обычный мьютекс, так как get() переносит запись в начало списка.
// usedBytes() = объём записей + текущие резервы, не больше maxBytes().
class LruCache : public ICache {
  public:
    explicit LruCache(uint64_t maxBytes);

    std::shared_ptr<const CacheEntry> get(const std::string& key) override;
    void put(const std::string& key, std::shared_ptr<const CacheEntry> entry) override;
    bool remove(const std::string& key) override;
    bool reserve(uint64_t bytes) override;
    void release(uint64_t bytes) override;
    size_t entries() const override;
    uint64_t usedBytes() const override;
    uint64_t maxBytes() const { return maxBytes_; }

  private:
    struct Item {
        std::string key;
        std::shared_ptr<const CacheEntry> entry;
        uint64_t size;
    };
    using List = std::list<Item>;

    void eraseLocked(List::iterator it);
    // Вытесняет записи с конца списка, пока не освободится need байт или список не опустеет.
    void evictLocked(uint64_t need);

    const uint64_t maxBytes_;
    mutable std::mutex mtx_;
    List lru_;  // начало — самые недавно использованные
    std::unordered_map<std::string, List::iterator> index_;
    uint64_t usedBytes_ = 0;
};

}  // namespace cacheproxy
