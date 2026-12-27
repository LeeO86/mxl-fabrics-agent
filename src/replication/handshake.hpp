#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace mfa
{
struct TargetSlot
{
    std::string dest_host_id;
    std::string target_info;
    std::string state = "pending";
};

struct SourceReplication
{
    std::string id;
    std::string domain_id;
    std::string flow_id;
    std::string local_addr;
    std::string provider;
    std::vector<TargetSlot> targets;
};

struct PostRequest
{
    std::string domain_id;
    std::string flow_id;
    std::string dest_host_id;
    std::string target_info;
    std::string local_addr;
    std::string provider;
    // The mirror's files when the destination set its target up (layoutText): what the target's regions hold.
    std::string mirror_layout;
};

struct PostResult
{
    int status = 201;
    std::string replication_id;
    std::string state;
    std::string error; // the source's last error for this replication, so the destination shows it
    bool created = false;
    bool replaced = false;
    // The origin flow's head index, so the destination can tell a dead link from a source
    // that writes nothing (a holder without a signal).
    std::optional<std::uint64_t> origin_head;
    // The origin flow's files as layoutText gives them, so the destination can compare them with its mirror.
    std::string origin_layout;
    // The source keeps losing this connection (three times in 60 s): the destination's target only sees no grains.
    bool failing = false;
};

// Idempotent source-side handshake table. Same (flow_id, dest_host_id) returns
// the existing replication. A changed target_info replaces that target in place.
class HandshakeTable
{
public:
    PostResult post(PostRequest const& request);
    bool eraseTarget(std::string const& replicationId, std::string const& destHostId);
    std::optional<SourceReplication> find(std::string const& replicationId) const;
    std::vector<SourceReplication> list() const;
    void setTargetState(std::string const& replicationId, std::string const& destHostId, std::string const& state);

private:
    std::vector<SourceReplication> rows_;
};
} // namespace mfa
