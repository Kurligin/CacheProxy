// Инструмент нагрузочных сценариев (SRS 3.6, каталог tests/load).
//
//   load_tool origin  --listen 10.0.1.2 --port 8000 --tunnel-port 8443
//       Тестовый целевой сервер: GET /cached/<n> — 10 КБ, Cache-Control: max-age=3600;
//       GET /nostore/<n> — 10 КБ, no-store; параметр ?delay=<мс> — задержка ответа;
//       GET /__stats — число обслуженных запросов и байт (JSON). На tunnel-port —
//       эхо-сервер для туннелей CONNECT.
//
//   load_tool tunnels --proxy 127.0.0.1:3128 --target 10.0.1.2:8443 --count 900
//                     --interval 50 --duration 90
//       Открывает count туннелей CONNECT через прокси и держит их duration секунд,
//       передавая 1 байт раз в interval секунд (сценарий П-3).
#include <arpa/inet.h>
#include <poll.h>

#include <array>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "cacheproxy/body_reader.hpp"
#include "cacheproxy/http_parser.hpp"
#include "cacheproxy/net_acl.hpp"
#include "cacheproxy/socket.hpp"
#include "cacheproxy/thread_pool.hpp"

using namespace cacheproxy;
using namespace std::chrono_literals;

namespace {

using Args = std::map<std::string, std::string>;

Args parseArgs(int argc, char** argv, int first) {
    Args a;
    for (int i = first; i + 1 < argc; i += 2) {
        a[argv[i]] = argv[i + 1];
    }
    return a;
}

std::string arg(const Args& a, const std::string& key, const std::string& def) {
    const auto it = a.find(key);
    return it == a.end() ? def : it->second;
}

sockaddr_in endpoint(const std::string& hostPort) {
    const size_t colon = hostPort.rfind(':');
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(std::stoi(hostPort.substr(colon + 1))));
    addr.sin_addr.s_addr = htonl(parseIpv4(hostPort.substr(0, colon)).value_or(0));
    return addr;
}

// ------------------------------------------------------------------ origin

std::atomic<uint64_t> gRequests{0};
std::atomic<uint64_t> gBytes{0};

const std::string& body10k() {
    static const std::string body(10240, 'x');
    return body;
}

std::string response(const HttpRequest& req) {
    const std::string& t = req.target;
    if (t == "/__stats") {
        const std::string json = "{\"requests\":" + std::to_string(gRequests.load()) +
                                 ",\"bytes\":" + std::to_string(gBytes.load()) + "}";
        return "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nCache-Control: no-store\r\n"
               "Content-Length: " +
               std::to_string(json.size()) + "\r\n\r\n" + json;
    }
    const size_t q = t.find('?');
    const std::string path = t.substr(0, q);
    if (q != std::string::npos) {
        const size_t d = t.find("delay=", q);
        if (d != std::string::npos) {
            std::this_thread::sleep_for(std::chrono::milliseconds(std::atoi(t.c_str() + d + 6)));
        }
    }
    std::string cc;
    if (path.rfind("/cached/", 0) == 0) {
        cc = "max-age=3600";
    } else if (path.rfind("/nostore/", 0) == 0) {
        cc = "no-store";
    } else {
        return "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n";
    }
    ++gRequests;
    gBytes += body10k().size();
    return "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nCache-Control: " + cc +
           "\r\nContent-Length: " + std::to_string(body10k().size()) + "\r\n\r\n" + body10k();
}

void serveHttp(Socket& s) {
    s.setTimeout(10s);
    std::string buf;
    std::array<char, 16384> tmp{};
    while (true) {
        RequestParseResult parsed;
        while ((parsed = parseRequestHead(buf)).status == ParseStatus::Incomplete) {
            const auto r = s.read(tmp.data(), tmp.size());
            if (r.status != IoStatus::Ok) {
                return;
            }
            buf.append(tmp.data(), r.bytes);
        }
        if (parsed.status != ParseStatus::Complete) {
            return;
        }
        buf.erase(0, parsed.consumed);
        BodyReader reader(s, buf, parsed.framing);
        std::string piece;
        while (reader.next(piece) == BodyReader::Status::Data) {
        }
        if (s.writeAll(response(parsed.request)).status != IoStatus::Ok ||
            !parsed.request.keepAlive()) {
            return;
        }
    }
}

void serveEcho(Socket& s) {
    s.setTimeout(600s);
    std::array<char, 4096> buf{};
    while (true) {
        const auto r = s.read(buf.data(), buf.size());
        if (r.status != IoStatus::Ok ||
            s.writeAll(std::string_view(buf.data(), r.bytes)).status != IoStatus::Ok) {
            break;
        }
    }
}

int runOrigin(const Args& a) {
    const std::string listen = arg(a, "--listen", "127.0.0.1");
    TcpListener http;
    TcpListener echo;
    http.bind(listen, static_cast<uint16_t>(std::stoi(arg(a, "--port", "8000"))), 4096);
    echo.bind(listen, static_cast<uint16_t>(std::stoi(arg(a, "--tunnel-port", "8443"))), 4096);
    ThreadPool pool(2048, 4096);
    std::cout << "origin: http " << listen << ":" << http.localPort() << ", echo " << listen << ":"
              << echo.localPort() << '\n'
              << std::flush;
    while (true) {
        for (TcpListener* l : {&http, &echo}) {
            if (!l->waitAcceptable(10ms)) {
                continue;
            }
            while (auto s = l->accept()) {
                auto sp = std::make_shared<Socket>(std::move(*s));
                const bool isEcho = l == &echo;
                (void)pool.trySubmit([sp, isEcho] { isEcho ? serveEcho(*sp) : serveHttp(*sp); },
                                     [] {});
            }
        }
    }
}

// ------------------------------------------------------------------ tunnels (П-3)

int runTunnels(const Args& a) {
    const sockaddr_in proxy = endpoint(arg(a, "--proxy", "127.0.0.1:3128"));
    const std::string target = arg(a, "--target", "10.0.1.2:8443");
    const int count = std::stoi(arg(a, "--count", "900"));
    const auto interval = std::chrono::seconds(std::stoi(arg(a, "--interval", "50")));
    const auto duration = std::chrono::seconds(std::stoi(arg(a, "--duration", "90")));

    std::vector<Socket> tunnels;
    tunnels.reserve(static_cast<size_t>(count));
    int failed = 0;
    const std::string connect = "CONNECT " + target + " HTTP/1.1\r\nHost: " + target + "\r\n\r\n";
    for (int i = 0; i < count; ++i) {
        try {
            Socket s = Socket::connectTo(proxy, 5000ms);
            s.setTimeout(10s);
            std::array<char, 256> buf{};
            std::string head;
            if (s.writeAll(connect).status == IoStatus::Ok) {
                while (head.find("\r\n\r\n") == std::string::npos) {
                    const auto r = s.read(buf.data(), buf.size());
                    if (r.status != IoStatus::Ok) {
                        break;
                    }
                    head.append(buf.data(), r.bytes);
                }
            }
            if (head.rfind("HTTP/1.1 200", 0) == 0) {
                tunnels.push_back(std::move(s));
            } else {
                ++failed;
            }
        } catch (const SocketError&) {
            ++failed;
        }
    }
    std::cout << "tunnels: established " << tunnels.size() << ", failed " << failed << '\n'
              << std::flush;

    // Каждый туннель раз в interval передаёт байт и ждёт эхо (простой меньше tunnel_idle).
    const auto end = std::chrono::steady_clock::now() + duration;
    int broken = 0;
    while (std::chrono::steady_clock::now() < end) {
        std::this_thread::sleep_for(std::min<std::chrono::steady_clock::duration>(
            interval, end - std::chrono::steady_clock::now()));
        for (auto& s : tunnels) {
            if (!s.valid()) {
                continue;
            }
            std::array<char, 1> b{};
            if (s.writeAll("x").status != IoStatus::Ok ||
                s.read(b.data(), b.size()).status != IoStatus::Ok) {
                s.close();
                ++broken;
            }
        }
    }
    std::cout << "tunnels: alive at end " << tunnels.size() - static_cast<size_t>(broken)
              << ", broken " << broken << '\n'
              << std::flush;
    return failed == 0 && broken == 0 ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
    std::signal(SIGPIPE, SIG_IGN);  // NOLINT(cert-err33-c): ошибки записи обрабатываются по месту
    const std::string mode = argc > 1 ? argv[1] : "";
    const Args args = parseArgs(argc, argv, 2);
    if (mode == "origin") {
        return runOrigin(args);
    }
    if (mode == "tunnels") {
        return runTunnels(args);
    }
    std::cerr << "usage: load_tool origin|tunnels [--option value ...]\n";
    return 2;
}
