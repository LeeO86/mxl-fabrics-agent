#pragma once

#include <functional>
#include <map>
#include <memory>
#include <string>

namespace mfa
{
struct HttpRequest
{
    std::string method;
    std::string path;
    std::string query;
    std::string body;
    std::map<std::string, std::string> headers;
};

struct HttpResponse
{
    int status = 200;
    std::string content_type = "application/json";
    std::string body;
    bool sse = false;
};

// Whether a write or an upgrade may come from this Origin: none (not a browser, e.g. a peer or a
// probe), or the host the browser asked for (Host, or X-Forwarded-Host behind a proxy). Upper and
// lower case are the same, 80 and 443 count as no port, the scheme is not compared. `null` and
// anything unreadable are refused.
[[nodiscard]] bool originAllowed(std::string const& origin, std::string const& host, std::string const& forwardedHost);

using HttpHandler = std::function<HttpResponse(HttpRequest const&)>;
using SseEmit = std::function<bool(std::string const& event, std::string const& data)>;
using SseHandler = std::function<void(SseEmit const&)>;

class HttpServer
{
public:
    HttpServer();
    ~HttpServer();
    void setHandler(HttpHandler handler);
    void setSseHandler(SseHandler handler);
    bool start(int port);
    void stop();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace mfa
