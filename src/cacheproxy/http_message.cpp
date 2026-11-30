#include "cacheproxy/http_message.hpp"

#include <array>
#include <utility>

namespace cacheproxy {

std::string_view toString(HttpVersion version) {
    return version == HttpVersion::Http10 ? "HTTP/1.0" : "HTTP/1.1";
}

void HttpMessage::removeHopByHop() {
    for (const auto& token : headers.listValues("Connection")) {
        if (iequals(token, "Host") || iequals(token, "Content-Length") ||
            iequals(token, "Transfer-Encoding")) {
            continue;
        }
        headers.remove(token);
    }
    constexpr std::array<std::string_view, 7> kHopByHop = {
        "Connection", "Proxy-Connection", "Keep-Alive",         "TE",
        "Trailer",    "Upgrade",          "Proxy-Authorization"};
    for (const auto name : kHopByHop) {
        headers.remove(name);
    }
}

void HttpMessage::addVia() {
    const std::string own =
        std::string(version == HttpVersion::Http10 ? "1.0" : "1.1") + " cacheproxy";
    const auto existing = headers.getAll("Via");
    std::string value;
    for (const auto v : existing) {
        value.append(v).append(", ");
    }
    value += own;
    headers.set("Via", std::move(value));
}

std::string HttpMessage::serializeHeaders() const {
    std::string out;
    for (const auto& f : headers.fields()) {
        out.append(f.name).append(": ").append(f.value).append("\r\n");
    }
    out.append("\r\n");
    return out;
}

std::string HttpRequest::serializeHead() const {
    return method + " " + target + " " + std::string(toString(version)) + "\r\n" +
           serializeHeaders();
}

bool HttpRequest::keepAlive() const {
    if (version == HttpVersion::Http10) {
        return false;
    }
    return !headers.hasToken("Connection", "close") &&
           !headers.hasToken("Proxy-Connection", "close");
}

std::string HttpResponse::serializeHead() const {
    return std::string(toString(version)) + " " + std::to_string(status) + " " + reason + "\r\n" +
           serializeHeaders();
}

std::string_view defaultReason(int status) {
    switch (status) {
        case 100:
            return "Continue";
        case 200:
            return "OK";
        case 203:
            return "Non-Authoritative Information";
        case 204:
            return "No Content";
        case 206:
            return "Partial Content";
        case 300:
            return "Multiple Choices";
        case 301:
            return "Moved Permanently";
        case 302:
            return "Found";
        case 304:
            return "Not Modified";
        case 400:
            return "Bad Request";
        case 403:
            return "Forbidden";
        case 404:
            return "Not Found";
        case 410:
            return "Gone";
        case 414:
            return "URI Too Long";
        case 431:
            return "Request Header Fields Too Large";
        case 500:
            return "Internal Server Error";
        case 501:
            return "Not Implemented";
        case 502:
            return "Bad Gateway";
        case 503:
            return "Service Unavailable";
        case 504:
            return "Gateway Timeout";
        default:
            return "Unknown";
    }
}

}  // namespace cacheproxy
