#include <doctest/doctest.h>

#include "demand/derive.hpp"
#include "mirror/lifecycle.hpp"
#include "ops/httpserver.hpp"
#include "peer/manager.hpp"
#include "util/jsonutil.hpp"
#include "util/uuid.hpp"

#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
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
    CHECK_FALSE(originAllowed("http://other.example", "host:8095", ""));
    CHECK_FALSE(originAllowed("null", "host:8095", ""));
    CHECK_FALSE(originAllowed("http://host:8095", "", ""));
}

TEST_CASE("JSON with a number out of range cannot be read")
{
    std::string error;
    auto const value = json::parse("{\"x\":1" + std::string(400, '0') + "}", &error);
    CHECK(value.is<picojson::null>());
    CHECK_FALSE(error.empty());
}

TEST_CASE("isUuid")
{
    CHECK(isUuid("11111111-1111-4111-8111-111111111111"));
    CHECK_FALSE(isUuid(""));
    CHECK_FALSE(isUuid("not-a-uuid"));
    CHECK_FALSE(isUuid("x/11111111-1111-4111-8111-111111111111"));
}

TEST_CASE("an entry of a peer whose id is not a UUID is skipped")
{
    auto const id = "11111111-1111-4111-8111-111111111111";
    auto const badDomain = parseInventoryJson(
        std::string("{\"host_id\":\"a\",\"revision\":1,\"domains\":[{\"domain_id\":\"not-a-uuid\",\"flows\":[{\"flow_id\":\"") + id + "\"}]}]}");
    CHECK(badDomain.domains.empty());
    auto const badFlow = parseInventoryJson(
        std::string("{\"host_id\":\"a\",\"revision\":1,\"domains\":[{\"domain_id\":\"") + id + "\",\"flows\":[{\"flow_id\":\"not-a-uuid\"}]}]}");
    REQUIRE(badFlow.domains.size() == 1);
    CHECK(badFlow.domains.at(0).flows.empty());
    auto const overflow = parseInventoryJson("{\"host_id\":\"a\",\"revision\":1" + std::string(400, '0') + "}");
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
        "{\"master_enable\":true,\"transport_params\":[{\"mxl_domain_id\":\"not-a-uuid\",\"mxl_flow_id\":\"not-a-uuid\"}]}");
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

TEST_CASE("the cleanup of a mirror domain removes the files of MXL only")
{
    namespace fs = std::filesystem;
    char name[] = "/tmp/mfa-cleanup.XXXXXX";
    REQUIRE(::mkdtemp(name) != nullptr);
    fs::path const base(name);
    auto const write = [](fs::path const& file) { std::ofstream(file) << "x"; };
    auto const domain = [&](char const* id) {
        auto const dir = base / id;
        fs::create_directories(dir / "a.mxl-flow");
        fs::create_directories(dir / ".mxl-tmp-b");
        write(dir / "a.mxl-flow" / "data");
        write(dir / "options.json");
        write(dir / "domain_def.json");
        return dir;
    };

    auto const plain = domain("plain");
    CHECK(removeMirrorArtifacts(plain));
    CHECK_FALSE(fs::exists(plain));

    auto const mixed = domain("mixed");
    write(mixed / "notes.txt");
    CHECK_FALSE(removeMirrorArtifacts(mixed));
    CHECK(fs::exists(mixed / "notes.txt"));
    CHECK_FALSE(fs::exists(mixed / "a.mxl-flow"));
    CHECK_FALSE(fs::exists(mixed / ".mxl-tmp-b"));
    CHECK_FALSE(fs::exists(mixed / "options.json"));
    CHECK_FALSE(fs::exists(mixed / "domain_def.json"));

    // A linked domain directory and a linked flow: the link goes, what it points to stays.
    auto const target = base / "target";
    fs::create_directories(target);
    write(target / "domain_def.json");
    write(target / "data");
    fs::create_directory_symlink(target, base / "link");
    CHECK(removeMirrorArtifacts(base / "link"));
    auto const linked = base / "linked";
    fs::create_directories(linked);
    fs::create_directory_symlink(target, linked / "c.mxl-flow");
    CHECK(removeMirrorArtifacts(linked));
    CHECK(fs::exists(target / "domain_def.json"));
    CHECK(fs::exists(target / "data"));

    for (auto const& file : {target / "domain_def.json", target / "data", target, mixed / "notes.txt", mixed, base})
    {
        CHECK(fs::remove(file));
    }
}
