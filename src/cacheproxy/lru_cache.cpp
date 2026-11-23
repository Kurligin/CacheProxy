#include "cacheproxy/lru_cache.hpp"

#include <algorithm>
#include <utility>

namespace cacheproxy {

// ------------------------------------------------------------------ CacheEntry

std::chrono::seconds CacheEntry::currentAge(SteadyClock::time_point now) const {
    const auto stored = now > storedAt ? now - storedAt : SteadyClock::duration::zero();
    return initialAge + std::chrono::duration_cast<std::chrono::seconds>(stored);
}

HttpResponse CacheEntry::makeResponse(SteadyClock::time_point now) const {
    HttpResponse r;
    r.status = status;
    r.reason = reason.empty() ? std::string(defaultReason(status)) : reason;
    r.headers = headers;
    r.headers.remove("Content-Length");
    r.headers.remove("Transfer-Encoding");
    r.headers.set("Age", std::to_string(currentAge(now).count()));
    r.headers.set("X-Cache", "HIT");
    r.headers.add("Content-Length", std::to_string(body.size()));
    return r;
}

uint64_t CacheEntry::size() const {
    // Служебные данные: сама структура, узел списка и хеш-таблицы, копия ключа в индексе.
    constexpr uint64_t kOverhead = sizeof(CacheEntry) + 128;
    constexpr uint64_t kPerField = 32;
    uint64_t n = kOverhead + 2 * key.size() + reason.size() + body.size();
    for (const auto& f : headers.fields()) {
        n += f.name.size() + f.value.size() + kPerField;
    }
    return n;
}

// ------------------------------------------------------------------ LruCache

LruCache::LruCache(uint64_t maxBytes) : maxBytes_(maxBytes) {}

std::shared_ptr<const CacheEntry> LruCache::get(const std::string& key) {
    const std::lock_guard lock(mtx_);
    const auto it = index_.find(key);
    if (it == index_.end()) {
        return nullptr;
    }
    lru_.splice(lru_.begin(), lru_, it->second);  // итераторы списка остаются валидными
    return it->second->entry;
}

void LruCache::put(const std::string& key, std::shared_ptr<const CacheEntry> entry) {
    const uint64_t size = entry->size();
    const std::lock_guard lock(mtx_);
    if (const auto it = index_.find(key); it != index_.end()) {
        eraseLocked(it->second);
    }
    // Объём записи уже учтён резервом; usedBytes_ не меняется.
    lru_.push_front(Item{key, std::move(entry), size});
    index_.emplace(key, lru_.begin());
}

bool LruCache::remove(const std::string& key) {
    const std::lock_guard lock(mtx_);
    const auto it = index_.find(key);
    if (it == index_.end()) {
        return false;
    }
    eraseLocked(it->second);
    return true;
}

bool LruCache::reserve(uint64_t bytes) {
    const std::lock_guard lock(mtx_);
    if (bytes > maxBytes_) {
        return false;
    }
    if (usedBytes_ + bytes > maxBytes_) {
        evictLocked(usedBytes_ + bytes - maxBytes_);
    }
    if (usedBytes_ + bytes > maxBytes_) {
        return false;  // остальное место занято резервами других соединений
    }
    usedBytes_ += bytes;
    return true;
}

void LruCache::release(uint64_t bytes) {
    const std::lock_guard lock(mtx_);
    usedBytes_ -= std::min(bytes, usedBytes_);
}

size_t LruCache::entries() const {
    const std::lock_guard lock(mtx_);
    return index_.size();
}

uint64_t LruCache::usedBytes() const {
    const std::lock_guard lock(mtx_);
    return usedBytes_;
}

void LruCache::eraseLocked(List::iterator it) {
    usedBytes_ -= std::min(it->size, usedBytes_);
    index_.erase(it->key);
    lru_.erase(it);
}

void LruCache::evictLocked(uint64_t need) {
    uint64_t freed = 0;
    while (freed < need && !lru_.empty()) {
        freed += lru_.back().size;
        eraseLocked(std::prev(lru_.end()));
    }
}

}  // namespace cacheproxy
