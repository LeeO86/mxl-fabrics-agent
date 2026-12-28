#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace mfa
{
// Wait before the next try of a failed target setup or handshake: doubles from 250 ms up to 30 s.
std::chrono::milliseconds nextBackoff(std::chrono::milliseconds current);

// A destination link without a new grain, as the destination sees it on a reconcile pass.
struct StallInput
{
    std::chrono::steady_clock::duration sinceGrain{}; // since the last new grain or the target setup
    std::uint64_t stalls = 0;                         // rebuilds in a row without a new grain
    bool destError = false;                           // the destination's target reports errors
    bool sourceError = false;                         // the source answered "error" (its transfers do not complete)
    bool originMoved = false;                         // the origin was written more than 1 s after the last grain
    bool destClosed = false;                          // the destination released its target after a failed read
};

// True when the destination should set its target up again: something says grains are due (an
// error on either side, or an origin that moves on) and none came for 5 s, or 1 s when the source
// reports the error or the destination closed its target (nothing listens any more). The wait doubles
// with each rebuild in a row, three times at most.
bool shouldRebuild(StallInput const& in);

// True when `index`, the grain a source wants to send next, is one its origin never wrote while a later
// grain exists (`head`, UINT64_MAX while none is written). A writer that skips indexes (one that is
// late and jumps to the current grain) leaves them: MXL marks them invalid with no valid slice when the
// writer opens the next grain (`invalidEmpty`); a slot that still holds another index (`slotIndex`, a
// writer that opened the flow again) or that is not complete below the head (`!readable`) was not
// written either. The head itself is the writer's latest grain and is sent, also when it is invalid.
bool originGap(std::uint64_t index, std::uint64_t head, bool readable, bool invalidEmpty, std::uint64_t slotIndex);

// True when a provider that has no interface for a local fabric address should list its interfaces
// again: a local interface holds the address and has carrier (`linkUp`, `netdev` from fabricLink), and the
// last new list is at least 5 s old. libfabric's verbs provider keeps the list of its first fi_getinfo.
bool rescanDue(bool linkUp, std::string const& netdev, std::chrono::steady_clock::duration sinceLast);

// Inode of a file, 0 when it does not exist.
std::uint64_t fileInode(std::string const& path);

// Empty while `dataFile` is still the file a reader opened (`inode`), else why not: the writer
// released the flow (MXL deletes it with its last writer) or a writer created it again.
std::string originChange(std::string const& dataFile, std::uint64_t inode);

// What a grain transfer takes from the files of a discrete flow. MXL Fabrics registers each grain of the
// origin with the payload size in that grain's header and writes it into the mirror's grain, registered the
// same way; the slices come from the flow's header and the first grain. A continuous flow only has `inode`
// and `ring`.
struct FlowLayout
{
    std::uint64_t inode = 0;        // of the flow's data file, 0 = no flow there
    std::uint32_t ring = 0;         // grains, or samples per channel of a continuous flow
    std::uint32_t sliceSize = 0;    // bytes of a slice of the first plane
    std::uint32_t grainSizeMin = 0; // payload size in the grain headers, smallest and largest
    std::uint32_t grainSizeMax = 0;
    std::uint32_t slicesMin = 0;    // slices of a whole grain in the grain headers
    std::uint32_t slicesMax = 0;
    std::uint64_t fileMin = 0;      // size of the grain files
    std::uint64_t fileMax = 0;
    // A grain header that says more payload than its file holds: a transfer of that grain would read
    // and write past the files.
    bool oversized() const { return fileMax != 0 && grainSizeMax + std::uint64_t{8192} > fileMin; }
};

// Reads the layout from a flow's directory (`<domain>/<flow id>.mxl-flow`).
FlowLayout readFlowLayout(std::string const& flowDir);

// Sets the payload size in every grain header of a mirror flow to what its grain file holds, and returns the
// headers changed. MXL Fabrics registers each grain of a target with the size in its header and copies the
// origin's header there with every grain: a header that says less leaves a region too short for a whole grain.
std::size_t repairGrainHeaders(std::string const& flowDir);

// One line for the log and the API, e.g. "inode=42 ring=50 slice=5120 grain_size=5529600 slices=1080
// grain_file=5537792"; "a..b" where the grains differ. Empty without a flow.
std::string layoutText(FlowLayout const& layout);

// The layout from its one line (what a peer sent); unknown parts stay 0.
FlowLayout parseLayoutText(std::string const& text);

// Why grains of `origin` do not fit `mirror` (or the origin's own files), empty when they do or when one of
// the two is not known.
std::string layoutMismatch(FlowLayout const& origin, FlowLayout const& mirror);

// Failures of one replication in the last 60 s. `failing()` from the third on; `logDue()` once when that
// starts and then every 10 minutes while it goes on, so an endless row of restarts leaves one line with
// the facts instead of none.
class FailureWindow
{
public:
    void note(std::chrono::steady_clock::time_point now);
    std::size_t count(std::chrono::steady_clock::time_point now) const;
    bool failing(std::chrono::steady_clock::time_point now) const { return count(now) >= 3; }
    bool logDue(std::chrono::steady_clock::time_point now);

private:
    std::vector<std::chrono::steady_clock::time_point> times_;
    std::chrono::steady_clock::time_point loggedAt_{};
};

struct OriginCandidate
{
    std::string host;
    bool active = false; // a writer holds the flow
    bool live = false;   // its head is at the current time (it is being written)
};

// The host to replicate a flow from when several hosts hold it (a function moved to another host and
// left its domain behind): a live origin before one with a writer before the rest. Among equals the
// current choice stays, else the lowest host id.
std::string chooseOrigin(std::vector<OriginCandidate> const& candidates, std::string const& current);

// Milliseconds that `indexes` cover at a flow's index rate (`numerator`/`denominator` per second):
// grains times the grain period for a discrete flow, samples over the sample rate for a continuous
// one, rounded to whole microseconds. 0 for a rate that is not positive.
double indexesToMs(std::uint64_t indexes, std::int64_t numerator, std::int64_t denominator);
} // namespace mfa
