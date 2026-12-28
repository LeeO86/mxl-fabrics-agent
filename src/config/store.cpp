#include "config/store.hpp"

#include "util/jsonutil.hpp"
#include "util/logging.hpp"

#include <fcntl.h>
#include <fstream>
#include <filesystem>
#include <set>
#include <unistd.h>

namespace mfa
{
namespace
{
std::map<std::string, std::string> jsonObjectToMap(std::string const& text)
{
    std::map<std::string, std::string> out;
    if (text.empty())
    {
        return out;
    }
    std::string err;
    auto const root = json::parse(text, &err);
    if (!err.empty() || !root.is<picojson::object>())
    {
        throw ConfigError("config file is not a JSON object");
    }
    for (auto const& [key, value] : root.get<picojson::object>())
    {
        if (value.is<std::string>())
        {
            out[key] = value.get<std::string>();
        }
        else if (value.is<bool>())
        {
            out[key] = value.get<bool>() ? "true" : "false";
        }
        else if (value.is<double>())
        {
            auto const n = value.get<double>();
            if (n == static_cast<double>(static_cast<long long>(n)))
            {
                out[key] = std::to_string(static_cast<long long>(n));
            }
            else
            {
                out[key] = std::to_string(n);
            }
        }
        else
        {
            out[key] = value.serialize();
        }
    }
    return out;
}
} // namespace

ConfigStore::ConfigStore(Config cfg, std::map<std::string, ValueOrigin> origin, std::map<std::string, std::string> fileLayer)
    : cfg_(std::move(cfg))
    , origin_(std::move(origin))
    , file_(std::move(fileLayer))
{
    for (auto const& [key, where] : origin_)
    {
        if (where == ValueOrigin::Env)
        {
            auto const map = configToMap(cfg_);
            auto const it = map.find(key);
            if (it != map.end())
            {
                env_[key] = it->second;
            }
        }
    }
}

Config ConfigStore::get() const
{
    std::lock_guard const lock{mu_};
    return cfg_;
}

std::map<std::string, ValueOrigin> ConfigStore::origins() const
{
    std::lock_guard const lock{mu_};
    return origin_;
}

bool ConfigStore::restartRequired() const
{
    std::lock_guard const lock{mu_};
    return restart_;
}

Config ConfigStore::updateFile(std::map<std::string, std::string> const& patch, bool* restart)
{
    std::lock_guard const lock{mu_};
    for (auto const& [key, value] : patch)
    {
        if (isEnvironmentOnlyKey(key))
        {
            throw ConfigError(key + " can only be set in the environment");
        }
        auto const it = origin_.find(key);
        if (it != origin_.end() && it->second == ValueOrigin::Env)
        {
            throw ConfigError(key + " is set by the environment and is read-only");
        }
        file_[key] = value;
        if (!isRuntimeKey(key))
        {
            restart_ = true;
        }
    }
    auto const keptFile = cfg_.config_file;
    auto const keptAdminRebuild = cfg_.mirror_admin_rebuild; // environment-only, from the start
    cfg_ = loadLayered(file_, env_, &origin_);
    cfg_.mirror_admin_rebuild = keptAdminRebuild;
    if (cfg_.config_file.empty())
    {
        cfg_.config_file = keptFile;
    }
    persistUnlocked();
    if (restart != nullptr)
    {
        *restart = restart_;
    }
    return cfg_;
}

void ConfigStore::importDocument(std::map<std::string, std::string> const& doc)
{
    std::lock_guard const lock{mu_};
    auto const keys = configKeys();
    std::set<std::string> known(keys.begin(), keys.end());
    std::map<std::string, std::string> next;
    for (auto const& [key, value] : doc)
    {
        if (known.count(key) == 0)
        {
            continue;
        }
        auto const origin = origin_.find(key);
        if (origin != origin_.end() && origin->second == ValueOrigin::Env)
        {
            continue;
        }
        next[key] = value;
        if (!isRuntimeKey(key))
        {
            restart_ = true;
        }
    }
    file_ = std::move(next);
    auto const keptFile = cfg_.config_file;
    auto const keptAdminRebuild = cfg_.mirror_admin_rebuild; // environment-only, from the start
    cfg_ = loadLayered(file_, env_, &origin_);
    cfg_.mirror_admin_rebuild = keptAdminRebuild;
    if (cfg_.config_file.empty())
    {
        cfg_.config_file = keptFile;
    }
    persistUnlocked();
}

void ConfigStore::replaceFile(std::map<std::string, std::string> const& fileLayer)
{
    std::lock_guard const lock{mu_};
    file_ = fileLayer;
    for (auto const& [key, _] : file_)
    {
        if (isEnvironmentOnlyKey(key))
        {
            throw ConfigError(key + " can only be set in the environment");
        }
        if (origin_.count(key) && origin_[key] == ValueOrigin::Env)
        {
            throw ConfigError(key + " is set by the environment and is read-only");
        }
        if (!isRuntimeKey(key))
        {
            restart_ = true;
        }
    }
    auto const keptFile = cfg_.config_file;
    auto const keptAdminRebuild = cfg_.mirror_admin_rebuild; // environment-only, from the start
    cfg_ = loadLayered(file_, env_, &origin_);
    cfg_.mirror_admin_rebuild = keptAdminRebuild;
    if (cfg_.config_file.empty())
    {
        cfg_.config_file = keptFile;
    }
    persistUnlocked();
}

std::string ConfigStore::exportJson() const
{
    std::lock_guard const lock{mu_};
    return configToJson(cfg_);
}

std::string ConfigStore::exportEnv() const
{
    std::lock_guard const lock{mu_};
    return configToEnv(cfg_);
}

void ConfigStore::persistUnlocked()
{
    if (cfg_.config_file.empty())
    {
        return;
    }
    picojson::object obj;
    for (auto const& [key, value] : file_)
    {
        if (key == "PEERS" || key == "NMOS_TAGS")
        {
            std::string err;
            auto parsed = json::parse(value, &err);
            obj[key] = err.empty() ? parsed : picojson::value(value);
        }
        else
        {
            obj[key] = picojson::value(value);
        }
    }
    auto const path = std::filesystem::path(cfg_.config_file);
    auto const tmp = path.string() + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        if (!out)
        {
            throw ConfigError("cannot write " + tmp);
        }
        out << picojson::value(obj).serialize(true);
        out.flush();
        // A write that failed (full disk) must not replace the good file. 1.7.6 renamed whatever was there.
        if (!out)
        {
            throw ConfigError("cannot write " + tmp);
        }
    }
    if (int const fd = ::open(tmp.c_str(), O_RDONLY | O_CLOEXEC); fd >= 0)
    {
        ::fsync(fd);
        ::close(fd);
    }
    std::filesystem::rename(tmp, path);
    log::info("config_saved", {{"path", path.string()}});
}

std::map<std::string, std::string> loadConfigFile(std::string const& path)
{
    if (path.empty())
    {
        return {};
    }
    std::ifstream in(path);
    if (!in)
    {
        throw ConfigError("cannot read config file " + path);
    }
    std::stringstream buffer;
    buffer << in.rdbuf();
    return jsonObjectToMap(buffer.str());
}
} // namespace mfa
