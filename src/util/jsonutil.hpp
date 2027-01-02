#pragma once

#include <exception>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <picojson/picojson.h>

namespace mfa::json
{
// picojson parses by recursion and has no limit: very deep nesting would overflow the stack.
inline bool tooDeep(std::string_view text, int limit = 64)
{
    int depth = 0;
    bool inString = false;
    for (std::size_t i = 0; i < text.size(); ++i)
    {
        auto const c = text[i];
        if (inString)
        {
            if (c == '\\')
            {
                ++i;
            }
            else if (c == '"')
            {
                inString = false;
            }
        }
        else if (c == '"')
        {
            inString = true;
        }
        else if (c == '[' || c == '{')
        {
            if (++depth > limit)
            {
                return true;
            }
        }
        else if (c == ']' || c == '}')
        {
            --depth;
        }
    }
    return false;
}

inline picojson::value parse(std::string_view text, std::string* error = nullptr)
{
    if (tooDeep(text))
    {
        if (error != nullptr)
        {
            *error = "JSON is nested deeper than 64 levels";
        }
        return picojson::value();
    }
    picojson::value root;
    std::string copy(text);
    std::string err;
    try
    {
        err = picojson::parse(root, copy);
    }
    catch (std::exception const& ex)
    {
        // picojson throws on a number outside the range of a double (e.g. 1e999). Such input is
        // unreadable, not a reason to end the thread that parses it. The message may be empty, so a
        // fixed one is used when it is.
        err = ex.what();
        if (err.empty())
        {
            err = "JSON number is out of range";
        }
    }
    if (!err.empty())
    {
        if (error != nullptr)
        {
            *error = err;
        }
        return picojson::value();
    }
    return root;
}

inline std::string stringify(picojson::value const& value)
{
    return value.serialize();
}

inline std::optional<std::string> asString(picojson::object const& obj, char const* key)
{
    auto const it = obj.find(key);
    if (it == obj.end() || !it->second.is<std::string>())
    {
        return std::nullopt;
    }
    return it->second.get<std::string>();
}

inline std::optional<bool> asBool(picojson::object const& obj, char const* key)
{
    auto const it = obj.find(key);
    if (it == obj.end() || !it->second.is<bool>())
    {
        return std::nullopt;
    }
    return it->second.get<bool>();
}

inline std::optional<double> asNumber(picojson::object const& obj, char const* key)
{
    auto const it = obj.find(key);
    if (it == obj.end() || !it->second.is<double>())
    {
        return std::nullopt;
    }
    return it->second.get<double>();
}

inline picojson::object objectOrEmpty(picojson::value const& value)
{
    if (!value.is<picojson::object>())
    {
        return {};
    }
    return value.get<picojson::object>();
}

inline std::string stringField(picojson::value const& value, char const* key, std::string const& fallback = {})
{
    if (!value.is<picojson::object>())
    {
        return fallback;
    }
    if (auto s = asString(value.get<picojson::object>(), key))
    {
        return *s;
    }
    return fallback;
}
} // namespace mfa::json
