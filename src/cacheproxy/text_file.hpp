#pragma once

#include <stdexcept>
#include <string>

namespace cacheproxy {

class FileError : public std::runtime_error {
  public:
    using std::runtime_error::runtime_error;
};

// Читает текстовый файл целиком. Бросает FileError с путём и причиной: файл не открывается,
// это каталог или произошла ошибка чтения.
std::string readTextFile(const std::string& path);

}  // namespace cacheproxy
