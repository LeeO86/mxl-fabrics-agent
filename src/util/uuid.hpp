#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace mfa
{
struct Uuid
{
    std::uint8_t bytes[16]{};

    std::string str() const;
    bool isNil() const;
};

std::optional<Uuid> parseUuid(std::string_view text);
// True when the text is a UUID. A domain or flow id must be one before it reaches a file path.
bool isUuid(std::string_view text);
// A domain or flow id as this agent compares it: a UUID in lower case, anything else as it is.
std::string canonicalId(std::string const& text);
Uuid uuidV4();
Uuid uuidV5(Uuid const& namespaceId, std::string_view name);

inline Uuid nodeIdForHost(std::string_view hostId)
{
    // UUID namespace for this agent's stable Node id.
    static constexpr Uuid ns = {{0x6d, 0x78, 0x6c, 0x2d, 0x66, 0x61, 0x62, 0x72, 0x69, 0x63, 0x73, 0x2d, 0x61, 0x67, 0x65, 0x6e}};
    return uuidV5(ns, hostId);
}

// NMOS_SEED when set, otherwise HOST_ID. Unset seed keeps the historical node id.
inline std::string nmosNodeId(std::string_view seed, std::string_view hostId)
{
    return nodeIdForHost(seed.empty() ? hostId : seed).str();
}
} // namespace mfa
