#include "cacheproxy/text_file.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <system_error>

namespace cacheproxy {
namespace {

// Закрывает дескриптор при выходе из области видимости.
class FdGuard {
  public:
    explicit FdGuard(int fd) : fd_(fd) {}
    ~FdGuard() {
        if (fd_ >= 0) {
            ::close(fd_);
        }
    }
    FdGuard(const FdGuard&) = delete;
    FdGuard& operator=(const FdGuard&) = delete;
    int get() const { return fd_; }

  private:
    int fd_;
};

[[noreturn]] void fail(const std::string& path, const std::string& what, int err) {
    throw FileError(path + ": " + what + ": " + std::generic_category().message(err));
}

}  // namespace

std::string readTextFile(const std::string& path) {
    const FdGuard fd(::open(path.c_str(), O_RDONLY | O_CLOEXEC));
    if (fd.get() < 0) {
        fail(path, "cannot open", errno);
    }
    struct stat st {};
    if (::fstat(fd.get(), &st) != 0) {
        fail(path, "cannot stat", errno);
    }
    if (S_ISDIR(st.st_mode)) {
        throw FileError(path + ": is a directory, expected a file");
    }

    std::string text;
    std::array<char, size_t{64} * 1024> buf{};
    while (true) {
        const ssize_t n = ::read(fd.get(), buf.data(), buf.size());
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            fail(path, "read error", errno);
        }
        if (n == 0) {
            break;
        }
        text.append(buf.data(), static_cast<size_t>(n));
    }
    return text;
}

}  // namespace cacheproxy
