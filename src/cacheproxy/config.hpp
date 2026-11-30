#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "cacheproxy/log_level.hpp"

namespace cacheproxy {

// Ошибка конфигурации. Текст готов для вывода администратору (FR-5.2):
// "<файл>:<строка>: <ключ> = <значение>: <причина и допустимые значения>".
class ConfigError : public std::runtime_error {
  public:
    using std::runtime_error::runtime_error;
};

// Параметры прокси (SRS, раздел 3.9). Поля названы как ключи файла в записи camelCase;
// значения по умолчанию совпадают с образцом /etc/cacheproxy/proxy.conf.
struct Config {
    std::string listenAddress = "0.0.0.0";
    uint16_t listenPort = 8080;
    std::vector<std::string> clientAllow = {"10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16"};
    std::vector<std::string> adminAllow = {"127.0.0.1/32"};
    bool blockPrivateDest = true;
    size_t workerThreads = 1280;
    size_t acceptQueue = 256;
    std::chrono::milliseconds connectTimeoutMs{5000};
    std::chrono::milliseconds ioTimeoutMs{15000};
    std::chrono::milliseconds keepaliveTimeoutMs{5000};
    std::chrono::seconds tunnelIdleTimeoutSec{60};
    std::vector<uint16_t> connectPorts = {443};
    std::chrono::seconds shutdownTimeoutSec{10};
    uint64_t cacheMaxBytes = 512ULL * 1024 * 1024;
    uint64_t maxObjectBytes = 10ULL * 1024 * 1024;
    std::chrono::seconds defaultTtlSec{300};
    bool cacheSetCookie = false;
    std::string filterRules = "/etc/cacheproxy/blacklist.txt";
    std::string accessLog = "/var/log/cacheproxy/access.log";
    std::string errorLog = "/var/log/cacheproxy/error.log";
    LogLevel logLevel = LogLevel::Info;

    // Разбирает текст в формате "ключ = значение"; '#' начинает комментарий до конца строки.
    // Отсутствующие ключи получают значения по умолчанию. Неизвестный или повторный ключ,
    // неверное значение — ConfigError с именем файла и номером строки.
    static Config parse(std::string_view text, const std::string& fileName);

    // Читает и разбирает файл. Файл не открывается — ConfigError.
    static Config loadFromFile(const std::string& path);

    // Проверяет все параметры на допустимые значения; ConfigError при нарушении.
    void validate() const;
};

// Сколько дескрипторов нужно процессу: 2 × worker_threads + accept_queue + 64 (SRS, 2.7).
uint64_t requiredOpenFiles(const Config& config);

// Сообщение об ошибке, если мягкий лимит открытых файлов меньше нужного (FR-5.2).
std::optional<std::string> checkOpenFilesLimit(const Config& config, uint64_t softLimit);

}  // namespace cacheproxy
