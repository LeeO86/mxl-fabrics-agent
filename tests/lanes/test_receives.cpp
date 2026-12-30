// The MXL patch docker/patches/mxl-posted-receives.patch and the memory regions of an audio source, with the calls into
// libfabric counted (fabric_shim.hpp). That a NIC takes the writes can only be tested on one.
#include <doctest/doctest.h>

#include "fabric/domain.hpp"
#include "fabric_shim.hpp"

#include <mxl/fabrics.h>
#include <mxl/flow.h>
#include <mxl/mxl.h>
#include <mxl/time.h>

#include <fcntl.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace mfa;
namespace fs = std::filesystem;

namespace
{
std::string const kData = R"({"id":"5f1e0a52-7c41-4d6e-9b3a-1c2d3e4f5a6c","label":"receives","description":"temporary flow",)"
                          R"("format":"urn:x-nmos:format:data","media_type":"video/smpte291","grain_rate":{"numerator":50,"denominator":1},)"
                          R"("tags":{"urn:x-nmos:tag:grouphint/v1.0":["receives:Data"]}})";
std::string const kAudioId = "5f1e0a52-7c41-4d6e-9b3a-1c2d3e4f5a6d";
std::string const kAudio = R"({"id":"5f1e0a52-7c41-4d6e-9b3a-1c2d3e4f5a6d","label":"regions","description":"temporary flow",)"
                           R"("format":"urn:x-nmos:format:audio","media_type":"audio/float32","sample_rate":{"numerator":48000,"denominator":1},)"
                           R"("channel_count":2,"bit_depth":32,"parents":[],"tags":{"urn:x-nmos:tag:grouphint/v1.0":["regions:Audio"]}})";

struct TempDomain
{
    fs::path path;

    explicit TempDomain(char const* name, int historyMs)
        : path(fs::temp_directory_path() / ("mfa-receives-" + std::to_string(::getpid()) + "-" + name))
    {
        fs::create_directories(path);
        std::ofstream(path / "domain_def.json") << R"({"id":"0b9b8f7e-1a2b-4c3d-8e9f-0a1b2c3d4e5f"})";
        std::ofstream(path / "options.json") << R"({"urn:x-mxl:option:history_duration/v1.0":)" << historyMs << "000000}";
    }

    ~TempDomain()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

bool waitFor(std::function<bool()> const& done)
{
    auto const end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!done())
    {
        if (std::chrono::steady_clock::now() > end)
        {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

// MXL logs to standard output.
struct Output
{
    fs::path file = fs::temp_directory_path() / ("mfa-receives-" + std::to_string(::getpid()) + ".log");
    int saved;

    Output()
    {
        std::fflush(stdout);
        saved = ::dup(1);
        int const fd = ::open(file.c_str(), O_CREAT | O_TRUNC | O_WRONLY, 0600);
        ::dup2(fd, 1);
        ::close(fd);
    }

    ~Output()
    {
        std::fflush(stdout);
        ::dup2(saved, 1);
        ::close(saved);
        std::error_code ec;
        fs::remove(file, ec);
    }

    int count(std::string const& text) const
    {
        std::fflush(stdout);
        std::stringstream all;
        all << std::ifstream(file).rdbuf();
        auto const log = all.str();
        int n = 0;
        for (auto at = log.find(text); at != std::string::npos; at = log.find(text, at + 1))
        {
            ++n;
        }
        return n;
    }
};

mxlFabricsInterfaceConfig loopback(char const* port)
{
    mxlFabricsInterfaceConfig config{};
    config.version = MXL_FABRICS_API_VERSION;
    config.provider = MXL_FABRICS_PROVIDER_TCP;
    config.caps.version = MXL_FABRICS_API_VERSION;
    config.caps.flags = MXL_FABRICS_IFACE_CAP_REMOTE_WRITE;
    config.address.node = "127.0.0.1";
    config.address.service = port;
    return config;
}

// One data flow from one MXL domain to another, every read and transfer made by the test.
struct Link
{
    TempDomain origin;
    TempDomain mirror;
    mxlInstance from = nullptr;
    mxlInstance to = nullptr;
    mxlFabricsInstance fabricFrom = nullptr;
    mxlFabricsInstance fabricTo = nullptr;
    mxlFlowWriter source = nullptr;
    mxlFlowWriter sink = nullptr;
    mxlFlowReader reader = nullptr;
    mxlFabricsTarget target = nullptr;
    mxlFabricsInitiator initiator = nullptr;
    mxlFabricsTargetInfo info = nullptr;
    mxlFlowConfigInfo config{};
    std::uint64_t next = 0;

    explicit Link(int historyMs)
        : origin("a", historyMs)
        , mirror("b", historyMs)
    {
        shim::needReceives = true;
        shim::posted = 0;
        shim::refused = 0;
        shim::written = 0;
        from = mxlCreateInstance(origin.path.c_str(), "");
        to = mxlCreateInstance(mirror.path.c_str(), "");
        bool created = false;
        REQUIRE(mxlCreateFlowWriter(from, kData.c_str(), nullptr, &source, &config, &created) == MXL_STATUS_OK);
        REQUIRE(mxlCreateFlowWriter(to, kData.c_str(), nullptr, &sink, &config, &created) == MXL_STATUS_OK);
        REQUIRE(mxlFabricsCreateInstance(from, nullptr, &fabricFrom) == MXL_STATUS_OK);
        REQUIRE(mxlFabricsCreateInstance(to, nullptr, &fabricTo) == MXL_STATUS_OK);
        REQUIRE(mxlCreateFlowReader(from, "5f1e0a52-7c41-4d6e-9b3a-1c2d3e4f5a6c", nullptr, &reader) == MXL_STATUS_OK);
        REQUIRE(mxlFabricsCreateTarget(fabricTo, &target) == MXL_STATUS_OK);
        mxlFabricsTargetConfig setup{};
        setup.version = MXL_FABRICS_API_VERSION;
        setup.interface = loopback("29771");
        setup.writer = sink;
        REQUIRE(mxlFabricsTargetSetup(target, &setup, nullptr, &info) == MXL_STATUS_OK);
        next = mxlGetCurrentIndex(&config.common.grainRate);
        connect();
    }

    ~Link()
    {
        disconnect();
        mxlFabricsFreeTargetInfo(info);
        mxlFabricsDestroyTarget(fabricTo, target);
        mxlReleaseFlowReader(from, reader);
        mxlReleaseFlowWriter(from, source);
        mxlReleaseFlowWriter(to, sink);
        mxlFabricsDestroyInstance(fabricFrom);
        mxlFabricsDestroyInstance(fabricTo);
        mxlDestroyInstance(from);
        mxlDestroyInstance(to);
        shim::needReceives = false;
    }

    int ring() const { return static_cast<int>(config.discrete.grainCount); }

    void connect()
    {
        REQUIRE(mxlFabricsCreateInitiator(fabricFrom, &initiator) == MXL_STATUS_OK);
        mxlFabricsInitiatorConfig setup{};
        setup.version = MXL_FABRICS_API_VERSION;
        setup.interface = loopback("0");
        setup.reader = reader;
        REQUIRE(mxlFabricsInitiatorSetup(initiator, &setup, nullptr) == MXL_STATUS_OK);
        REQUIRE(mxlFabricsInitiatorAddTarget(initiator, info) == MXL_STATUS_OK);
        auto const before = shim::posted + shim::refused;
        bool postedFirst = false;
        REQUIRE(waitFor([&] {
            if (mxlFabricsInitiatorMakeProgressNonBlocking(initiator) == MXL_STATUS_OK)
            {
                return true;
            }
            read();
            postedFirst = postedFirst || shim::posted + shim::refused > before;
            return false;
        }));
        // The source can write now: the receives were posted before.
        CHECK(postedFirst);
    }

    void disconnect()
    {
        if (initiator != nullptr)
        {
            mxlFabricsDestroyInitiator(fabricFrom, initiator);
            initiator = nullptr;
        }
    }

    // Commits and transfers a grain; its completion waits at the target until the next read.
    std::uint64_t send()
    {
        auto const index = next++;
        mxlGrainInfo grain{};
        std::uint8_t* payload = nullptr;
        REQUIRE(mxlFlowWriterOpenGrain(source, index, &grain, &payload) == MXL_STATUS_OK);
        std::memcpy(payload, &index, sizeof(index));
        grain.validSlices = grain.totalSlices;
        REQUIRE(mxlFlowWriterCommitGrain(source, &grain) == MXL_STATUS_OK);
        REQUIRE(mxlFabricsInitiatorTransferGrain(initiator, index, 0, grain.totalSlices) == MXL_STATUS_OK);
        shim::hold = true;
        REQUIRE(waitFor([&] {
            CHECK(read() == MXL_ERR_NOT_READY);
            return mxlFabricsInitiatorMakeProgressNonBlocking(initiator) == MXL_STATUS_OK;
        }));
        shim::hold = false;
        return index;
    }

    mxlStatus read(std::uint64_t* index = nullptr)
    {
        std::uint64_t ignored = 0;
        return mxlFabricsTargetReadGrainNonBlocking(target, index != nullptr ? index : &ignored);
    }

    std::uint64_t receive()
    {
        std::uint64_t index = 0;
        REQUIRE(waitFor([&] { return read(&index) == MXL_STATUS_OK; }));
        return index;
    }

    // Commits a grain that was read to the mirror, as the agent does.
    void publish(std::uint64_t index)
    {
        mxlGrainInfo snapshot{};
        mxlGrainInfo opened{};
        std::uint8_t* payload = nullptr;
        REQUIRE(mxlFlowWriterGetGrainInfo(sink, index, &snapshot) == MXL_STATUS_OK);
        REQUIRE(mxlFlowWriterOpenGrain(sink, index, &opened, &payload) == MXL_STATUS_OK);
        REQUIRE(mxlFlowWriterCommitGrain(sink, &snapshot) == MXL_STATUS_OK);
    }

    // Receives posted and not used by a write that was read.
    static int outstanding() { return shim::posted - shim::written; }
};
} // namespace

TEST_CASE("16 receives are posted, and one again after each completion")
{
    Link link(1000);
    REQUIRE(link.ring() > 16);
    CHECK(shim::posted.load() == 16);
    std::vector<std::uint64_t> sent;
    for (int i = 0; i < 12; ++i) // between two reads
    {
        sent.push_back(link.send());
    }
    CHECK(shim::posted.load() == 16);
    for (int i = 0; i < 12; ++i)
    {
        CHECK(link.receive() == sent[static_cast<std::size_t>(i)]);
        CHECK(shim::posted.load() == 16 + i); // the next read posts it, after the commit of this grain
    }
    CHECK(link.read() == MXL_ERR_NOT_READY);
    CHECK(shim::posted.load() == 28);
    CHECK(Link::outstanding() == 16);
}

TEST_CASE("a short ring gets fewer receives than half its grains, and the newer half of the mirror stays right")
{
    Link link(200);
    REQUIRE(link.ring() == 10);
    CHECK(shim::posted.load() == 4);
    std::uint64_t head = 0;
    for (int i = 0; i < link.ring(); ++i)
    {
        link.send();
        head = link.receive();
        link.publish(head);
    }
    mxlFlowReader mirror = nullptr;
    REQUIRE(mxlCreateFlowReader(link.to, "5f1e0a52-7c41-4d6e-9b3a-1c2d3e4f5a6c", nullptr, &mirror) == MXL_STATUS_OK);
    // The ages (distance from the head) a reader gets with status OK and the payload of another grain.
    auto wrong = [&] {
        std::vector<std::uint64_t> ages;
        for (std::uint64_t age = 0; age < 10; ++age)
        {
            mxlGrainInfo grain{};
            std::uint8_t* payload = nullptr;
            if (mxlFlowReaderGetGrainNonBlocking(mirror, head - age, &grain, &payload) != MXL_STATUS_OK)
            {
                CHECK(age == 9); // the only one MXL itself keeps from readers
                continue;
            }
            std::uint64_t stamp = 0;
            std::memcpy(&stamp, payload, sizeof(stamp));
            // The header says so too.
            CHECK((grain.index == head - age) == (stamp == head - age));
            if (stamp != head - age)
            {
                ages.push_back(age);
            }
        }
        return ages;
    };
    CHECK(wrong().empty());
    for (int i = 0; i < 4; ++i)
    {
        link.send();
    }
    CHECK(wrong() == std::vector<std::uint64_t>{6, 7, 8});
    // On verbs the data of one more write can arrive although it finds no receive.
    link.send();
    CHECK(wrong() == std::vector<std::uint64_t>{5, 6, 7, 8});
    for (int i = 0; i < 5; ++i)
    {
        head = link.receive();
        link.publish(head);
    }
    CHECK(wrong().empty());
    // 4 unread, and one more arrives for each one that is read: still never more than 4 beyond the head.
    for (int i = 0; i < 4; ++i)
    {
        link.send();
    }
    for (int i = 0; i < 4; ++i)
    {
        head = link.receive();
        CHECK(Link::outstanding() == 3); // a fifth one would find no receive until this grain is committed
        link.publish(head);
        link.send(); // its first read posts the receive
        CHECK(Link::outstanding() == 4);
        CHECK(wrong() == std::vector<std::uint64_t>{6, 7, 8});
    }
    for (int i = 0; i < 4; ++i)
    {
        head = link.receive();
        link.publish(head);
    }
    CHECK(wrong().empty());
    mxlReleaseFlowReader(link.to, mirror);
}

TEST_CASE("what arrived before the connection ended is still read")
{
    Link link(1000);
    std::vector<std::uint64_t> sent;
    for (int i = 0; i < 10; ++i)
    {
        sent.push_back(link.send());
    }
    link.disconnect();
    for (std::size_t i = 0; i < sent.size(); ++i)
    {
        if (i >= 5)
        {
            shim::failRead = true; // an unused receive that comes back as an error, in between
        }
        CHECK(link.receive() == sent[i]);
        CHECK_FALSE(shim::failRead);
    }
    auto const posted = shim::posted.load();
    CHECK(link.read() == MXL_ERR_NOT_READY);
    link.connect();
    CHECK(shim::posted.load() == posted + 16);
    auto const next = link.send();
    CHECK(link.receive() == next);
}

TEST_CASE("a request answers with the error when an audio source cannot register its memory again")
{
    TempDomain originDir("e", 200);
    TempDomain mirrorDir("f", 200);
    std::string error;
    FabricDomain origin(originDir.path.string(), kAudioId, openSharedInstance(originDir.path.string(), &error), 0, {});
    FabricDomain mirror(mirrorDir.path.string(), kAudioId, openSharedInstance(mirrorDir.path.string(), &error), 0, {});
    REQUIRE(origin.ensureWriter(kAudio, &error));
    REQUIRE(mirror.ensureWriter(kAudio, &error));
    FabricEndpoint at;
    at.node = "127.0.0.1";
    REQUIRE(origin.ensureInitiator("r", kAudioId, at, &error));
    at.service = "29791";
    auto setup = mirror.setupTarget("t", kAudioId, at, 16);
    REQUIRE(origin.addInitiatorTarget("r", "node-b", setup.target_info, &error));
    REQUIRE(waitFor([&] { return origin.rows().at(0).state == "active"; }));
    int const regions = shim::regions;
    mirror.destroyTarget("t");
    REQUIRE(waitFor([&] { return origin.rows().at(0).state == "idle"; }));
    at.service = "29792";
    setup = mirror.setupTarget("t", kAudioId, at, 16);
    int const closed = shim::regions;
    shim::noMemory = true;
    for (int i = 0; i < 3; ++i)
    {
        error.clear();
        CHECK_FALSE(origin.addInitiatorTarget("r", "node-b", setup.target_info, &error));
        CHECK(error.find("failed") != std::string::npos);
        CHECK(waitFor([&] { return origin.rows().at(0).last_error == error; }));
        CHECK(shim::regions.load() == closed);
    }
    shim::noMemory = false;
    REQUIRE(origin.addInitiatorTarget("r", "node-b", setup.target_info, &error));
    CHECK(waitFor([&] { return origin.rows().at(0).state == "active"; }));
    CHECK(shim::regions.load() == regions);
}

TEST_CASE("the agent commits each grain and each block of samples before it reads the next")
{
    bool audio = false;
    SUBCASE("data") {}
    SUBCASE("audio") { audio = true; }
    auto const id = audio ? kAudioId : std::string("5f1e0a52-7c41-4d6e-9b3a-1c2d3e4f5a6c");
    auto const& definition = audio ? kAudio : kData;
    TempDomain originDir("g", 1000);
    TempDomain mirrorDir("h", 1000);
    std::string error;
    FabricDomain origin(originDir.path.string(), id, openSharedInstance(originDir.path.string(), &error), 0, {});
    FabricDomain mirror(mirrorDir.path.string(), id, openSharedInstance(mirrorDir.path.string(), &error), 0, {});
    auto* instance = mxlCreateInstance(originDir.path.c_str(), "");
    mxlFlowWriter writer = nullptr;
    mxlFlowConfigInfo config{};
    bool created = false;
    REQUIRE(mxlCreateFlowWriter(instance, definition.c_str(), nullptr, &writer, &config, &created) == MXL_STATUS_OK);
    REQUIRE(mirror.ensureWriter(definition, &error));
    auto head = mxlGetCurrentIndex(&config.common.grainRate) + (audio ? 0 : 5);
    auto write = [&] {
        head += audio ? 240 : 1;
        if (audio)
        {
            mxlMutableWrappedMultiBufferSlice slice{};
            REQUIRE(mxlFlowWriterOpenSamples(writer, head, 240, &slice) == MXL_STATUS_OK);
            REQUIRE(mxlFlowWriterCommitSamples(writer) == MXL_STATUS_OK);
            return;
        }
        mxlGrainInfo grain{};
        std::uint8_t* payload = nullptr;
        REQUIRE(mxlFlowWriterOpenGrain(writer, head, &grain, &payload) == MXL_STATUS_OK);
        grain.validSlices = grain.totalSlices;
        REQUIRE(mxlFlowWriterCommitGrain(writer, &grain) == MXL_STATUS_OK);
    };
    write();
    FabricEndpoint at;
    at.node = "127.0.0.1";
    REQUIRE(origin.ensureInitiator("r", id, at, &error));
    at.service = "29795";
    auto const setup = mirror.setupTarget("t", id, at, 16);
    REQUIRE(origin.addInitiatorTarget("r", "node-b", setup.target_info, &error));
    REQUIRE(waitFor([&] { return origin.rows().at(0).state == "active"; }));
    write();
    REQUIRE(waitFor([&] { return mirror.rows().at(0).head == head; }));

    auto* watcher = mxlCreateInstance(mirrorDir.path.c_str(), "");
    mxlFlowReader reader = nullptr;
    REQUIRE(mxlCreateFlowReader(watcher, id.c_str(), nullptr, &reader) == MXL_STATUS_OK);
    std::vector<std::uint64_t> expected{head};
    std::vector<std::uint64_t> seen; // the mirror's head at each read
    shim::onRead = [&] {
        mxlFlowRuntimeInfo runtime{};
        mxlFlowReaderGetRuntimeInfo(reader, &runtime);
        seen.push_back(runtime.headIndex);
    };
    shim::hold = true;
    for (int i = 1; i <= 8; ++i)
    {
        write();
        expected.push_back(head);
        REQUIRE(waitFor([&] { return shim::waiting == i; }));
    }
    shim::hold = false;
    CHECK(waitFor([&] { return mirror.rows().at(0).head == head; }));
    mirror.destroyTarget("t"); // the reading thread is done
    shim::onRead = {};
    expected.pop_back();
    CHECK(seen == expected);
    mxlReleaseFlowReader(watcher, reader);
    mxlDestroyInstance(watcher);
    mxlReleaseFlowWriter(instance, writer);
    mxlDestroyInstance(instance);
}

TEST_CASE("a receive that cannot be posted is posted later and logged once")
{
    Output output;
    Link link(1000);
    auto const first = link.send();
    auto const second = link.send();
    shim::refuse = 4;
    CHECK(link.receive() == first);
    CHECK(link.receive() == second);
    CHECK(Link::outstanding() < 16);
    REQUIRE(waitFor([&] {
        link.read();
        return Link::outstanding() == 16;
    }));
    CHECK(shim::refused.load() == 4);
    CHECK(output.count("receives are not posted, trying again") == 1);
    CHECK(output.count("All receives are posted again") == 1);
    auto const third = link.send();
    CHECK(link.receive() == third);
}

TEST_CASE("an error completion stops the posting until the next connection")
{
    Output output;
    Link link(1000);
    auto const first = link.send();
    auto const second = link.send();
    CHECK(link.receive() == first);
    for (int i = 0; i < 3; ++i) // every receive of a dead queue pair comes back as an error
    {
        shim::failRead = true;
        CHECK(link.read() == MXL_ERR_NOT_READY);
        CHECK_FALSE(shim::failRead);
    }
    CHECK(output.count("Receive failed") == 1);
    auto const posted = shim::posted.load();
    CHECK(link.receive() == second); // what arrived before is still read
    link.disconnect();
    CHECK(link.read() == MXL_ERR_NOT_READY); // listens again
    link.connect();
    CHECK(shim::posted.load() == posted + 16);
    auto const third = link.send();
    CHECK(link.receive() == third);
    CHECK(link.read() == MXL_ERR_NOT_READY);
    CHECK(shim::posted.load() == posted + 17);
}

TEST_CASE("the memory regions of an audio source stay the same over 5 lost connections, and it goes on after the last sample sent")
{
    TempDomain originDir("c", 200);
    TempDomain mirrorDir("d", 200);
    std::string error;
    FabricDomain origin(originDir.path.string(), kAudioId, openSharedInstance(originDir.path.string(), &error), 0, {});
    FabricDomain mirror(mirrorDir.path.string(), kAudioId, openSharedInstance(mirrorDir.path.string(), &error), 0, {});
    auto* instance = mxlCreateInstance(originDir.path.c_str(), "");
    mxlFlowWriter writer = nullptr;
    mxlFlowConfigInfo config{};
    bool created = false;
    REQUIRE(mxlCreateFlowWriter(instance, kAudio.c_str(), nullptr, &writer, &config, &created) == MXL_STATUS_OK);
    auto head = mxlGetCurrentIndex(&config.common.grainRate);
    std::uint64_t written = 0;
    auto write = [&] { // 5 ms
        head += 240;
        written += 240;
        mxlMutableWrappedMultiBufferSlice slice{};
        REQUIRE(mxlFlowWriterOpenSamples(writer, head, 240, &slice) == MXL_STATUS_OK);
        REQUIRE(mxlFlowWriterCommitSamples(writer) == MXL_STATUS_OK);
    };
    write();
    written = 0; // the source starts after the newest sample
    REQUIRE(mirror.ensureWriter(kAudio, &error));
    FabricEndpoint at;
    at.node = "127.0.0.1";
    REQUIRE(origin.ensureInitiator("r", kAudioId, at, &error));
    auto connect = [&](char const* port) {
        at.service = port;
        auto const setup = mirror.setupTarget("t", kAudioId, at, 16);
        REQUIRE(setup.ok);
        REQUIRE(origin.addInitiatorTarget("r", "node-b", setup.target_info, &error));
        REQUIRE(waitFor([&] { return origin.rows().at(0).state == "active"; }));
    };
    connect("29781");
    int const regions = shim::regions;
    CHECK(regions > 0);
    auto arrived = [&] { return waitFor([&] { return origin.rows().at(0).bytes == written * 2 * sizeof(float); }); };
    write();
    CHECK(arrived());
    for (int i = 0; i < 5; ++i)
    {
        mirror.destroyTarget("t"); // the source loses its connection
        REQUIRE(waitFor([&] { return origin.rows().at(0).state == "idle"; }));
        write();
        connect(i % 2 == 0 ? "29782" : "29781");
        CHECK(shim::regions.load() == regions);
        write();
        CHECK(arrived());
    }
    // A target set up again before the source saw the loss.
    connect("29783"); // the row can still show the old connection as active
    CHECK(waitFor([&] { return shim::regions == regions; }));
    write();
    CHECK(arrived());
    CHECK(origin.rows().at(0).skipped == 0);
    mxlReleaseFlowWriter(instance, writer);
    mxlDestroyInstance(instance);
}
