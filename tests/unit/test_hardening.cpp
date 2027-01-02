#include <doctest/doctest.h>

#include "demand/derive.hpp"
#include "ops/httpserver.hpp"
#include "peer/manager.hpp"
#include "util/jsonutil.hpp"
#include "util/uuid.hpp"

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
