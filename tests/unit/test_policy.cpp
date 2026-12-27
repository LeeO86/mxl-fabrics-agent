#include <doctest/doctest.h>

#include "inventory/model.hpp"
#include "replication/policy.hpp"
#include "util/net.hpp"

#include <filesystem>
#include <cstring>
#include <fstream>

using namespace mfa;
using namespace std::chrono_literals;

namespace
{
void writeFile(std::filesystem::path const& path, std::string const& text)
{
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path) << text;
}
} // namespace

TEST_CASE("retry backoff doubles from 250 ms up to 30 s")
{
    CHECK(nextBackoff(0ms) == 250ms);
    CHECK(nextBackoff(250ms) == 500ms);
    CHECK(nextBackoff(20000ms) == 30000ms);
    CHECK(nextBackoff(30000ms) == 30000ms);
}

TEST_CASE("a destination rebuilds only when grains are due and none came")
{
    StallInput in;
    in.sinceGrain = 60s;
    CHECK_FALSE(shouldRebuild(in)); // nothing says grains are due: an idle origin

    in.originMoved = true;
    in.sinceGrain = 4s;
    CHECK_FALSE(shouldRebuild(in));
    in.sinceGrain = 6s;
    CHECK(shouldRebuild(in));
    in.stalls = 1;
    CHECK_FALSE(shouldRebuild(in)); // 10 s after one rebuild in a row
    in.stalls = 9;
    in.sinceGrain = 39s;
    CHECK_FALSE(shouldRebuild(in)); // at most 40 s
    in.sinceGrain = 41s;
    CHECK(shouldRebuild(in));

    StallInput source;
    source.sourceError = true; // the source reports a transfer that does not complete
    source.sinceGrain = 500ms;
    CHECK_FALSE(shouldRebuild(source));
    source.sinceGrain = 1500ms;
    CHECK(shouldRebuild(source));

    StallInput dest;
    dest.destError = true;
    dest.sinceGrain = 5500ms;
    CHECK(shouldRebuild(dest));
}

TEST_CASE("a destination that closed its target after a failed read sets it up again after 1 s")
{
    // The target is gone (a failed accept, 1.7.1): nothing listens, so there is no reason to wait 5 s.
    StallInput closed;
    closed.destError = true;
    closed.destClosed = true;
    closed.sinceGrain = 500ms;
    CHECK_FALSE(shouldRebuild(closed));
    closed.sinceGrain = 1500ms;
    CHECK(shouldRebuild(closed));
    // A target that fails again right after each rebuild backs off: 2 s, 4 s, 8 s at most.
    closed.stalls = 1;
    CHECK_FALSE(shouldRebuild(closed));
    closed.sinceGrain = 2500ms;
    CHECK(shouldRebuild(closed));
    closed.stalls = 7;
    closed.sinceGrain = 7900ms;
    CHECK_FALSE(shouldRebuild(closed));
    closed.sinceGrain = 8100ms;
    CHECK(shouldRebuild(closed));
}

TEST_CASE("a re-created or deleted origin flow is seen by its inode")
{
    auto const dir = std::filesystem::temp_directory_path() / "mfa-origin-test";
    std::filesystem::remove_all(dir);
    auto const data = dir / "data";
    writeFile(data, "first");
    auto const inode = fileInode(data.string());
    CHECK(inode != 0);
    CHECK(originChange(data.string(), inode).empty());

    // A new file in its place (created while the old one exists, so the inode differs).
    writeFile(dir / "next", "second");
    std::filesystem::rename(dir / "next", data);
    CHECK(originChange(data.string(), inode) == "origin flow re-created");

    std::filesystem::remove(data);
    CHECK(originChange(data.string(), inode) == "origin flow deleted");
    CHECK(fileInode(data.string()) == 0);
    std::filesystem::remove_all(dir);
}

TEST_CASE("a source passes over origin indexes the writer never wrote")
{
    // Head 105; the writer jumped from 101 to 105 and MXL marked 102-104 invalid with no valid slice.
    CHECK(originGap(102, 105, true, true, 102));
    CHECK_FALSE(originGap(101, 105, true, false, 101)); // a written grain
    CHECK_FALSE(originGap(105, 105, true, true, 105));  // the head is sent, also when invalid
    CHECK_FALSE(originGap(106, 105, false, false, 0));  // not written yet: wait for it
    // A slot that still holds an older grain (a writer that opened the flow again).
    CHECK(originGap(103, 105, true, false, 93));
    // Below the head and not complete: never written (a slot of a new flow).
    CHECK(originGap(103, 105, false, false, 0));
    // Nothing written at all.
    CHECK_FALSE(originGap(103, UINT64_MAX, false, false, 0));
}

TEST_CASE("the origin that is being written wins when several hosts hold a flow")
{
    std::vector<OriginCandidate> stale{{"mxl-host-01", true, false}, {"mxl-host-03", true, true}};
    CHECK(chooseOrigin(stale, "") == "mxl-host-03");
    CHECK(chooseOrigin(stale, "mxl-host-01") == "mxl-host-03");

    std::vector<OriginCandidate> writer{{"b", false, false}, {"c", true, false}};
    CHECK(chooseOrigin(writer, "b") == "c");

    std::vector<OriginCandidate> equal{{"c", true, true}, {"b", true, true}};
    CHECK(chooseOrigin(equal, "") == "b");  // lowest host id
    CHECK(chooseOrigin(equal, "c") == "c"); // the current choice stays
    CHECK(chooseOrigin({}, "x").empty());
}

TEST_CASE("a flow is live when its head is at the current time")
{
    double const tai = 1.8e9;
    CHECK(headIsLive(static_cast<std::uint64_t>(tai * 50), 50, 1, tai));
    CHECK(headIsLive(static_cast<std::uint64_t>(tai * 50) - 100, 50, 1, tai)); // 2 s behind
    CHECK_FALSE(headIsLive(static_cast<std::uint64_t>(tai * 50) - 86400 * 50, 50, 1, tai)); // a day old
    CHECK(headIsLive(static_cast<std::uint64_t>(tai * 48000), 48000, 1, tai));             // audio, samples
    CHECK_FALSE(headIsLive(0, 50, 1, tai));
    CHECK_FALSE(headIsLive(UINT64_MAX, 50, 1, tai));
}

TEST_CASE("fabric link state from carrier and RDMA counters")
{
    auto const root = std::filesystem::temp_directory_path() / "mfa-link-test";
    std::filesystem::remove_all(root);
    auto const net = (root / "net").string();
    auto const ib = (root / "ib").string();

    CHECK(fabricLink("", net, ib).up); // no address: nothing to check

    writeFile(root / "net" / "eth9" / "carrier", "1\n");
    auto up = fabricLink("eth9", net, ib);
    CHECK(up.up);
    CHECK(up.netdev == "eth9");
    CHECK(up.rdmaDevice.empty());
    CHECK_FALSE(up.retransmits);

    std::filesystem::create_directories(root / "net" / "eth9" / "device" / "infiniband" / "rocep9s0f1");
    writeFile(root / "ib" / "rocep9s0f1" / "ports" / "1" / "hw_counters" / "RetransSegs", "4414632\n");
    writeFile(root / "net" / "eth9" / "carrier", "0\n");
    writeFile(root / "net" / "eth9" / "operstate", "down\n");
    auto down = fabricLink("eth9", net, ib);
    CHECK_FALSE(down.up);
    CHECK(down.error == "no carrier on eth9 (down)");
    CHECK(down.rdmaDevice == "rocep9s0f1");
    REQUIRE(down.retransmits);
    CHECK(*down.retransmits == 4414632);

    // An address no local interface holds (irdma: "Failed to get source interface information").
    auto gone = fabricLink("198.51.100.77", net, ib);
    CHECK_FALSE(gone.up);
    CHECK(gone.error == "source interface unavailable: no local interface has 198.51.100.77");
    std::filesystem::remove_all(root);
}

TEST_CASE("a provider without an interface for a held address lists its interfaces again")
{
    auto const root = std::filesystem::temp_directory_path() / "mfa-rescan-test";
    std::filesystem::remove_all(root);
    auto const net = (root / "net").string();
    auto const ib = (root / "ib").string();

    writeFile(root / "net" / "eth9" / "carrier", "1\n");
    auto up = fabricLink("eth9", net, ib);
    CHECK(rescanDue(up.up, up.netdev, 1h)); // the address is back with carrier: a stale list
    CHECK_FALSE(rescanDue(up.up, up.netdev, 4s)); // at most once per 5 s
    CHECK(rescanDue(up.up, up.netdev, 5s));

    writeFile(root / "net" / "eth9" / "carrier", "0\n");
    auto noCarrier = fabricLink("eth9", net, ib);
    CHECK_FALSE(rescanDue(noCarrier.up, noCarrier.netdev, 1h)); // link_down, not a stale list

    auto gone = fabricLink("198.51.100.77", net, ib);
    CHECK_FALSE(rescanDue(gone.up, gone.netdev, 1h)); // no interface holds the address

    auto none = fabricLink("", net, ib);
    CHECK_FALSE(rescanDue(none.up, none.netdev, 1h)); // no address configured
    std::filesystem::remove_all(root);
}

TEST_CASE("indexesToMs: samples over the sample rate, grains times the grain period")
{
    // 2 ch 48 kHz audio: 47 batches of 1 sample were "47 grains" but are under 1 ms.
    CHECK(indexesToMs(47, 48000, 1) == doctest::Approx(0.979).epsilon(1e-9));
    CHECK(indexesToMs(48, 48000, 1) == doctest::Approx(1.0));
    CHECK(indexesToMs(480, 48000, 1) == doctest::Approx(10.0));
    // Video: grains times the grain period.
    CHECK(indexesToMs(2, 50, 1) == doctest::Approx(40.0));
    CHECK(indexesToMs(1, 60000, 1001) == doctest::Approx(16.683));
    CHECK(indexesToMs(3, 30000, 1001) == doctest::Approx(100.1));
    CHECK(indexesToMs(0, 50, 1) == 0.0);
    // A rate that is not set gives no lag rather than a division by zero.
    CHECK(indexesToMs(10, 0, 1) == 0.0);
    CHECK(indexesToMs(10, 50, 0) == 0.0);
}

namespace
{
// A flow directory as MXL lays it out, with only the bytes readFlowLayout reads: `ring` grains of
// `fileBytes` whose headers say `grainSize` payload bytes and `slices` slices.
std::string makeFlow(std::string const& name, std::uint32_t format, std::uint32_t ring, std::uint32_t grainSize, std::uint16_t slices,
    std::uint64_t fileBytes)
{
    auto const dir = std::filesystem::temp_directory_path() / ("mfa-layout-" + name + ".mxl-flow");
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir / "grains");
    std::string data(2048, '\0');
    auto put = [](std::string& buf, std::size_t offset, std::uint32_t value) { std::memcpy(buf.data() + offset, &value, sizeof(value)); };
    put(data, 0, 1);
    put(data, 24, format);
    if (format == 2)
    {
        put(data, 136, 2);    // channels
        put(data, 140, ring); // buffer length
    }
    else
    {
        put(data, 136, 5120); // slice size of the first plane
        put(data, 152, ring);
    }
    std::ofstream(dir / "data", std::ios::binary) << data;
    for (std::uint32_t i = 0; format != 2 && i < ring; ++i)
    {
        std::string header(8192, '\0');
        put(header, 20, grainSize);
        std::memcpy(header.data() + 24, &slices, sizeof(slices));
        auto const path = dir / "grains" / ("data." + std::to_string(i));
        std::ofstream(path, std::ios::binary) << header;
        std::filesystem::resize_file(path, fileBytes);
    }
    return dir.string();
}

void removeFlows()
{
    for (auto const* name : {"video", "audio", "origin", "mirror", "large", "mixed"})
    {
        std::filesystem::remove_all(std::filesystem::temp_directory_path() / (std::string("mfa-layout-") + name + ".mxl-flow"));
    }
}
} // namespace

TEST_CASE("the layout of a flow is read from its files and survives its one line")
{
    auto const dir = makeFlow("video", 1, 4, 5529600, 1080, 5537792);
    auto const layout = readFlowLayout(dir);
    CHECK(layout.inode == fileInode(dir + "/data"));
    CHECK(layout.ring == 4);
    CHECK(layout.sliceSize == 5120);
    CHECK(layout.grainSizeMin == 5529600);
    CHECK(layout.grainSizeMax == 5529600);
    CHECK(layout.slicesMin == 1080);
    CHECK(layout.fileMax == 5537792);
    auto const text = layoutText(layout);
    CHECK(text == "inode=" + std::to_string(layout.inode) + " ring=4 slice=5120 grain_size=5529600 slices=1080 grain_file=5537792");
    auto const parsed = parseLayoutText(text);
    CHECK(parsed.inode == layout.inode);
    CHECK(parsed.grainSizeMax == 5529600);
    CHECK(parsed.slicesMin == 1080);
    CHECK(parsed.fileMin == 5537792);
    CHECK(layoutMismatch(layout, layout).empty());
    CHECK(layoutMismatch(layout, FlowLayout{}).empty());

    auto const audio = readFlowLayout(makeFlow("audio", 2, 96256, 0, 0, 0));
    CHECK(audio.ring == 96256);
    CHECK(layoutText(audio) == "inode=" + std::to_string(audio.inode) + " ring=96256");
    CHECK(layoutMismatch(audio, audio).empty());

    CHECK(layoutText(readFlowLayout("/nonexistent/flow.mxl-flow")).empty());
    removeFlows();
}

TEST_CASE("grains that do not fit are named")
{
    auto const origin = readFlowLayout(makeFlow("origin", 1, 4, 5529600, 1080, 5537792));
    // A mirror created for half the lines.
    auto const mirror = readFlowLayout(makeFlow("mirror", 1, 4, 2764800, 540, 2772992));
    CHECK(layoutMismatch(origin, mirror) == "an origin grain has 5529600 payload bytes, a mirror grain file holds 2764800");
    CHECK(layoutMismatch(mirror, origin).empty()); // smaller grains fit
    // A writer that committed a payload size its grain files do not hold.
    auto const tooLarge = readFlowLayout(makeFlow("large", 1, 4, 5533696, 1080, 5537792));
    CHECK(layoutMismatch(tooLarge, FlowLayout{}) == "an origin grain header says 5533696 payload bytes, its file holds 5529600");
    CHECK(tooLarge.oversized());
    CHECK_FALSE(origin.oversized());
    CHECK_FALSE(FlowLayout{}.oversized());
    // Headers that differ from grain to grain.
    auto const dir = makeFlow("mixed", 1, 4, 5529600, 1080, 5537792);
    std::uint32_t const half = 2764800;
    {
        std::fstream grain(dir + "/grains/data.2", std::ios::binary | std::ios::in | std::ios::out);
        grain.seekp(20);
        grain.write(reinterpret_cast<char const*>(&half), sizeof(half));
    }
    auto const mixed = readFlowLayout(dir);
    CHECK(layoutText(mixed).find("grain_size=2764800..5529600") != std::string::npos);
    CHECK(layoutMismatch(mixed, origin) == "an origin grain header says 2764800 payload bytes, its file holds 5529600");
    // What MXL Fabrics copies into the mirror: a target set up from these headers is too short for a whole grain.
    CHECK(layoutMismatch(origin, mixed) == "a mirror grain header says 2764800 payload bytes, its file holds 5529600");
    // The headers are put back to what the files hold: the one changed, then none.
    CHECK(repairGrainHeaders(dir) == 1);
    CHECK(repairGrainHeaders(dir) == 0);
    auto const repaired = readFlowLayout(dir);
    CHECK(repaired.grainSizeMin == 5529600);
    CHECK(repaired.grainSizeMax == 5529600);
    CHECK(layoutMismatch(origin, repaired).empty());
    CHECK(repairGrainHeaders("/nonexistent/flow.mxl-flow") == 0);
    CHECK(parseLayoutText(layoutText(mixed)).grainSizeMin == half);
    removeFlows();
}

TEST_CASE("a replication is failing from the third failure in 60 s, logged once and then every 10 minutes")
{
    FailureWindow window;
    auto const t0 = std::chrono::steady_clock::now();
    window.note(t0);
    window.note(t0 + 10s);
    CHECK_FALSE(window.failing(t0 + 10s));
    CHECK_FALSE(window.logDue(t0 + 10s));
    window.note(t0 + 20s);
    CHECK(window.failing(t0 + 20s));
    CHECK(window.logDue(t0 + 20s));
    CHECK_FALSE(window.logDue(t0 + 21s));
    // Two a second for ten minutes: one more line.
    for (int i = 1; i <= 1200; ++i)
    {
        window.note(t0 + 20s + i * 500ms);
        CHECK(window.logDue(t0 + 20s + i * 500ms) == (i == 1200));
    }
    // Over: 60 s without a failure.
    CHECK_FALSE(window.failing(t0 + 20s + 600s + 61s));
    CHECK(window.count(t0 + 20s + 600s + 61s) == 0);
}
