#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include "cacheproxy/http_headers.hpp"
#include "cacheproxy/http_message.hpp"

namespace cacheproxy {

// Сохранённый ответ. После помещения в кеш не изменяется, поэтому читается без блокировок.
struct CacheEntry {
    using SteadyClock = std::chrono::steady_clock;

    std::string key;  // нормализованный URL
    int status = 200;
    std::string reason;
    HttpHeaders headers;  // без hop-by-hop и без Content-Length / Transfer-Encoding
    std::string body;
    SteadyClock::time_point storedAt;
    SteadyClock::time_point expiresAt;
    std::chrono::seconds initialAge{0};  // значение Age полученного ответа

    bool isFresh(SteadyClock::time_point now) const { return now < expiresAt; }

    // Возраст для заголовка Age: Age ответа + время хранения.
    std::chrono::seconds currentAge(SteadyClock::time_point now) const;

    // Ответ из кеша (FR-3.5): сохранённые заголовки, Content-Length по телу, Age, X-Cache: HIT.
    HttpResponse makeResponse(SteadyClock::time_point now) const;

    // Учитываемый объём (SRS, 2.7): тело, заголовки, ключ и служебные данные.
    uint64_t size() const;
};

// Интерфейс кеша (диаграмма классов, раздел 4.2): позволяет позже добавить дисковый кеш.
//
// Порядок сохранения ответа (SRS, 2.7): обработчик резервирует место reserve() по мере
// накопления тела (при нехватке вытесняются старые записи), затем кладёт запись put() —
// её size() должен быть зарезервирован; если ответ не сохраняется, резерв возвращается
// release().
class ICache {
  public:
    ICache() = default;
    ICache(const ICache&) = delete;
    ICache& operator=(const ICache&) = delete;
    ICache(ICache&&) = delete;
    ICache& operator=(ICache&&) = delete;
    virtual ~ICache() = default;

    virtual std::shared_ptr<const CacheEntry> get(const std::string& key) = 0;
    virtual void put(const std::string& key, std::shared_ptr<const CacheEntry> entry) = 0;
    virtual bool remove(const std::string& key) = 0;
    virtual bool reserve(uint64_t bytes) = 0;
    virtual void release(uint64_t bytes) = 0;
    virtual size_t entries() const = 0;
    virtual uint64_t usedBytes() const = 0;
};

}  // namespace cacheproxy
