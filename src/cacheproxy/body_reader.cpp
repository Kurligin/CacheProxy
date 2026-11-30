#include "cacheproxy/body_reader.hpp"

#include <algorithm>
#include <array>

namespace cacheproxy {
namespace {

// Буфер чтения на стеке рабочего потока (стек 256 КБ, SRS 2.7).
constexpr size_t kReadChunk = size_t{32} * 1024;

}  // namespace

BodyReader::BodyReader(Socket& socket, std::string& buffer, BodyFraming framing)
    : socket_(socket), buffer_(buffer), framing_(framing), remaining_(framing.length) {}

BodyReader::Status BodyReader::fill() {
    std::array<char, kReadChunk> buf{};
    const auto r = socket_.read(buf.data(), buf.size());
    switch (r.status) {
        case IoStatus::Ok:
            buffer_.append(buf.data(), r.bytes);
            return Status::Data;
        case IoStatus::Timeout:
            return Status::Timeout;
        case IoStatus::Closed:
        case IoStatus::Error:
            return Status::Truncated;
    }
    return Status::Truncated;
}

BodyReader::Status BodyReader::next(std::string& out) {
    out.clear();
    if (done_) {
        return Status::Done;
    }
    switch (framing_.kind) {
        case BodyKind::None:
            done_ = true;
            return Status::Done;

        case BodyKind::ContentLength: {
            if (remaining_ == 0) {
                done_ = true;
                return Status::Done;
            }
            if (buffer_.empty()) {
                if (const Status s = fill(); s != Status::Data) {
                    return s;
                }
            }
            const auto n = static_cast<size_t>(std::min<uint64_t>(remaining_, buffer_.size()));
            out.assign(buffer_, 0, n);
            buffer_.erase(0, n);
            remaining_ -= n;
            wireBytes_ += n;
            return Status::Data;
        }

        case BodyKind::Chunked:
            while (true) {
                if (buffer_.empty()) {
                    if (const Status s = fill(); s != Status::Data) {
                        return s;
                    }
                }
                const auto r = decoder_.feed(buffer_, &out);
                buffer_.erase(0, r.consumed);
                wireBytes_ += r.consumed;
                if (r.error) {
                    return Status::Malformed;
                }
                if (decoder_.done()) {
                    done_ = true;
                    return out.empty() ? Status::Done : Status::Data;
                }
                if (!out.empty()) {
                    return Status::Data;
                }
            }

        case BodyKind::UntilClose:
            if (buffer_.empty()) {
                const Status s = fill();
                if (s == Status::Truncated) {
                    done_ = true;  // закрытие соединения и есть конец тела
                    return Status::Done;
                }
                if (s != Status::Data) {
                    return s;
                }
            }
            out.swap(buffer_);
            buffer_.clear();
            wireBytes_ += out.size();
            return Status::Data;
    }
    return Status::Done;
}

}  // namespace cacheproxy
