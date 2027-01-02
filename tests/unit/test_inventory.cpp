#include <doctest/doctest.h>

#include "demand/derive.hpp"
#include "inventory/model.hpp"
#include "inventory/scanner.hpp"
#include "peer/manager.hpp"
#include "util/uuid.hpp"

#include <filesystem>
#include <fstream>

using namespace mfa;

TEST_CASE("mirror marker classification")
{
    auto const own = R"({"id":"dom","x-mxl-fabrics-agent":{"mirror":true,"source_host_id":"a","owner_host_id":"me"}})";
    auto const foreign = R"({"id":"dom","x-mxl-fabrics-agent":{"mirror":true,"source_host_id":"a","owner_host_id":"other"}})";
    auto const local = R"({"id":"dom","label":"decklink"})";
    CHECK(classifyDomain(own, "me") == "mirror");
    CHECK(classifyDomain(foreign, "me") == "conflict");
    CHECK(classifyDomain(local, "me") == "local");
}

TEST_CASE("flow record from a descriptor")
{
    auto const def = R"({"id":"11111111-1111-1111-1111-111111111111","format":"urn:x-nmos:format:video","media_type":"video/v210","frame_width":1920,"frame_height":1080,"grain_rate":{"numerator":50,"denominator":1}})";
    auto const options = R"({"urn:x-mxl:option:history_duration/v1.0":200000000})";
    auto flow = flowFromDef(def, options, true);
    CHECK(flow.format == "discrete");
    CHECK(flow.flow_id == "11111111-1111-1111-1111-111111111111");
    CHECK(flow.active);
    CHECK(flow.ring_depth == 10);
    CHECK(flow.payload_size > 0);
}

TEST_CASE("scanner classifies directories")
{
    auto const root = std::filesystem::temp_directory_path() / "mfa-scan-test";
    std::filesystem::remove_all(root);
    std::string const localId = "11111111-1111-4111-8111-111111111111";
    std::string const remoteId = "22222222-2222-4222-8222-222222222222";
    std::filesystem::create_directories(root / "local" );
    std::filesystem::create_directories(root / ("mirror-" + remoteId));
    {
        std::ofstream(root / "local" / "domain_def.json") << R"({"id":")" << localId << R"("})";
        std::ofstream(root / ("mirror-" + remoteId) / "domain_def.json")
            << R"({"id":")" << remoteId << R"(","x-mxl-fabrics-agent":{"mirror":true,"source_host_id":"a","owner_host_id":"me"}})";
    }
    auto inventory = scanOnce(root.string(), "me");
    int local = 0;
    int mirror = 0;
    for (auto const& domain : inventory.domains)
    {
        if (domain.kind == "local")
        {
            ++local;
        }
        if (domain.kind == "mirror")
        {
            ++mirror;
        }
    }
    CHECK(local == 1);
    CHECK(mirror == 1);
    CHECK(inventory.canonicalJson().find(remoteId) == std::string::npos);
    std::filesystem::remove_all(root);
}

TEST_CASE("domain and flow ids are compared as UUIDs, capital letters make no difference")
{
    std::string const id = "abababab-abab-4bab-8bab-abababababab";
    std::string const capital = "ABABABAB-ABAB-4BAB-8BAB-ABABABABABAB";
    CHECK(canonicalId(capital) == id);
    CHECK(canonicalId("not a uuid") == "not a uuid");
    CHECK(flowFromDef("{\"id\":\"" + capital + "\"}", "", true).flow_id == id);
    auto const inventory = parseInventoryJson(
        "{\"host_id\":\"a\",\"revision\":1,\"domains\":[{\"domain_id\":\"" + capital + "\",\"flows\":[{\"flow_id\":\"" + capital + "\"}]}]}");
    REQUIRE(inventory.domains.size() == 1);
    CHECK(inventory.domains[0].domain_id == id);
    CHECK(inventory.domains[0].flows.at(0).flow_id == id);
    auto const active = parseActive("{\"master_enable\":true,\"transport_params\":[{\"mxl_domain_id\":\"" + capital + "\",\"mxl_flow_id\":\"" + capital + "\"}]}");
    REQUIRE(active.has_value());
    CHECK(active->domain_id == id);
    CHECK(active->flow_id == id);
}
