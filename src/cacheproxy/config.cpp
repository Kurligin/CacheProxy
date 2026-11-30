#include "cacheproxy/config.hpp"

#include <cerrno>
#include <charconv>
#include <fstream>
#include <functional>
#include <map>
#include <sstream>
#include <system_error>
#include <utility>

#include "cacheproxy/net_acl.hpp"

namespace cacheproxy {
namespace {

constexpr uint64_t kKiB = 1024;
constexpr uint64_t kMiB = 1024 * kKiB;
constexpr uint64_t kGiB = 1024 * kMiB;

// Нарушение ограничения одного параметра; превращается в ConfigError с указанием места.
struct Invalid {
    std::string reason;
};

std::string_view trim(std::string_view s) {
    const auto isSpace = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    while (!s.empty() && isSpace(s.front())) {
        s.remove_prefix(1);
    }
    while (!s.empty() && isSpace(s.back())) {
        s.remove_suffix(1);
    }
    return s;
}

// Разбивает список "a, b, c". Пустое значение — пустой список; пустой элемент — ошибка.
std::vector<std::string> splitList(std::string_view value) {
    std::vector<std::string> items;
    if (trim(value).empty()) {
        return items;
    }
    size_t start = 0;
    while (true) {
        const size_t comma = value.find(',', start);
        const std::string_view item = trim(value.substr(start, comma - start));
        if (item.empty()) {
            throw Invalid{"empty list item"};
        }
        items.emplace_back(item);
        if (comma == std::string_view::npos) {
            break;
        }
        start = comma + 1;
    }
    return items;
}

uint64_t parseUint(std::string_view raw) {
    uint64_t v = 0;
    const char* begin = raw.data();
    const char* end = begin + raw.size();
    const auto [ptr, ec] = std::from_chars(begin, end, v);
    // from_chars не принимает '+' и пробелы; '-' для беззнакового типа — тоже ошибка.
    if (raw.empty() || ec != std::errc{} || ptr != end) {
        throw Invalid{"expected a non-negative integer"};
    }
    return v;
}

void checkRange(uint64_t v, uint64_t lo, uint64_t hi) {
    if (v < lo || v > hi) {
        throw Invalid{"allowed range " + std::to_string(lo) + " .. " + std::to_string(hi)};
    }
}

template <class T>
std::string joinList(const std::vector<T>& items) {
    std::ostringstream os;
    for (size_t i = 0; i < items.size(); ++i) {
        os << (i == 0 ? "" : ", ") << items[i];
    }
    return os.str();
}

// Описание одного ключа: установка из текста (с проверкой), проверка значения в
// структуре (для validate()) и вывод текущего значения в сообщениях.
struct Field {
    std::string key;
    std::function<void(Config&, std::string_view)> set;
    std::function<void(const Config&)> check;
    std::function<std::string(const Config&)> show;
};

template <class T>
Field uintField(std::string key, T Config::*member, uint64_t lo, uint64_t hi) {
    return Field{std::move(key),
                 [=](Config& c, std::string_view raw) {
                     const uint64_t v = parseUint(raw);
                     checkRange(v, lo, hi);
                     c.*member = static_cast<T>(v);
                 },
                 [=](const Config& c) { checkRange(static_cast<uint64_t>(c.*member), lo, hi); },
                 [=](const Config& c) { return std::to_string(c.*member); }};
}

template <class Duration>
Field durationField(std::string key, Duration Config::*member, uint64_t lo, uint64_t hi) {
    return Field{std::move(key),
                 [=](Config& c, std::string_view raw) {
                     const uint64_t v = parseUint(raw);
                     checkRange(v, lo, hi);
                     c.*member = Duration{static_cast<typename Duration::rep>(v)};
                 },
                 [=](const Config& c) {
                     const auto n = (c.*member).count();
                     if (n < 0) {
                         throw Invalid{"must not be negative"};
                     }
                     checkRange(static_cast<uint64_t>(n), lo, hi);
                 },
                 [=](const Config& c) { return std::to_string((c.*member).count()); }};
}

Field boolField(std::string key, bool Config::*member) {
    return Field{std::move(key),
                 [=](Config& c, std::string_view raw) {
                     if (raw == "true") {
                         c.*member = true;
                     } else if (raw == "false") {
                         c.*member = false;
                     } else {
                         throw Invalid{"expected true / false"};
                     }
                 },
                 [](const Config&) {},
                 [=](const Config& c) { return std::string(c.*member ? "true" : "false"); }};
}

Field pathField(std::string key, std::string Config::*member) {
    const auto check = [](const std::string& v) {
        if (v.empty()) {
            throw Invalid{"path must not be empty"};
        }
    };
    return Field{std::move(key),
                 [=](Config& c, std::string_view raw) {
                     check(std::string(raw));
                     c.*member = std::string(raw);
                 },
                 [=](const Config& c) { check(c.*member); },
                 [=](const Config& c) { return c.*member; }};
}

Field cidrListField(std::string key, std::vector<std::string> Config::*member, bool allowEmpty) {
    const auto check = [allowEmpty](const std::vector<std::string>& items) {
        if (items.empty() && !allowEmpty) {
            throw Invalid{"list of IPv4 networks (CIDR) must not be empty"};
        }
        try {
            (void)NetAcl::parse(items);
        } catch (const std::invalid_argument& e) {
            throw Invalid{e.what()};
        }
    };
    return Field{std::move(key),
                 [=](Config& c, std::string_view raw) {
                     auto items = splitList(raw);
                     check(items);
                     c.*member = std::move(items);
                 },
                 [=](const Config& c) { check(c.*member); },
                 [=](const Config& c) { return joinList(c.*member); }};
}

Field portListField(std::string key, std::vector<uint16_t> Config::*member) {
    return Field{std::move(key),
                 [=](Config& c, std::string_view raw) {
                     std::vector<uint16_t> ports;
                     for (const auto& item : splitList(raw)) {
                         const uint64_t v = parseUint(item);
                         checkRange(v, 1, 65535);
                         ports.push_back(static_cast<uint16_t>(v));
                     }
                     c.*member = std::move(ports);
                 },
                 [=](const Config& c) {
                     for (const auto p : c.*member) {
                         checkRange(p, 1, 65535);
                     }
                 },
                 [=](const Config& c) { return joinList(c.*member); }};
}

Field ipv4Field(std::string key, std::string Config::*member) {
    const auto check = [](const std::string& v) {
        if (!parseIpv4(v)) {
            throw Invalid{"expected an IPv4 address a.b.c.d"};
        }
    };
    return Field{std::move(key),
                 [=](Config& c, std::string_view raw) {
                     check(std::string(raw));
                     c.*member = std::string(raw);
                 },
                 [=](const Config& c) { check(c.*member); },
                 [=](const Config& c) { return c.*member; }};
}

Field logLevelField(std::string key, LogLevel Config::*member) {
    return Field{std::move(key),
                 [=](Config& c, std::string_view raw) {
                     const auto level = parseLogLevel(raw);
                     if (!level) {
                         throw Invalid{"expected DEBUG | INFO | WARN | ERROR"};
                     }
                     c.*member = *level;
                 },
                 [](const Config&) {},
                 [=](const Config& c) { return std::string(toString(c.*member)); }};
}

// Все ключи файла конфигурации и их ограничения (SRS, раздел 3.9).
const std::vector<Field>& fields() {
    static const std::vector<Field> kFields = {
        ipv4Field("listen_address", &Config::listenAddress),
        uintField("listen_port", &Config::listenPort, 1025, 65535),
        cidrListField("client_allow", &Config::clientAllow, false),
        cidrListField("admin_allow", &Config::adminAllow, true),
        boolField("block_private_dest", &Config::blockPrivateDest),
        uintField("worker_threads", &Config::workerThreads, 16, 4096),
        uintField("accept_queue", &Config::acceptQueue, 0, 4096),
        durationField("connect_timeout_ms", &Config::connectTimeoutMs, 100, 60000),
        durationField("io_timeout_ms", &Config::ioTimeoutMs, 100, 300000),
        durationField("keepalive_timeout_ms", &Config::keepaliveTimeoutMs, 0, 60000),
        durationField("tunnel_idle_timeout_sec", &Config::tunnelIdleTimeoutSec, 10, 600),
        portListField("connect_ports", &Config::connectPorts),
        durationField("shutdown_timeout_sec", &Config::shutdownTimeoutSec, 0, 25),
        uintField("cache_max_bytes", &Config::cacheMaxBytes, 16 * kMiB, 64 * kGiB),
        uintField("max_object_bytes", &Config::maxObjectBytes, kKiB, 64 * kGiB),
        durationField("default_ttl_sec", &Config::defaultTtlSec, 0, 86400),
        boolField("cache_set_cookie", &Config::cacheSetCookie),
        pathField("filter_rules", &Config::filterRules),
        pathField("access_log", &Config::accessLog),
        pathField("error_log", &Config::errorLog),
        logLevelField("log_level", &Config::logLevel),
    };
    return kFields;
}

const Field* findField(std::string_view key) {
    for (const auto& f : fields()) {
        if (f.key == key) {
            return &f;
        }
    }
    return nullptr;
}

std::string where(const std::string& fileName, size_t line) {
    if (fileName.empty()) {
        return {};
    }
    return line == 0 ? fileName + ": " : fileName + ":" + std::to_string(line) + ": ";
}

// Ограничения, связывающие несколько параметров.
void checkCrossFields(const Config& c, const std::string& prefix) {
    if (c.maxObjectBytes > c.cacheMaxBytes) {
        throw ConfigError(prefix + "max_object_bytes = " + std::to_string(c.maxObjectBytes) +
                          ": must not exceed cache_max_bytes = " + std::to_string(c.cacheMaxBytes));
    }
}

}  // namespace

Config Config::parse(std::string_view text, const std::string& fileName) {
    Config cfg;
    std::map<std::string, size_t, std::less<>> seen;  // ключ -> номер строки
    size_t lineNo = 0;
    size_t pos = 0;
    while (pos <= text.size()) {
        const size_t nl = text.find('\n', pos);
        std::string_view line = text.substr(pos, nl == std::string_view::npos ? nl : nl - pos);
        pos = nl == std::string_view::npos ? text.size() + 1 : nl + 1;
        ++lineNo;

        if (const size_t hash = line.find('#'); hash != std::string_view::npos) {
            line = line.substr(0, hash);
        }
        line = trim(line);
        if (line.empty()) {
            continue;
        }

        const size_t eq = line.find('=');
        const std::string_view key = trim(line.substr(0, eq));
        if (eq == std::string_view::npos || key.empty()) {
            throw ConfigError(where(fileName, lineNo) + "expected 'key = value', got '" +
                              std::string(line) + "'");
        }
        const std::string_view value = trim(line.substr(eq + 1));

        const Field* field = findField(key);
        if (field == nullptr) {
            throw ConfigError(where(fileName, lineNo) + "unknown key '" + std::string(key) + "'");
        }
        if (const auto it = seen.find(key); it != seen.end()) {
            throw ConfigError(where(fileName, lineNo) + "duplicate key '" + std::string(key) +
                              "' (already set on line " + std::to_string(it->second) + ")");
        }
        try {
            field->set(cfg, value);
        } catch (const Invalid& e) {
            throw ConfigError(where(fileName, lineNo) + std::string(key) + " = " +
                              std::string(value) + ": " + e.reason);
        }
        seen.emplace(std::string(key), lineNo);
    }

    // Ошибку ограничения между параметрами показываем на строке max_object_bytes,
    // а если он не задан — на строке cache_max_bytes.
    size_t crossLine = 0;
    if (const auto it = seen.find("max_object_bytes"); it != seen.end()) {
        crossLine = it->second;
    } else if (const auto jt = seen.find("cache_max_bytes"); jt != seen.end()) {
        crossLine = jt->second;
    }
    checkCrossFields(cfg, where(fileName, crossLine));
    return cfg;
}

Config Config::loadFromFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        const int e = errno;
        throw ConfigError(
            path + ": cannot open configuration file: " + std::generic_category().message(e));
    }
    std::ostringstream text;
    text << in.rdbuf();
    if (in.bad()) {
        const int e = errno;
        throw ConfigError(path + ": read error: " + std::generic_category().message(e));
    }
    return parse(text.str(), path);
}

void Config::validate() const {
    for (const auto& f : fields()) {
        try {
            f.check(*this);
        } catch (const Invalid& e) {
            throw ConfigError(f.key + " = " + f.show(*this) + ": " + e.reason);
        }
    }
    checkCrossFields(*this, {});
}

uint64_t requiredOpenFiles(const Config& config) {
    return 2 * static_cast<uint64_t>(config.workerThreads) + config.acceptQueue + 64;
}

std::optional<std::string> checkOpenFilesLimit(const Config& config, uint64_t softLimit) {
    const uint64_t need = requiredOpenFiles(config);
    if (softLimit >= need) {
        return std::nullopt;
    }
    return "open files limit (RLIMIT_NOFILE) is " + std::to_string(softLimit) + ", need at least " +
           std::to_string(need) + " = 2 x worker_threads (" + std::to_string(config.workerThreads) +
           ") + accept_queue (" + std::to_string(config.acceptQueue) +
           ") + 64; raise LimitNOFILE in cacheproxy.service or lower worker_threads";
}

}  // namespace cacheproxy
