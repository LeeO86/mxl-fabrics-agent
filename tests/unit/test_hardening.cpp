#include <doctest/doctest.h>

#include "demand/derive.hpp"
#include "ops/httpserver.hpp"
#include "peer/manager.hpp"
#include "util/jsonutil.hpp"
#include "util/uuid.hpp"

#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

using namespace mfa;

TEST_CASE("origin check on the web port")
{
    // No Origin (a peer, a probe, curl) is allowed.
    CHECK(originAllowed("", "127.0.0.1:8095", ""));
    // Same host is allowed; case and the default ports make no difference; the scheme is not compared.
    CHECK(originAllowed("http://host:8095", "host:8095", ""));
    CHECK(originAllowed("https://HOST", "host:443", ""));
    CHECK(originAllowed("http://host", "host:80", ""));
    CHECK(originAllowed("http://host:8095", "other:8095", "host:8095"));
    // Another site, null, or an unreadable value is refused.
    CHECK_FALSE(originAllowed("http://evil.example", "host:8095", ""));
    CHECK_FALSE(originAllowed("null", "host:8095", ""));
    CHECK_FALSE(originAllowed("http://host:8095", "", ""));
}

TEST_CASE("json parse does not throw on a number out of range")
{
    std::string error;
    auto const value = json::parse("{\"x\":1e999}", &error);
    CHECK(value.is<picojson::null>());
    CHECK_FALSE(error.empty());
}

TEST_CASE("isUuid")
{
    CHECK(isUuid("11111111-1111-4111-8111-111111111111"));
    CHECK_FALSE(isUuid(""));
    CHECK_FALSE(isUuid("not-a-uuid"));
    CHECK_FALSE(isUuid("../victim/11111111-1111-4111-8111-111111111111"));
}

TEST_CASE("a peer's non-UUID ids never enter the inventory")
{
    auto const id = "11111111-1111-4111-8111-111111111111";
    // A domain id that is a path is dropped; a flow id that is a path is dropped.
    auto const badDomain = parseInventoryJson(
        std::string("{\"host_id\":\"a\",\"revision\":1,\"domains\":[{\"domain_id\":\"x/../../etc\",\"flows\":[{\"flow_id\":\"") + id + "\"}]}]}");
    CHECK(badDomain.domains.empty());
    auto const badFlow = parseInventoryJson(
        std::string("{\"host_id\":\"a\",\"revision\":1,\"domains\":[{\"domain_id\":\"") + id + "\",\"flows\":[{\"flow_id\":\"../other/x\"}]}]}");
    REQUIRE(badFlow.domains.size() == 1);
    CHECK(badFlow.domains.at(0).flows.empty());
    // A number out of range in a peer's inventory is an unreadable answer, not a crash.
    auto const overflow = parseInventoryJson("{\"host_id\":\"a\",\"revision\":1e999}");
    CHECK(overflow.domains.empty());
}

TEST_CASE("a receiver routes a mirror only with a UUID id")
{
    auto const id = "11111111-1111-4111-8111-111111111111";
    auto const good = parseActive(std::string("{\"master_enable\":true,\"transport_params\":[{\"mxl_domain_id\":\"") + id +
                                  "\",\"mxl_flow_id\":\"" + id + "\"}]}");
    REQUIRE(good.has_value());
    CHECK(good->domain_set);
    CHECK(good->flow_set);
    auto const bad = parseActive(
        "{\"master_enable\":true,\"transport_params\":[{\"mxl_domain_id\":\"../escape\",\"mxl_flow_id\":\"../escape\"}]}");
    REQUIRE(bad.has_value());
    CHECK_FALSE(bad->domain_set);
    CHECK_FALSE(bad->flow_set);
}

namespace
{
constexpr int kPort = 18799;

int request(std::string const& head)
{
    int const fd = ::socket(AF_INET, SOCK_STREAM, 0);
    timeval const limit{3, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(kPort);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    ::send(fd, head.data(), head.size(), MSG_NOSIGNAL);
    return fd;
}

// The status of the answer, 0 without one.
int status(int fd)
{
    char buf[256]{};
    auto const n = ::recv(fd, buf, sizeof(buf) - 1, 0);
    return n > 12 ? std::atoi(buf + 9) : 0;
}

int get(std::string const& path)
{
    int const fd = request("GET " + path + " HTTP/1.1\r\nHost: x\r\n\r\n");
    int const code = status(fd);
    ::close(fd);
    return code;
}
} // namespace

TEST_CASE("limits of the web port: event streams leave room for requests, a large body gets 413")
{
    std::atomic<bool> end{false};
    HttpServer server;
    server.setHandler([](HttpRequest const&) { return HttpResponse{200, "application/json", "{}", false}; });
    server.setSseHandler([&](SseEmit const&) {
        while (!end)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    });
    REQUIRE(server.start(kPort));
    std::vector<int> streams;
    int served = 0;
    int refused = 0;
    for (int i = 0; i < 90; ++i)
    {
        streams.push_back(request("GET /api/v1/events HTTP/1.1\r\nHost: x\r\n\r\n"));
        int const code = status(streams.back());
        served += code == 200 ? 1 : 0;
        refused += code == 503 ? 1 : 0;
    }
    CHECK(served == 32);
    CHECK(refused == 58);
    CHECK(get("/livez") == 200);
    CHECK(get("/readyz") == 200);
    CHECK(get("/api/v1/inventory") == 200);
    end = true;
    for (int const fd : streams)
    {
        ::close(fd);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    int const fd = request("GET /api/v1/events HTTP/1.1\r\nHost: x\r\n\r\n");
    CHECK(status(fd) == 200);
    ::close(fd);
    int const large = request("POST /x HTTP/1.1\r\nHost: x\r\nContent-Length: 3000000\r\n\r\n");
    CHECK(status(large) == 413);
    ::close(large);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
}
