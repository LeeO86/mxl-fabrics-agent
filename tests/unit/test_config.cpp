#include <doctest/doctest.h>

#include "config/config.hpp"
#include "config/store.hpp"
#include "util/uuid.hpp"

#include <filesystem>
#include <fstream>
#include <sstream>

using namespace mfa;

std::map<std::string, std::string> baseValues()
{
    return {{"HOST_ID", "h"}, {"NMOS_HOST_ADDRESS", "192.0.2.10"}};
}

TEST_CASE("config defaults and precedence")
{
    setenv("HOSTNAME", "agent-host", 1);
    auto cfg = parseConfig({});
    CHECK(cfg.host_id == "agent-host");
    CHECK(cfg.mxl_root == "/Volumes/mxl");
    CHECK(cfg.mirror_mode == "eager");
    CHECK(cfg.web_port == 8095);
    CHECK(cfg.nmos_port == 3232);
    CHECK(cfg.metrics_per_flow);
    CHECK_FALSE(cfg.nmos_dns_sd);
    CHECK(cfg.nmos_query_port == cfg.nmos_registry_port + 1);
    CHECK(cfg.shutdown_timeout_s == 10);
    CHECK(cfg.state_dir == "/config");
    CHECK(cfg.cleanup_mirrors_on_exit == false);
    CHECK_FALSE(cfg.nmos_host_address.empty());
    CHECK(cfg.nmos_host_address != "127.0.0.1");
    CHECK(cfg.nmos_label == cfg.host_id);
    CHECK(nmosNodeId(cfg.nmos_seed, cfg.host_id) == nodeIdForHost(cfg.host_id).str());

    std::map<std::string, std::string> file = {{"WEB_PORT", "9000"}, {"MIRROR_MODE", "on-demand"}, {"HOST_ID", "file-host"},
        {"NMOS_HOST_ADDRESS", "192.0.2.10"}};
    std::map<std::string, std::string> env = {{"WEB_PORT", "9001"}, {"HOST_ID", "env-host"}};
    std::map<std::string, ValueOrigin> origin;
    cfg = loadLayered(file, env, &origin);
    CHECK(cfg.web_port == 9001);
    CHECK(cfg.host_id == "env-host");
    CHECK(cfg.mirror_mode == "on-demand");
    CHECK(origin["WEB_PORT"] == ValueOrigin::Env);
    CHECK(origin["MIRROR_MODE"] == ValueOrigin::File);
    CHECK(isRuntimeKey("PEERS"));
    CHECK_FALSE(isRuntimeKey("WEB_PORT"));
}

TEST_CASE("config rejects combined include keys and bad mode")
{
    auto values = baseValues();
    values["MIRROR_MODE"] = "sometimes";
    CHECK_THROWS_AS(parseConfig(values), ConfigError);
    values = baseValues();
    values["MIRROR_INCLUDE"] = "abc";
    CHECK_THROWS_AS(parseConfig(values), ConfigError);
}

TEST_CASE("platform setting aliases and defaults")
{
    auto rootOnly = baseValues();
    rootOnly["MXL_ROOT"] = "/data/mxl";
    CHECK(parseConfig(rootOnly).mxl_root == "/data/mxl");
    auto scanOnly = baseValues();
    scanOnly["MXL_DOMAIN_SCAN_PATH"] = "/data/scan";
    CHECK(parseConfig(scanOnly).mxl_root == "/data/scan");
    auto both = baseValues();
    both["MXL_ROOT"] = "/old";
    both["MXL_DOMAIN_SCAN_PATH"] = "/new";
    CHECK_THROWS_AS(parseConfig(both), ConfigError);

    std::map<std::string, ValueOrigin> origin;
    auto cfg = loadLayered({{"MXL_DOMAIN_SCAN_PATH", "/from-file"}, {"HOST_ID", "h"}, {"NMOS_HOST_ADDRESS", "192.0.2.10"}},
        {{"MXL_ROOT", "/from-env"}}, &origin);
    CHECK(cfg.mxl_root == "/from-env");
    CHECK(origin["MXL_ROOT"] == ValueOrigin::Env);
    CHECK(origin["MXL_DOMAIN_SCAN_PATH"] == ValueOrigin::Env);

    cfg = loadLayered({{"MXL_ROOT", "/from-file"}, {"HOST_ID", "h"}, {"NMOS_HOST_ADDRESS", "192.0.2.10"}},
        {{"MXL_DOMAIN_SCAN_PATH", "/from-env"}}, &origin);
    CHECK(cfg.mxl_root == "/from-env");

    auto cleanup = baseValues();
    cleanup["CLEANUP_MIRRORS_ON_EXIT"] = "true";
    CHECK(parseConfig(cleanup).cleanup_mirrors_on_exit);
    cleanup = baseValues();
    cleanup["MXL_CLEANUP_ON_EXIT"] = "true";
    CHECK(parseConfig(cleanup).cleanup_mirrors_on_exit);
    cleanup["CLEANUP_MIRRORS_ON_EXIT"] = "false";
    CHECK_THROWS_AS(parseConfig(cleanup), ConfigError);

    auto ports = baseValues();
    ports["NMOS_REGISTRY_PORT"] = "4000";
    CHECK(parseConfig(ports).nmos_query_port == 4001);
    ports["NMOS_QUERY_PORT"] = "3211";
    CHECK(parseConfig(ports).nmos_query_port == 3211);

    auto seeded = baseValues();
    seeded["NMOS_SEED"] = "sport-fabrics";
    seeded["NMOS_LABEL"] = "fabrics-a";
    seeded["NMOS_TAGS"] = R"({"urn:x-example:production":["show-a"],"urn:x-example:function":["fabrics"]})";
    cfg = parseConfig(seeded);
    CHECK(cfg.nmos_label == "fabrics-a");
    CHECK(cfg.nmos_tags["urn:x-example:production"].at(0) == "show-a");
    CHECK(nmosNodeId(cfg.nmos_seed, cfg.host_id) == nodeIdForHost("sport-fabrics").str());
    CHECK(nmosNodeId("", cfg.host_id) == nodeIdForHost(cfg.host_id).str());
    auto exported = configToJson(cfg);
    CHECK(exported.find("urn:x-example:function") != std::string::npos);
    CHECK(exported.find("MXL_DOMAIN_SCAN_PATH") != std::string::npos);
    CHECK(exported.find("MXL_ROOT") != std::string::npos);

    auto badHost = baseValues();
    badHost["NMOS_HOST_ADDRESS"] = "node-a";
    CHECK_THROWS_AS(parseConfig(badHost), ConfigError);
    badHost["NMOS_HOST_ADDRESS"] = "127.0.0.1";
    CHECK_THROWS_AS(parseConfig(badHost), ConfigError);
    badHost["NMOS_HOST_ADDRESS"] = "0.0.0.0";
    CHECK_THROWS_AS(parseConfig(badHost), ConfigError);
    badHost["NMOS_HOST_ADDRESS"] = "::1";
    CHECK_THROWS_AS(parseConfig(badHost), ConfigError);
    badHost["NMOS_TAGS"] = "[]";
    badHost["NMOS_HOST_ADDRESS"] = "192.0.2.10";
    CHECK_THROWS_AS(parseConfig(badHost), ConfigError);
    CHECK(parseConfig(baseValues()).nmos_dns_sd == false);
    auto dns = baseValues();
    dns["NMOS_DNS_SD"] = "true";
    CHECK(parseConfig(dns).nmos_dns_sd);

    ConfigStore store(parseConfig(baseValues()), {}, {});
    store.importDocument({{"MIRROR_MODE", "on-demand"}, {"NOT_A_SETTING", "x"}, {"HOST_ID", "other"}});
    CHECK(store.get().mirror_mode == "on-demand");
    CHECK(store.get().host_id == "other");
    auto again = configToJson(store.get());
    CHECK(again.find("on-demand") != std::string::npos);
}

TEST_CASE("peers json")
{
    auto cfg = parseConfig({{"HOST_ID", "h"},
        {"PEERS", R"([{"host_id":"node-b","local_fabric_addr":"192.168.12.1","remote_fabric_addr":"192.168.12.2","provider":"verbs"}])"}});
    REQUIRE(cfg.peers.size() == 1);
    CHECK(cfg.peers[0].host_id == "node-b");
    CHECK(cfg.peers[0].local_fabric_addr == "192.168.12.1");
}

TEST_CASE("fabric ACK timeout, retry count and audio pass interval")
{
    auto cfg = parseConfig(baseValues());
    CHECK(cfg.fabric_ack_timeout == 14);
    CHECK(cfg.fabric_retry_count == 7);
    CHECK(cfg.audio_pass_ms == 2);
    auto values = baseValues();
    values["FABRIC_ACK_TIMEOUT"] = "17";
    values["FABRIC_RETRY_COUNT"] = "3";
    values["AUDIO_PASS_MS"] = "1";
    cfg = parseConfig(values);
    auto four = baseValues();
    four["AUDIO_PASS_MS"] = "4";
    CHECK(parseConfig(four).audio_pass_ms == 4);
    CHECK(cfg.fabric_ack_timeout == 17);
    CHECK(cfg.fabric_retry_count == 3);
    CHECK(cfg.audio_pass_ms == 1);
    CHECK(configToMap(cfg).at("FABRIC_ACK_TIMEOUT") == "17");
    CHECK(configToMap(cfg).at("FABRIC_RETRY_COUNT") == "3");
    CHECK(configToMap(cfg).at("AUDIO_PASS_MS") == "1");
    values["FABRIC_ACK_TIMEOUT"] = "0"; // rdma_cm's own timeout, as before 1.7.3
    CHECK(parseConfig(values).fabric_ack_timeout == 0);
    for (auto const& [key, bad] : std::vector<std::pair<std::string, std::string>>{{"FABRIC_ACK_TIMEOUT", "-1"}, {"FABRIC_ACK_TIMEOUT", "3"},
             {"FABRIC_ACK_TIMEOUT", "25"}, {"FABRIC_ACK_TIMEOUT", "14ms"}, {"FABRIC_RETRY_COUNT", "0"}, {"FABRIC_RETRY_COUNT", "8"},
             {"AUDIO_PASS_MS", "0"}, {"AUDIO_PASS_MS", "5"}})
    {
        auto wrong = baseValues();
        wrong[key] = bad;
        CHECK_THROWS_AS(parseConfig(wrong), ConfigError);
    }
}

TEST_CASE("a config file that cannot be written whole keeps the last good one")
{
    auto const dir = std::filesystem::temp_directory_path() / "mfa-config-full";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    auto const file = (dir / "config.json").string();
    auto values = baseValues();
    values["AGENT_CONFIG_FILE"] = file;
    ConfigStore store(parseConfig(values), {}, {});
    store.updateFile({{"MIRROR_MODE", "on-demand"}});
    std::stringstream good;
    good << std::ifstream(file).rdbuf();
    CHECK(good.str().find("on-demand") != std::string::npos);
    // The temporary file on a full disk: every write to /dev/full fails with "no space left".
    std::filesystem::create_symlink("/dev/full", file + ".tmp");
    CHECK_THROWS_AS(store.updateFile({{"MIRROR_MODE", "eager"}}), ConfigError);
    REQUIRE(std::filesystem::is_regular_file(std::filesystem::symlink_status(file)));
    std::stringstream after;
    after << std::ifstream(file).rdbuf();
    CHECK(after.str() == good.str());
    std::filesystem::remove_all(dir);
}

TEST_CASE("yes/no settings take true/false, 1/0, yes/no and on/off in any case, and nothing else")
{
    auto values = baseValues();
    for (char const* text : {"true", "True", "TRUE", "1", "yes", "YES", "on", "On"})
    {
        values["MXL_CLEANUP_ON_EXIT"] = text;
        CHECK(parseConfig(values).cleanup_mirrors_on_exit);
    }
    for (char const* text : {"false", "False", "0", "no", "No", "off", "OFF"})
    {
        values["WEB_ENABLE"] = text;
        CHECK_FALSE(parseConfig(values).web_enable);
    }
    values["WEB_ENABLE"] = "true";
    for (char const* text : {"ture", "2", "y", "enabled", "true "})
    {
        values["NMOS_ENABLE"] = text;
        CHECK_THROWS_WITH_AS(parseConfig(values), doctest::Contains("NMOS_ENABLE"), ConfigError);
    }
    values["NMOS_ENABLE"] = "true";
    values["LOG_LEVEL"] = "verbose";
    CHECK_THROWS_WITH_AS(parseConfig(values), doctest::Contains("LOG_LEVEL"), ConfigError);
}

TEST_CASE("an empty value means that the setting is not set")
{
    setenv("HOSTNAME", "agent-host", 1);
    auto const cfg = parseConfig({{"HOST_ID", ""}, {"MXL_ROOT", ""}, {"STATE_DIR", ""}, {"NMOS_ENABLE", ""}, {"WEB_ENABLE", ""},
        {"METRICS_PER_FLOW", ""}, {"WEB_PORT", ""}, {"LOG_LEVEL", ""}, {"MIRROR_MODE", ""}, {"PEERS", ""}, {"NMOS_LABEL", ""},
        {"NMOS_HOST_ADDRESS", ""}, {"NMOS_QUERY_PORT", ""}});
    CHECK(cfg.host_id == "agent-host");
    CHECK(cfg.mxl_root == "/Volumes/mxl");
    CHECK(cfg.state_dir == "/config");
    CHECK(cfg.nmos_enable);
    CHECK(cfg.web_enable);
    CHECK(cfg.metrics_per_flow);
    CHECK(cfg.web_port == 8095);
    CHECK(cfg.log_level == "info");
    CHECK(cfg.mirror_mode == "eager");
    CHECK(cfg.nmos_label == "agent-host");
    CHECK(cfg.nmos_query_port == 3211);

    // An empty environment value leaves the one of the file, and does not collide with its second name.
    std::map<std::string, ValueOrigin> origin;
    auto const layered = loadLayered({{"HOST_ID", "h"}, {"WEB_PORT", "9000"}},
        {{"WEB_PORT", ""}, {"MXL_ROOT", "/dev/shm/a"}, {"MXL_DOMAIN_SCAN_PATH", ""}}, &origin);
    CHECK(layered.web_port == 9000);
    CHECK(origin.at("WEB_PORT") == ValueOrigin::File);
    CHECK(layered.mxl_root == "/dev/shm/a");
}
