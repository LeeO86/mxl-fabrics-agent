#include "ops/httpserver.hpp"

#include "util/logging.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <list>
#include <mutex>
#include <sstream>
#include <thread>

namespace mfa
{
namespace
{
constexpr std::size_t kMaxHead = 64 * 1024;       // the request line and the headers
constexpr std::size_t kMaxBody = 2 * 1024 * 1024; // the request body
constexpr int kMaxServed = 64;                    // requests and event streams at once; /livez and /readyz are always served
constexpr int kMaxStreams = 32;                   // event streams of these, so that they leave room for the peers' requests

bool sendAll(int fd, std::string const& data)
{
    std::size_t sent = 0;
    while (sent < data.size())
    {
        auto const n = ::send(fd, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
        if (n <= 0)
        {
            return false;
        }
        sent += static_cast<std::size_t>(n);
    }
    return true;
}

std::string statusText(int status)
{
    switch (status)
    {
        case 200: return "OK";
        case 201: return "Created";
        case 204: return "No Content";
        case 400: return "Bad Request";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 409: return "Conflict";
        case 413: return "Payload Too Large";
        case 500: return "Internal Server Error";
        case 503: return "Service Unavailable";
        default: return "OK";
    }
}

void sendStatus(int fd, int status, std::string const& error)
{
    std::string const body = "{\"error\":\"" + error + "\"}";
    sendAll(fd, "HTTP/1.1 " + std::to_string(status) + " " + statusText(status) + "\r\nContent-Type: application/json\r\nContent-Length: " +
                    std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
}

// The connections whose request has not arrived yet, the oldest first. Each has a thread and a file descriptor, so
// that many of them that send nothing would leave none for the flows and the health checks.
class WaitingConnections
{
public:
    void add(int fd)
    {
        std::lock_guard const lock{mu_};
        if (fds_.size() >= kMax)
        {
            // Its thread wakes up from recv and closes it.
            ::shutdown(fds_.front(), SHUT_RDWR);
            fds_.pop_front();
        }
        fds_.push_back(fd);
    }
    // Before the descriptor is closed: afterwards its number can belong to another file.
    void remove(int fd)
    {
        std::lock_guard const lock{mu_};
        fds_.remove(fd);
    }

private:
    static constexpr std::size_t kMax = 256;
    std::mutex mu_;
    std::list<int> fds_;
};
} // namespace

bool originAllowed(std::string const& origin, std::string const& host, std::string const& forwardedHost)
{
    if (origin.empty())
    {
        return true;
    }
    auto const scheme = origin.find("://");
    if (scheme == std::string::npos || origin.find_first_of(", \t") != std::string::npos)
    {
        return false;
    }
    // Lower case, the first host of a proxy's list, without the default ports.
    auto const normal = [](std::string text) {
        text.erase(std::min(text.find_first_of(", \t"), text.size()));
        for (char& c : text)
        {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        for (std::string const port : {":80", ":443"})
        {
            if (text.size() >= port.size() && text.compare(text.size() - port.size(), port.size(), port) == 0)
            {
                return text.substr(0, text.size() - port.size());
            }
        }
        return text;
    };
    auto const site = normal(origin.substr(scheme + 3));
    return !site.empty() && (site == normal(host) || site == normal(forwardedHost));
}

struct HttpServer::Impl
{
    WaitingConnections waiting;
    std::atomic<int> served{0};
    std::atomic<int> streams{0};
    HttpHandler handler;
    SseHandler sse;
    int listen = -1;
    int wake[2] = {-1, -1};
    std::atomic<bool> run{false};
    std::thread thread;

    void acceptLoop()
    {
        while (run.load())
        {
            fd_set fds;
            FD_ZERO(&fds);
            FD_SET(listen, &fds);
            int maxfd = listen;
            if (wake[0] >= 0)
            {
                FD_SET(wake[0], &fds);
                if (wake[0] > maxfd)
                {
                    maxfd = wake[0];
                }
            }
            timeval tv{};
            tv.tv_sec = 1;
            auto const rc = ::select(maxfd + 1, &fds, nullptr, nullptr, &tv);
            if (rc < 0)
            {
                if (errno == EINTR)
                {
                    continue;
                }
                break;
            }
            if (wake[0] >= 0 && FD_ISSET(wake[0], &fds))
            {
                char buf[32];
                ::recv(wake[0], buf, sizeof(buf), 0);
                break;
            }
            if (!FD_ISSET(listen, &fds))
            {
                continue;
            }
            int fd = ::accept(listen, nullptr, nullptr);
            if (fd < 0)
            {
                // Out of file descriptors or the like: do not spin.
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                continue;
            }
            // A client that sends nothing, or does not read its answer, for 10 s is dropped.
            timeval const limit{10, 0};
            setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit));
            setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof(limit));
            waiting.add(fd);
            try
            {
                std::thread([this, fd] {
                    try
                    {
                        serve(fd);
                    }
                    catch (std::exception const& ex)
                    {
                        // A broken request must not end the process.
                        log::warn("http_connection_error", {{"error", ex.what()}});
                        waiting.remove(fd);
                        ::close(fd);
                    }
                }).detach();
            }
            catch (std::exception const& ex)
            {
                log::warn("http_thread_refused", {{"error", ex.what()}});
                waiting.remove(fd);
                ::close(fd);
            }
        }
    }

    void serve(int fd)
    {
        std::string raw;
        char buf[4096];
        while (raw.find("\r\n\r\n") == std::string::npos)
        {
            auto const n = ::recv(fd, buf, sizeof(buf), 0);
            if (n <= 0)
            {
                waiting.remove(fd);
                ::close(fd);
                return;
            }
            raw.append(buf, buf + n);
            if (raw.size() > kMaxHead)
            {
                waiting.remove(fd);
                ::close(fd);
                return;
            }
        }
        auto const headerEnd = raw.find("\r\n\r\n");
        auto const head = raw.substr(0, headerEnd);
        std::string body = raw.substr(headerEnd + 4);
        std::istringstream lines(head);
        std::string requestLine;
        std::getline(lines, requestLine);
        if (!requestLine.empty() && requestLine.back() == '\r')
        {
            requestLine.pop_back();
        }
        HttpRequest req;
        {
            std::istringstream rl(requestLine);
            std::string target;
            rl >> req.method >> target;
            auto const q = target.find('?');
            req.path = q == std::string::npos ? target : target.substr(0, q);
            req.query = q == std::string::npos ? "" : target.substr(q + 1);
        }
        std::size_t contentLength = 0;
        std::string line;
        while (std::getline(lines, line))
        {
            if (!line.empty() && line.back() == '\r')
            {
                line.pop_back();
            }
            auto const colon = line.find(':');
            if (colon == std::string::npos)
            {
                continue;
            }
            auto key = line.substr(0, colon);
            auto value = line.substr(colon + 1);
            while (!value.empty() && value.front() == ' ')
            {
                value.erase(value.begin());
            }
            for (auto& c : key)
            {
                if (c >= 'A' && c <= 'Z')
                {
                    c = static_cast<char>(c - 'A' + 'a');
                }
            }
            req.headers[key] = value;
            if (key == "content-length")
            {
                contentLength = static_cast<std::size_t>(std::strtoul(value.c_str(), nullptr, 10));
            }
        }
        if (contentLength > kMaxBody)
        {
            waiting.remove(fd);
            sendStatus(fd, 413, "request body too large");
            ::close(fd);
            return;
        }
        while (body.size() < contentLength)
        {
            auto const n = ::recv(fd, buf, sizeof(buf), 0);
            if (n <= 0)
            {
                break;
            }
            body.append(buf, buf + n);
        }
        waiting.remove(fd);
        if (body.size() > contentLength)
        {
            body.resize(contentLength);
        }
        req.body = std::move(body);
        // The health checks are always answered. Everything else, event streams included, shares a
        // fixed number of slots, so that slow or many clients cannot take every thread and descriptor.
        bool const health = req.path == "/livez" || req.path == "/readyz";
        struct Slot
        {
            std::atomic<int>& count;
            bool held = false;
            ~Slot()
            {
                if (held)
                {
                    --count;
                }
            }
        } slot{served}, stream{streams};
        if (!health)
        {
            if (++served > kMaxServed)
            {
                --served;
                sendStatus(fd, 503, "too many connections");
                ::close(fd);
                return;
            }
            slot.held = true;
        }
        if (req.path == "/api/v1/events" && req.method == "GET" && sse)
        {
            stream.held = true;
            if (++streams > kMaxStreams)
            {
                sendStatus(fd, 503, "too many event streams");
                ::close(fd);
                return;
            }
            std::string headers = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nCache-Control: no-cache\r\nConnection: close\r\n\r\n";
            if (!sendAll(fd, headers))
            {
                ::close(fd);
                return;
            }
            sse([&](std::string const& event, std::string const& data) {
                std::string chunk = "event: " + event + "\ndata: " + data + "\n\n";
                return sendAll(fd, chunk);
            });
            ::close(fd);
            return;
        }
        HttpResponse res;
        try
        {
            res = handler ? handler(req) : HttpResponse{404, "application/json", "{\"error\":\"not found\"}", false};
        }
        catch (std::exception const& ex)
        {
            res.status = 500;
            res.content_type = "application/json";
            res.body = std::string("{\"error\":\"") + ex.what() + "\"}";
        }
        std::ostringstream out;
        out << "HTTP/1.1 " << res.status << " " << statusText(res.status) << "\r\n";
        out << "Content-Type: " << res.content_type << "\r\n";
        out << "Content-Length: " << res.body.size() << "\r\n";
        out << "Connection: close\r\n\r\n";
        out << res.body;
        sendAll(fd, out.str());
        ::close(fd);
    }
};

HttpServer::HttpServer()
    : impl_(std::make_unique<Impl>())
{}

HttpServer::~HttpServer()
{
    stop();
}

void HttpServer::setHandler(HttpHandler handler)
{
    impl_->handler = std::move(handler);
}

void HttpServer::setSseHandler(SseHandler handler)
{
    impl_->sse = std::move(handler);
}

bool HttpServer::start(int port)
{
    impl_->listen = ::socket(AF_INET, SOCK_STREAM, 0);
    if (impl_->listen < 0)
    {
        return false;
    }
    int one = 1;
    setsockopt(impl_->listen, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(port));
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(impl_->listen, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0 || listen(impl_->listen, 64) < 0)
    {
        ::close(impl_->listen);
        impl_->listen = -1;
        return false;
    }
    if (::pipe(impl_->wake) != 0)
    {
        impl_->wake[0] = impl_->wake[1] = -1;
    }
    impl_->run = true;
    impl_->thread = std::thread([this] { impl_->acceptLoop(); });
    log::info("http_listen", {{"port", std::to_string(port)}});
    return true;
}

void HttpServer::stop()
{
    if (!impl_)
    {
        return;
    }
    impl_->run = false;
    if (impl_->wake[1] >= 0)
    {
        char b = 1;
        ::write(impl_->wake[1], &b, 1);
    }
    if (impl_->thread.joinable())
    {
        impl_->thread.join();
    }
    if (impl_->listen >= 0)
    {
        ::close(impl_->listen);
        impl_->listen = -1;
    }
    if (impl_->wake[0] >= 0)
    {
        ::close(impl_->wake[0]);
        ::close(impl_->wake[1]);
        impl_->wake[0] = impl_->wake[1] = -1;
    }
}
} // namespace mfa
