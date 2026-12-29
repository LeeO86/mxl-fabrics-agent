#include "config/config.hpp"
#include "config/store.hpp"
#include "fabric/domain.hpp"
#include "fabric/qpcontrol.hpp"
#include "ops/httpserver.hpp"
#include "reconcile/controller.hpp"
#include "util/logging.hpp"
#include "util/net.hpp"
#include "util/threading.hpp"
#include "version.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <csignal>
#include <filesystem>
#include <functional>
#include <iostream>
#include <thread>
#include <vector>
#include <sys/resource.h>
#include <unistd.h>

extern char** environ;

namespace
{
volatile std::sig_atomic_t gStop = 0;

void onSignal(int)
{
    gStop = 1;
}

void onAlarm(int)
{
    std::_Exit(143);
}

// After a restart or an update the old process can hold a port for some seconds: tries `take` until `deadline`.
// False when the time is over, or SIGTERM came.
bool waitForPort(int port, std::chrono::steady_clock::time_point deadline, std::function<bool()> const& take)
{
    bool logged = false;
    while (!take())
    {
        if (gStop || std::chrono::steady_clock::now() >= deadline)
        {
            return false;
        }
        if (!logged)
        {
            mfa::log::warn("port_in_use", {{"port", std::to_string(port)}, {"detail", "waiting up to 30 s for it"}});
            logged = true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    return true;
}
} // namespace

int main(int argc, char** argv)
{
    (void)argc;
    (void)argv;
    // Before any thread starts: the fabric thread's RT_PRIORITY needs SYS_NICE in effect.
    auto const capabilities = mfa::raisePermittedCapabilities();
    // A mirror keeps one descriptor per grain (50 for 1 s at 50p), and eager mode
    // mirrors every flow of every peer. Docker's default soft limit of 1024 runs out
    // with a few dozen flows; mxlCreateFlowWriter then fails ("Too many open files").
    rlimit files{};
    if (getrlimit(RLIMIT_NOFILE, &files) == 0 && files.rlim_cur < files.rlim_max)
    {
        files.rlim_cur = files.rlim_max;
        setrlimit(RLIMIT_NOFILE, &files);
    }
    auto const env = mfa::environmentValues(environ);
    std::map<std::string, std::string> fileValues;
    auto const fileIt = env.find("AGENT_CONFIG_FILE");
    try
    {
        std::string configPath;
        if (fileIt != env.end() && !fileIt->second.empty())
        {
            configPath = fileIt->second;
        }
        else
        {
            auto const state = env.count("STATE_DIR") != 0 && !env.at("STATE_DIR").empty() ? env.at("STATE_DIR") : "/config";
            auto const candidate = (std::filesystem::path(state) / "agent.json").string();
            if (std::filesystem::is_regular_file(candidate))
            {
                configPath = candidate;
            }
        }
        if (!configPath.empty())
        {
            fileValues = mfa::loadConfigFile(configPath);
        }
        std::map<std::string, mfa::ValueOrigin> origin;
        auto cfg = mfa::loadLayered(fileValues, env, &origin);
        mfa::log::setLevel(cfg.log_level);
        if (cfg.config_file.empty())
        {
            std::error_code dirEc;
            std::filesystem::create_directories(cfg.state_dir, dirEc);
            if (!dirEc)
            {
                cfg.config_file = (std::filesystem::path(cfg.state_dir) / "agent.json").string();
            }
            else
            {
                mfa::log::warn("state_dir_unwritable", {{"path", cfg.state_dir}, {"error", dirEc.message()}});
            }
        }
        std::error_code ec;
        if (!std::filesystem::is_directory(cfg.mxl_root, ec))
        {
            mfa::log::error("mxl_root_missing", {{"path", cfg.mxl_root}});
            return 78;
        }
        if (!mfa::pathIsTmpfs(cfg.mxl_root))
        {
            mfa::log::warn("mxl_root_not_tmpfs", {{"path", cfg.mxl_root}});
        }
        auto const tai = mfa::taiOffsetSeconds();
        if (tai == 0)
        {
            mfa::log::warn("tai_offset_zero", {{"detail", "CLOCK_TAI offset is 0; grain indices will not match a disciplined facility"}});
        }
        // A directory of its own: with a shared name, one of two agents that start together removed it under the other.
        auto scratch = (std::filesystem::temp_directory_path() / "mfa-probe.XXXXXX").string();
        if (::mkdtemp(scratch.data()) == nullptr)
        {
            throw std::filesystem::filesystem_error("cannot create", scratch, std::error_code(errno, std::generic_category()));
        }
        mfa::ProviderProbe probe;
        for (int attempt = 0; attempt < 5; ++attempt)
        {
            probe = mfa::probeFabrics(scratch);
            if (probe.ok)
            {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(250 * (1 << attempt)));
        }
        std::filesystem::remove_all(scratch, ec);
        bool const hasDefault = std::find(probe.providers.begin(), probe.providers.end(), cfg.default_provider) != probe.providers.end();
        bool const hasFallback = cfg.provider_fallback == "tcp" &&
                                  std::find(probe.providers.begin(), probe.providers.end(), std::string("tcp")) != probe.providers.end();
        if (!probe.ok || (!hasDefault && !hasFallback))
        {
            mfa::log::error("no_fabric_provider", {{"provider", cfg.default_provider}, {"error", probe.error}});
            return 75;
        }
        if (!hasDefault && hasFallback)
        {
            mfa::log::warn("provider_fallback_default", {{"from", cfg.default_provider}, {"to", "tcp"}});
        }
        mfa::log::info("startup", {{"version", mfa::kVersion}, {"host_id", cfg.host_id}, {"mxl", mfa::kMxlPin}, {"capabilities", capabilities}});
        // Before the first lane: every connection of the verbs provider takes them (src/fabric/qpcontrol.hpp).
        mfa::qp::configure({cfg.fabric_ack_timeout, cfg.fabric_retry_count});
        mfa::setAudioPassMs(cfg.audio_pass_ms);
        {
            auto const settings = mfa::qp::settings();
            auto const effective = mfa::qp::effectiveAckTimeout(settings);
            bool const hooked = mfa::qp::hooksResolved();
            std::vector<mfa::log::Field> fields{{"ack_timeout", settings.ackTimeout == 0 ? std::string("rdma_cm") : std::to_string(settings.ackTimeout)},
                {"ack_timeout_ms", std::to_string(mfa::qp::ackTimeoutSeconds(effective) * 1000.0)}, {"retry_count", std::to_string(settings.retryCount)},
                {"sample_stall_ms", std::to_string(mfa::qp::kSampleTransferStallSeconds * 1000.0)},
                {"grain_stall_ms", std::to_string(mfa::qp::kGrainTransferStallSeconds * 1000.0)},
                {"audio_pass_ms", std::to_string(mfa::audioPassMs())}, {"rdma_cm_hooks", hooked ? "true" : "false"}};
            if (hooked)
            {
                mfa::log::info("fabric_qp_settings", fields);
            }
            else
            {
                mfa::log::warn("fabric_qp_settings", fields);
            }
        }
        // 1.1.0 only: over verbs MXL's target keeps one receive for immediate data, and every paced
        // batch carries one, so pacing multiplied retransmissions. The setting is ignored now.
        if (char const* pacing = std::getenv("TRANSFER_PACING"); pacing != nullptr && std::string(pacing) != "off")
        {
            mfa::log::warn("transfer_pacing_removed", {{"value", pacing}, {"detail", "TRANSFER_PACING was removed in 1.2.0 and is ignored"}});
        }
        auto store = std::make_shared<mfa::ConfigStore>(cfg, origin, fileValues);
        mfa::Controller controller(store);
        mfa::HttpServer server;
        server.setHandler([&](mfa::HttpRequest const& request) { return controller.handle(request); });
        server.setSseHandler([&](mfa::SseEmit const& emit) { controller.stream(emit); });
        std::signal(SIGINT, onSignal);
        std::signal(SIGTERM, onSignal);
        auto const portDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        if (!waitForPort(cfg.web_port, portDeadline, [&] { return server.start(cfg.web_port); }))
        {
            if (gStop)
            {
                return 143;
            }
            mfa::log::error("http_bind_failed", {{"port", std::to_string(cfg.web_port)}});
            return 75;
        }
        // The node takes its two ports itself and fails when one is in use. /livez already answers meanwhile.
        for (int const port : cfg.nmos_enable ? std::vector<int>{cfg.nmos_port, cfg.nmos_port + 1} : std::vector<int>{})
        {
            if (!waitForPort(port, portDeadline, [port] { return mfa::portFree(port); }))
            {
                server.stop();
                if (gStop)
                {
                    return 143;
                }
                mfa::log::error("nmos_bind_failed", {{"port", std::to_string(port)}});
                return 75;
            }
        }
        controller.start();
        std::signal(SIGALRM, onAlarm);
        while (!gStop)
        {
            if (controller.fatal() != 0)
            {
                controller.stop();
                server.stop();
                return controller.fatal();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        alarm(static_cast<unsigned>(cfg.shutdown_timeout_s));
        controller.stop();
        server.stop();
        alarm(0);
        return 143;
    }
    catch (mfa::ConfigError const& ex)
    {
        std::cerr << "{\"level\":\"error\",\"event\":\"invalid_config\",\"error\":\"" << ex.what() << "\"}\n";
        return 78;
    }
    catch (std::exception const& ex)
    {
        std::cerr << "{\"level\":\"error\",\"event\":\"fatal\",\"error\":\"" << ex.what() << "\"}\n";
        return 75;
    }
}
