#include <mxl/flow.h>
#include <mxl/mxl.h>
#include <mxl/time.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>

namespace
{
void writeFile(std::filesystem::path const& path, std::string const& body)
{
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::trunc);
    out << body;
}

// An instance on a mirror domain, which the agent may still have to create: waits up to 10 s for its directory.
mxlInstance openMirrorDomain(std::string const& domain)
{
    for (int i = 0; i < 100 && !std::filesystem::exists(domain); ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return mxlCreateInstance(domain.c_str(), "");
}
} // namespace

int readFlow(std::string const& domain, std::string const& flowId, int seconds)
{
    auto* instance = mxlCreateInstance(domain.c_str(), "");
    if (instance == nullptr)
    {
        return 1;
    }
    mxlFlowReader reader = nullptr;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (std::chrono::steady_clock::now() < deadline)
    {
        if (reader == nullptr && mxlCreateFlowReader(instance, flowId.c_str(), nullptr, &reader) != MXL_STATUS_OK)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            continue;
        }
        mxlFlowRuntimeInfo runtime{};
        if (mxlFlowReaderGetRuntimeInfo(reader, &runtime) == MXL_STATUS_OK && runtime.headIndex != 0 && runtime.headIndex != UINT64_MAX)
        {
            mxlGrainInfo info{};
            std::uint8_t* payload = nullptr;
            if (mxlFlowReaderGetGrainNonBlocking(reader, runtime.headIndex, &info, &payload) == MXL_STATUS_OK)
            {
                std::uint64_t stamped = 0;
                if (payload != nullptr && info.grainSize >= sizeof(stamped))
                {
                    std::memcpy(&stamped, payload, sizeof(stamped));
                }
                std::cout << "head=" << runtime.headIndex << " grain=" << info.index << " stamped=" << stamped << "\n";
                if (info.index == runtime.headIndex && stamped == info.index)
                {
                    mxlReleaseFlowReader(instance, reader);
                    mxlDestroyInstance(instance);
                    return 0;
                }
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    if (reader != nullptr)
    {
        mxlReleaseFlowReader(instance, reader);
    }
    mxlDestroyInstance(instance);
    return 1;
}

// Grain rate of the video pattern: 50, or PATTERN_VIDEO_RATE (a writer that comes back with another
// flow definition under the same flow id).
std::string videoRate()
{
    char const* rate = std::getenv("PATTERN_VIDEO_RATE");
    return rate != nullptr && std::atoi(rate) > 0 ? std::to_string(std::atoi(rate)) : std::string("50");
}

// Media type of the video pattern: video/v210, or video/v210a (fill and key, two planes) with PATTERN_VIDEO_ALPHA=1.
std::string videoMediaType()
{
    char const* alpha = std::getenv("PATTERN_VIDEO_ALPHA");
    return alpha != nullptr && std::string(alpha) == "1" ? "video/v210a" : "video/v210";
}

// Frame size of the video pattern: 1920x1080, or 3840x2160 with PATTERN_VIDEO_SIZE=2160 (the largest grain transfer).
bool videoUhd()
{
    char const* size = std::getenv("PATTERN_VIDEO_SIZE");
    return size != nullptr && std::string(size) == "2160";
}

// PATTERN_INVALID="k/n": of every n grain indexes the first k are committed invalid, as a function does that
// passes a damaged input on: the payload is written, the grain is complete (all slices) and carries
// MXL_GRAIN_FLAG_INVALID.
bool patternInvalid(std::uint64_t index)
{
    char const* text = std::getenv("PATTERN_INVALID");
    int k = 0;
    int n = 0;
    return text != nullptr && std::sscanf(text, "%d/%d", &k, &n) == 2 && n > 0 && index % static_cast<std::uint64_t>(n) < static_cast<std::uint64_t>(k);
}

// PATTERN_PARTIAL=1: every grain is committed twice, first with half of its slices, 5 ms later complete (a
// writer that commits slices).
bool patternPartial()
{
    char const* text = std::getenv("PATTERN_PARTIAL");
    return text != nullptr && std::string(text) == "1";
}

// A 1080p50 v210 flow in its own domain with the given history, written in real
// time for `seconds`; each grain carries its index in the first 8 bytes. With `recreateAfter`
// (seconds, > 0) the writer is released and created again then, as by a function that restarts:
// MXL deletes the flow with its last writer and the new writer creates it with a new inode. With
// `gapEvery` (> 0) it writes that many grains, then leaves `gapLength` indexes unwritten, and so on,
// as a writer that is late and jumps to the current grain (mxl-replay's playout, FlowXer).
int writeVideo(std::string const& domain, std::string const& domainId, std::string const& flowId, int seconds, long long historyMs,
    int recreateAfter, int gapEvery, int gapLength)
{
    std::filesystem::create_directories(domain);
    writeFile(std::filesystem::path(domain) / "options.json",
        "{\"urn:x-mxl:option:history_duration/v1.0\":" + std::to_string(historyMs * 1000000) + "}");
    writeFile(std::filesystem::path(domain) / "domain_def.json", "{\"id\":\"" + domainId + "\"}");
    std::string const def = std::string("{\"id\":\"") + flowId +
                            "\",\"format\":\"urn:x-nmos:format:video\",\"label\":\"pattern video\",\"description\":\"integration writer\","
                            "\"tags\":{\"urn:x-nmos:tag:grouphint/v1.0\":[\"pattern:Video\"]},\"parents\":[],\"media_type\":\"" + videoMediaType() + "\","
                            "\"grain_rate\":{\"numerator\":" + videoRate() + ",\"denominator\":1}," +
                            (videoUhd() ? std::string("\"frame_width\":3840,\"frame_height\":2160,\"interlace_mode\":\"progressive\",\"colorspace\":\"BT709\",\"components\":["
                                                      "{\"name\":\"Y\",\"width\":3840,\"height\":2160,\"bit_depth\":10},"
                                                      "{\"name\":\"Cb\",\"width\":1920,\"height\":2160,\"bit_depth\":10},"
                                                      "{\"name\":\"Cr\",\"width\":1920,\"height\":2160,\"bit_depth\":10}]}")
                                        : std::string("\"frame_width\":1920,\"frame_height\":1080,\"interlace_mode\":\"progressive\",\"colorspace\":\"BT709\",\"components\":["
                                                      "{\"name\":\"Y\",\"width\":1920,\"height\":1080,\"bit_depth\":10},"
                                                      "{\"name\":\"Cb\",\"width\":960,\"height\":1080,\"bit_depth\":10},"
                                                      "{\"name\":\"Cr\",\"width\":960,\"height\":1080,\"bit_depth\":10}]}"));
    auto* instance = mxlCreateInstance(domain.c_str(), "");
    if (instance == nullptr)
    {
        std::cerr << "mxlCreateInstance failed\n";
        return 1;
    }
    mxlFlowWriter writer = nullptr;
    mxlFlowConfigInfo info{};
    bool created = false;
    if (mxlCreateFlowWriter(instance, def.c_str(), nullptr, &writer, &info, &created) != MXL_STATUS_OK)
    {
        std::cerr << "mxlCreateFlowWriter failed\n";
        return 1;
    }
    std::cout << "writing " << (videoUhd() ? "2160p" : "1080p") << " v210 to " << flowId << " for " << seconds << " s, history " << historyMs << " ms\n";
    auto const end = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    auto const recreateAt = std::chrono::steady_clock::now() + std::chrono::seconds(recreateAfter);
    bool recreate = recreateAfter > 0;
    std::uint64_t last = 0;
    while (std::chrono::steady_clock::now() < end)
    {
        if (recreate && std::chrono::steady_clock::now() >= recreateAt)
        {
            recreate = false;
            mxlReleaseFlowWriter(instance, writer);
            if (mxlCreateFlowWriter(instance, def.c_str(), nullptr, &writer, &info, &created) != MXL_STATUS_OK)
            {
                std::cerr << "mxlCreateFlowWriter failed\n";
                return 1;
            }
            std::cout << "re-created " << flowId << " (created " << created << ")\n";
        }
        auto const index = mxlGetCurrentIndex(&info.common.grainRate);
        if (index == last)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            continue;
        }
        last = index;
        if (gapEvery > 0 && index % (gapEvery + gapLength) >= static_cast<std::uint64_t>(gapEvery))
        {
            continue;
        }
        mxlGrainInfo grain{};
        std::uint8_t* payload = nullptr;
        if (mxlFlowWriterOpenGrain(writer, index, &grain, &payload) != MXL_STATUS_OK)
        {
            std::cerr << "open failed at " << index << "\n";
            return 1;
        }
        if (payload != nullptr && grain.grainSize >= 8)
        {
            std::memcpy(payload, &index, sizeof(index));
        }
        grain.index = index;
        if (patternPartial())
        {
            grain.validSlices = grain.totalSlices / 2;
            grain.flags &= ~MXL_GRAIN_FLAG_INVALID;
            if (mxlFlowWriterCommitGrain(writer, &grain) != MXL_STATUS_OK)
            {
                std::cerr << "commit of half a grain failed\n";
                return 1;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        grain.validSlices = grain.totalSlices;
        // PATTERN_GRAIN_SIZE_DELTA=n: a faulty writer, whose grain headers say n payload bytes more than
        // the grain files hold.
        if (char const* delta = std::getenv("PATTERN_GRAIN_SIZE_DELTA"); delta != nullptr)
        {
            grain.grainSize = static_cast<std::uint32_t>(static_cast<long long>(grain.grainSize) + std::atoll(delta));
        }
        if (patternInvalid(index))
        {
            grain.flags |= MXL_GRAIN_FLAG_INVALID;
        }
        else
        {
            grain.flags &= ~MXL_GRAIN_FLAG_INVALID;
        }
        if (mxlFlowWriterCommitGrain(writer, &grain) != MXL_STATUS_OK)
        {
            std::cerr << "commit failed\n";
            return 1;
        }
    }
    mxlReleaseFlowWriter(instance, writer);
    mxlDestroyInstance(instance);
    return 0;
}

// Reads every grain of a (mirrored) flow for `seconds` after the first one and counts what a reader sees:
// valid grains with their own index stamped, grains flagged invalid (how many of them with 0 valid slices,
// how many with the payload of their own index), valid grains with another payload, and indexes missed.
int auditFlow(std::string const& domain, std::string const& flowId, int seconds)
{
    auto* instance = openMirrorDomain(domain);
    if (instance == nullptr)
    {
        return 1;
    }
    mxlFlowReader reader = nullptr;
    for (int i = 0; i < 100 && mxlCreateFlowReader(instance, flowId.c_str(), nullptr, &reader) != MXL_STATUS_OK; ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    if (reader == nullptr)
    {
        std::cerr << "no flow " << flowId << " in " << domain << "\n";
        return 1;
    }
    std::uint64_t index = 0;
    auto const startBy = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (index == 0 && std::chrono::steady_clock::now() < startBy)
    {
        mxlFlowRuntimeInfo runtime{};
        if (mxlFlowReaderGetRuntimeInfo(reader, &runtime) == MXL_STATUS_OK && runtime.headIndex != 0 && runtime.headIndex != UINT64_MAX)
        {
            index = runtime.headIndex + 1;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    if (index == 0)
    {
        std::cerr << "no grain arrived\n";
        return 1;
    }
    long long valid = 0;
    long long wrong = 0;
    long long invalid = 0;
    long long invalidNoSlices = 0;
    long long invalidOwnPayload = 0;
    long long missed = 0;
    auto const end = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (std::chrono::steady_clock::now() < end)
    {
        mxlGrainInfo info{};
        std::uint8_t* payload = nullptr;
        auto const status = mxlFlowReaderGetGrain(reader, index, 100000000, &info, &payload);
        if (status == MXL_ERR_OUT_OF_RANGE_TOO_LATE)
        {
            mxlFlowRuntimeInfo runtime{};
            mxlFlowReaderGetRuntimeInfo(reader, &runtime);
            missed += static_cast<long long>(runtime.headIndex - index);
            index = runtime.headIndex;
            continue;
        }
        if (status != MXL_STATUS_OK)
        {
            mxlFlowRuntimeInfo runtime{};
            if (mxlFlowReaderGetRuntimeInfo(reader, &runtime) == MXL_STATUS_OK && runtime.headIndex != UINT64_MAX && runtime.headIndex > index)
            {
                ++missed; // the head went on without this index
                ++index;
            }
            continue;
        }
        std::uint64_t stamp = 0;
        if (payload != nullptr && info.grainSize >= sizeof(stamp))
        {
            std::memcpy(&stamp, payload, sizeof(stamp));
        }
        if ((info.flags & MXL_GRAIN_FLAG_INVALID) != 0)
        {
            ++invalid;
            invalidNoSlices += info.validSlices == 0 ? 1 : 0;
            invalidOwnPayload += stamp == index ? 1 : 0;
        }
        else if (stamp == index && info.index == index)
        {
            ++valid;
        }
        else
        {
            ++wrong;
        }
        ++index;
    }
    std::cout << "valid " << valid << " invalid " << invalid << " invalid_no_slices " << invalidNoSlices << " invalid_own_payload " << invalidOwnPayload
              << " wrong " << wrong << " missed " << missed << "\n";
    mxlReleaseFlowReader(instance, reader);
    mxlDestroyInstance(instance);
    return 0;
}

// Counts the grains of a (mirrored) flow that arrive with their own index stamped,
// for `seconds` after the first one. Fails below `minRate` grains per second.
int rateFlow(std::string const& domain, std::string const& flowId, int seconds, double minRate)
{
    auto* instance = openMirrorDomain(domain);
    if (instance == nullptr)
    {
        return 1;
    }
    mxlFlowReader reader = nullptr;
    for (int i = 0; i < 100 && mxlCreateFlowReader(instance, flowId.c_str(), nullptr, &reader) != MXL_STATUS_OK; ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    if (reader == nullptr)
    {
        std::cerr << "no flow " << flowId << " in " << domain << "\n";
        return 1;
    }
    auto stamped = [&](std::uint64_t index, std::uint64_t timeoutNs) {
        mxlGrainInfo info{};
        std::uint8_t* payload = nullptr;
        auto const status = mxlFlowReaderGetGrain(reader, index, timeoutNs, &info, &payload);
        if (status != MXL_STATUS_OK)
        {
            return status == MXL_ERR_OUT_OF_RANGE_TOO_LATE ? -1 : 0;
        }
        std::uint64_t value = 0;
        if (payload != nullptr && info.grainSize >= sizeof(value))
        {
            std::memcpy(&value, payload, sizeof(value));
        }
        return value == index && (info.flags & MXL_GRAIN_FLAG_INVALID) == 0 ? 1 : 0;
    };
    // Start at the first grain that arrived.
    std::uint64_t index = 0;
    auto const startBy = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (index == 0 && std::chrono::steady_clock::now() < startBy)
    {
        mxlFlowRuntimeInfo runtime{};
        if (mxlFlowReaderGetRuntimeInfo(reader, &runtime) == MXL_STATUS_OK && runtime.headIndex != 0 && runtime.headIndex != UINT64_MAX &&
            stamped(runtime.headIndex, 0) == 1)
        {
            index = runtime.headIndex + 1;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    if (index == 0)
    {
        std::cerr << "no grain arrived\n";
        return 1;
    }
    long long good = 0;
    long long missed = 0;
    auto const end = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (std::chrono::steady_clock::now() < end)
    {
        int const result = stamped(index, 100000000);
        if (result == -1)
        {
            mxlFlowRuntimeInfo runtime{};
            mxlFlowReaderGetRuntimeInfo(reader, &runtime);
            missed += static_cast<long long>(runtime.headIndex - index);
            index = runtime.headIndex;
            continue;
        }
        good += result;
        missed += result == 1 ? 0 : 1;
        ++index;
    }
    double const rate = static_cast<double>(good) / seconds;
    std::cout << "grains " << good << " missed " << missed << " rate " << rate << "/s\n";
    mxlReleaseFlowReader(instance, reader);
    mxlDestroyInstance(instance);
    return rate >= minRate ? 0 : 2;
}

// Reads every grain a (mirrored) flow still offers, over and over, and counts those with status OK whose payload has
// another index stamped: writes that arrived before the mirror's head moved. Fails when the newer half of the ring had one, or when
// there was nothing to check.
int historyFlow(std::string const& domain, std::string const& flowId, int seconds)
{
    auto* instance = openMirrorDomain(domain);
    if (instance == nullptr)
    {
        return 1;
    }
    mxlFlowReader reader = nullptr;
    mxlFlowConfigInfo config{};
    if (mxlCreateFlowReader(instance, flowId.c_str(), nullptr, &reader) != MXL_STATUS_OK ||
        mxlFlowReaderGetConfigInfo(reader, &config) != MXL_STATUS_OK)
    {
        std::cerr << "no flow " << flowId << " in " << domain << "\n";
        return 1;
    }
    std::uint64_t const ring = config.discrete.grainCount;
    std::uint64_t checked = 0;
    std::uint64_t wrong = 0;
    std::uint64_t newest = ring; // smallest distance from the head of a wrong grain
    auto const end = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (std::chrono::steady_clock::now() < end)
    {
        mxlFlowRuntimeInfo before{};
        mxlFlowRuntimeInfo after{};
        for (std::uint64_t age = 0; age < ring; ++age)
        {
            mxlFlowReaderGetRuntimeInfo(reader, &before);
            mxlGrainInfo info{};
            std::uint8_t* payload = nullptr;
            if (before.headIndex < ring || mxlFlowReaderGetGrainNonBlocking(reader, before.headIndex - age, &info, &payload) != MXL_STATUS_OK ||
                payload == nullptr || (info.flags & MXL_GRAIN_FLAG_INVALID) != 0)
            {
                continue;
            }
            std::uint64_t stamp = 0;
            std::memcpy(&stamp, payload, sizeof(stamp));
            mxlFlowReaderGetRuntimeInfo(reader, &after);
            if (after.headIndex != before.headIndex)
            {
                continue; // the ring moved on in between
            }
            ++checked;
            // Older than its index: a grain that never arrived.
            if (stamp > before.headIndex - age)
            {
                ++wrong;
                newest = std::min(newest, age);
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    std::cout << "ring " << ring << " checked " << checked << " wrong " << wrong << " newest_wrong_age " << (wrong == 0 ? -1 : static_cast<long long>(newest))
              << "\n";
    mxlReleaseFlowReader(instance, reader);
    mxlDestroyInstance(instance);
    if (checked == 0)
    {
        std::cerr << "no grain to check\n";
        return 1;
    }
    return newest < ring / 2 ? 2 : 0;
}

// Value of sample `index` of channel `channel` in the audio pattern: never 0 (a missing sample) and
// exact in a float.
float audioSample(std::uint64_t index, std::uint32_t channel)
{
    return static_cast<float>((index + channel * 1000) % 8000000 + 1);
}

// A 2-channel 48 kHz float flow in its own domain with the given history, written in real time in
// batches of `batch` samples with that sync and commit hint (48 = 1 ms, as the ST 2110 gateway writes).
int writeAudio(std::string const& domain, std::string const& domainId, std::string const& flowId, int seconds, long long historyMs, int batch)
{
    std::filesystem::create_directories(domain);
    writeFile(std::filesystem::path(domain) / "options.json",
        "{\"urn:x-mxl:option:history_duration/v1.0\":" + std::to_string(historyMs * 1000000) + "}");
    writeFile(std::filesystem::path(domain) / "domain_def.json", "{\"id\":\"" + domainId + "\"}");
    std::string const def = std::string("{\"id\":\"") + flowId +
                            "\",\"format\":\"urn:x-nmos:format:audio\",\"label\":\"pattern audio\",\"description\":\"integration writer\","
                            "\"tags\":{\"urn:x-nmos:tag:grouphint/v1.0\":[\"pattern:Audio\"]},\"parents\":[],\"media_type\":\"audio/float32\","
                            "\"sample_rate\":{\"numerator\":48000,\"denominator\":1},\"channel_count\":2,\"bit_depth\":32}";
    auto const options = "{\"maxCommitBatchSizeHint\":" + std::to_string(batch) + ",\"maxSyncBatchSizeHint\":" + std::to_string(batch) + "}";
    auto* instance = mxlCreateInstance(domain.c_str(), "");
    if (instance == nullptr)
    {
        std::cerr << "mxlCreateInstance failed\n";
        return 1;
    }
    mxlFlowWriter writer = nullptr;
    mxlFlowConfigInfo info{};
    bool created = false;
    if (mxlCreateFlowWriter(instance, def.c_str(), options.c_str(), &writer, &info, &created) != MXL_STATUS_OK)
    {
        std::cerr << "mxlCreateFlowWriter failed\n";
        return 1;
    }
    std::cout << "writing 2 ch 48 kHz in batches of " << batch << " to " << flowId << " for " << seconds << " s, history " << historyMs << " ms\n";
    auto const end = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    std::uint64_t head = mxlGetCurrentIndex(&info.common.grainRate);
    while (std::chrono::steady_clock::now() < end)
    {
        if (mxlGetCurrentIndex(&info.common.grainRate) < head + batch)
        {
            std::this_thread::sleep_for(std::chrono::microseconds(200));
            continue;
        }
        mxlMutableWrappedMultiBufferSlice slice{};
        if (mxlFlowWriterOpenSamples(writer, head + batch, batch, &slice) != MXL_STATUS_OK)
        {
            std::cerr << "open samples failed at " << head << "\n";
            return 1;
        }
        for (std::uint32_t channel = 0; channel < slice.count; ++channel)
        {
            auto index = head;
            for (auto const& fragment : slice.base.fragments)
            {
                auto* samples = reinterpret_cast<float*>(static_cast<std::uint8_t*>(fragment.pointer) + slice.stride * channel);
                for (std::size_t i = 0; i < fragment.size / sizeof(float); ++i)
                {
                    samples[i] = audioSample(index++, channel);
                }
            }
        }
        if (mxlFlowWriterCommitSamples(writer) != MXL_STATUS_OK)
        {
            std::cerr << "commit samples failed\n";
            return 1;
        }
        head += batch;
    }
    mxlReleaseFlowWriter(instance, writer);
    mxlDestroyInstance(instance);
    return 0;
}

// Counts the samples of a (mirrored) audio pattern flow that hold their pattern value on both
// channels, for `seconds` after the first one. Fails below `minRate` samples per second.
int sampleRateFlow(std::string const& domain, std::string const& flowId, int seconds, double minRate)
{
    auto* instance = openMirrorDomain(domain);
    if (instance == nullptr)
    {
        return 1;
    }
    mxlFlowReader reader = nullptr;
    for (int i = 0; i < 100 && mxlCreateFlowReader(instance, flowId.c_str(), nullptr, &reader) != MXL_STATUS_OK; ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    if (reader == nullptr)
    {
        std::cerr << "no flow " << flowId << " in " << domain << "\n";
        return 1;
    }
    std::size_t maxRead = 0;
    mxlFlowReaderGetMaxReadLengthSamples(reader, &maxRead);
    mxlFlowConfigInfo config{};
    mxlFlowReaderGetConfigInfo(reader, &config);
    auto head = [&] {
        mxlFlowRuntimeInfo runtime{};
        return mxlFlowReaderGetRuntimeInfo(reader, &runtime) == MXL_STATUS_OK && runtime.headIndex != MXL_UNDEFINED_INDEX ? runtime.headIndex
                                                                                                                        : 0;
    };
    std::uint64_t index = 0;
    auto const startBy = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (index == 0 && std::chrono::steady_clock::now() < startBy)
    {
        index = head();
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    if (index == 0)
    {
        std::cerr << "no samples arrived\n";
        return 1;
    }
    long long good = 0;
    long long missed = 0;
    // How far the mirror head is behind the current TAI sample index (the origin writes at it).
    std::uint64_t lagSum = 0;
    std::uint64_t lagMax = 0;
    std::uint64_t passes = 0;
    auto const end = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (std::chrono::steady_clock::now() < end)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        auto const now = head();
        auto const lag = mxlGetCurrentIndex(&config.common.grainRate) - now;
        lagSum += lag;
        lagMax = std::max(lagMax, lag);
        ++passes;
        if (now <= index)
        {
            continue;
        }
        if (now - index > maxRead)
        {
            missed += static_cast<long long>(now - index - maxRead);
            index = now - maxRead;
        }
        auto const count = static_cast<std::size_t>(now - index);
        mxlWrappedMultiBufferSlice slice{};
        if (mxlFlowReaderGetSamplesNonBlocking(reader, now, count, &slice) != MXL_STATUS_OK || slice.count < 2)
        {
            missed += static_cast<long long>(count);
            index = now;
            continue;
        }
        for (std::size_t i = 0; i < count; ++i)
        {
            bool ok = true;
            for (std::uint32_t channel = 0; channel < 2; ++channel)
            {
                auto const offset = i * sizeof(float);
                auto const& first = slice.base.fragments[0];
                auto const* base = static_cast<std::uint8_t const*>(offset < first.size ? first.pointer : slice.base.fragments[1].pointer);
                float value = 0;
                std::memcpy(&value, base + slice.stride * channel + (offset < first.size ? offset : offset - first.size), sizeof(value));
                ok = ok && value == audioSample(index + i, channel);
            }
            good += ok ? 1 : 0;
            missed += ok ? 0 : 1;
        }
        index = now;
    }
    double const rate = static_cast<double>(good) / seconds;
    std::cout << "samples " << good << " missed " << missed << " rate " << rate << "/s lag avg " << lagSum / std::max<std::uint64_t>(passes, 1)
              << " max " << lagMax << " samples\n";
    mxlReleaseFlowReader(instance, reader);
    mxlDestroyInstance(instance);
    return rate >= minRate ? 0 : 2;
}

// Reads a (mirrored) discrete flow for `seconds` like a media function that re-opens it on
// MXL_ERR_FLOW_INVALID (the flow was created again, a new inode). Prints one line per re-open and a
// summary: grains read, re-opens, grains read since the last re-open. Exit 0 when grains came after
// the last re-open (or there was none and grains came).
int followFlow(std::string const& domain, std::string const& flowId, int seconds)
{
    auto* instance = mxlCreateInstance(domain.c_str(), "");
    if (instance == nullptr)
    {
        return 1;
    }
    auto const start = std::chrono::steady_clock::now();
    auto const end = start + std::chrono::seconds(seconds);
    auto elapsed = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); };
    mxlFlowReader reader = nullptr;
    long long grains = 0;
    long long since = 0;
    int reopens = 0;
    std::uint64_t index = 0;
    while (std::chrono::steady_clock::now() < end)
    {
        if (reader == nullptr)
        {
            if (mxlCreateFlowReader(instance, flowId.c_str(), nullptr, &reader) != MXL_STATUS_OK)
            {
                reader = nullptr;
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                continue;
            }
            index = 0;
        }
        if (index == 0)
        {
            mxlFlowRuntimeInfo runtime{};
            if (mxlFlowReaderGetRuntimeInfo(reader, &runtime) != MXL_STATUS_OK || runtime.headIndex == 0 || runtime.headIndex == UINT64_MAX)
            {
                // No grain yet: wait for the next one at the current time (MXL checks the flow's file when it
                // is too early, so a re-created flow is seen here too).
                mxlFlowConfigInfo config{};
                mxlFlowReaderGetConfigInfo(reader, &config);
                index = mxlGetCurrentIndex(&config.common.grainRate) + 1;
            }
            else
            {
                index = runtime.headIndex + 1;
            }
        }
        mxlGrainInfo info{};
        std::uint8_t* payload = nullptr;
        auto const status = mxlFlowReaderGetGrain(reader, index, 100000000, &info, &payload);
        if (status == MXL_ERR_FLOW_INVALID)
        {
            mxlReleaseFlowReader(instance, reader);
            reader = nullptr;
            reopens += 1;
            std::cout << "t=" << elapsed() << " flow invalid: re-open " << reopens << " after " << since << " grains" << std::endl;
            since = 0;
            continue;
        }
        if (status == MXL_ERR_OUT_OF_RANGE_TOO_LATE)
        {
            index = 0;
            continue;
        }
        if (status == MXL_STATUS_OK)
        {
            grains += 1;
            since += 1;
            if (since == 1)
            {
                std::cout << "t=" << elapsed() << " first grain " << index << (reopens > 0 ? " after re-open" : "") << std::endl;
            }
            ++index;
        }
    }
    std::cout << "grains " << grains << " reopens " << reopens << " since_last_reopen " << since << std::endl;
    if (reader != nullptr)
    {
        mxlReleaseFlowReader(instance, reader);
    }
    mxlDestroyInstance(instance);
    return since > 0 ? 0 : 2;
}

// Reads a (mirrored) flow for `seconds` and prints one line per second: wall-clock second, new grains with their
// own index stamped (or samples the head moved on for a continuous flow), re-opens so far and the last read
// status. With `reopen` it releases the reader on MXL_ERR_FLOW_INVALID and opens the flow again, as a media
// function has to; without, it keeps the reader it has (a reader that never re-opens).
int watchFlow(std::string const& domain, std::string const& flowId, int seconds, bool reopen)
{
    auto* instance = mxlCreateInstance(domain.c_str(), "");
    if (instance == nullptr)
    {
        return 1;
    }
    auto const end = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    auto nextLine = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    mxlFlowReader reader = nullptr;
    mxlFlowConfigInfo config{};
    bool discrete = true;
    std::uint64_t index = 0;
    std::uint64_t head = 0;
    long long fresh = 0;
    int reopens = 0;
    int last = 0;
    while (std::chrono::steady_clock::now() < end)
    {
        if (std::chrono::steady_clock::now() >= nextLine)
        {
            nextLine += std::chrono::seconds(1);
            auto const wall = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
            std::cout << "t=" << wall / 1000 << "." << (wall % 1000) / 100 << " fresh=" << fresh << " reopens=" << reopens << " status=" << last
                      << std::endl;
            fresh = 0;
        }
        if (reader == nullptr)
        {
            if (mxlCreateFlowReader(instance, flowId.c_str(), nullptr, &reader) != MXL_STATUS_OK)
            {
                reader = nullptr;
                last = -1;
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                continue;
            }
            mxlFlowReaderGetConfigInfo(reader, &config);
            discrete = mxlIsDiscreteDataFormat(static_cast<int>(config.common.format));
            index = 0;
            head = 0;
        }
        mxlFlowRuntimeInfo runtime{};
        mxlFlowReaderGetRuntimeInfo(reader, &runtime);
        mxlStatus status = MXL_STATUS_OK;
        if (discrete)
        {
            if (index == 0)
            {
                index = runtime.headIndex != 0 && runtime.headIndex != UINT64_MAX ? runtime.headIndex + 1
                                                                                  : mxlGetCurrentIndex(&config.common.grainRate) + 1;
            }
            mxlGrainInfo info{};
            std::uint8_t* payload = nullptr;
            status = mxlFlowReaderGetGrain(reader, index, 100000000, &info, &payload);
            if (status == MXL_STATUS_OK)
            {
                std::uint64_t stamp = 0;
                if (payload != nullptr && info.grainSize >= sizeof(stamp))
                {
                    std::memcpy(&stamp, payload, sizeof(stamp));
                }
                fresh += stamp == index ? 1 : 0;
                ++index;
            }
            else if (status == MXL_ERR_OUT_OF_RANGE_TOO_LATE)
            {
                index = 0;
            }
        }
        else
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            if (runtime.headIndex != UINT64_MAX && runtime.headIndex > head)
            {
                mxlWrappedMultiBufferSlice slice{};
                status = mxlFlowReaderGetSamplesNonBlocking(reader, runtime.headIndex, 1, &slice);
                if (status == MXL_STATUS_OK && head != 0)
                {
                    fresh += static_cast<long long>(runtime.headIndex - head);
                }
                head = runtime.headIndex;
            }
            else
            {
                // The head stands still: ask for the next sample, which lets MXL check the flow's file.
                mxlWrappedMultiBufferSlice slice{};
                status = mxlFlowReaderGetSamplesNonBlocking(reader, runtime.headIndex == UINT64_MAX ? 1 : runtime.headIndex + 1, 1, &slice);
            }
        }
        last = static_cast<int>(status);
        if (status == MXL_ERR_FLOW_INVALID)
        {
            if (reopen)
            {
                mxlReleaseFlowReader(instance, reader);
                reader = nullptr;
                reopens += 1;
            }
            else
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
        }
    }
    if (reader != nullptr)
    {
        mxlReleaseFlowReader(instance, reader);
    }
    mxlDestroyInstance(instance);
    return 0;
}

int main(int argc, char** argv)
{
    if (argc > 5 && std::string(argv[1]) == "watch")
    {
        return watchFlow(argv[2], argv[3], std::atoi(argv[4]), std::atoi(argv[5]) != 0);
    }
    if (argc > 4 && std::string(argv[1]) == "follow")
    {
        return followFlow(argv[2], argv[3], std::atoi(argv[4]));
    }
    if (argc > 4 && std::string(argv[1]) == "audit")
    {
        return auditFlow(argv[2], argv[3], std::atoi(argv[4]));
    }
    if (argc > 4 && std::string(argv[1]) == "history")
    {
        return historyFlow(argv[2], argv[3], std::atoi(argv[4]));
    }
    if (argc > 1 && std::string(argv[1]) == "read")
    {
        return readFlow(argc > 2 ? argv[2] : "/dev/shm/mxl-b/mirror", argc > 3 ? argv[3] : "", argc > 4 ? std::atoi(argv[4]) : 20);
    }
    if (argc > 6 && std::string(argv[1]) == "video")
    {
        return writeVideo(argv[2], argv[3], argv[4], std::atoi(argv[5]), std::atoll(argv[6]), argc > 7 ? std::atoi(argv[7]) : 0,
            argc > 8 ? std::atoi(argv[8]) : 0, argc > 9 ? std::atoi(argv[9]) : 3);
    }
    if (argc > 5 && std::string(argv[1]) == "rate")
    {
        return rateFlow(argv[2], argv[3], std::atoi(argv[4]), std::atof(argv[5]));
    }
    if (argc > 6 && std::string(argv[1]) == "audio")
    {
        return writeAudio(argv[2], argv[3], argv[4], std::atoi(argv[5]), std::atoll(argv[6]), argc > 7 ? std::atoi(argv[7]) : 48);
    }
    if (argc > 5 && std::string(argv[1]) == "samples")
    {
        return sampleRateFlow(argv[2], argv[3], std::atoi(argv[4]), std::atof(argv[5]));
    }
    std::string domain = argc > 1 ? argv[1] : "/dev/shm/mxl-a/src";
    std::string flowId = argc > 2 ? argv[2] : "11111111-1111-4111-8111-111111111111";
    int frames = argc > 3 ? std::atoi(argv[3]) : 100;
    std::filesystem::create_directories(domain);
    writeFile(std::filesystem::path(domain) / "options.json", "{\"urn:x-mxl:option:history_duration/v1.0\":1000000000}");
    writeFile(std::filesystem::path(domain) / "domain_def.json", std::string("{\"id\":\"") + "aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa" + "\"}");
    std::string def = std::string(R"({
  "id": ")") + flowId +
                      R"(",
  "label": "pattern",
  "description": "integration writer",
  "format": "urn:x-nmos:format:data",
  "media_type": "video/smpte291",
  "grain_rate": {"numerator": 25, "denominator": 1},
  "tags": {"urn:x-nmos:tag:grouphint/v1.0": ["pattern:Data"]}
})";
    auto* instance = mxlCreateInstance(domain.c_str(), "");
    if (instance == nullptr)
    {
        std::cerr << "mxlCreateInstance failed\n";
        return 1;
    }
    mxlFlowWriter writer = nullptr;
    mxlFlowConfigInfo info{};
    bool created = false;
    if (mxlCreateFlowWriter(instance, def.c_str(), nullptr, &writer, &info, &created) != MXL_STATUS_OK)
    {
        std::cerr << "mxlCreateFlowWriter failed\n";
        return 1;
    }
    std::cout << "writing " << frames << " grains to " << flowId << " created=" << created << "\n";
    for (int i = 0; i < frames; ++i)
    {
        auto const index = mxlGetCurrentIndex(&info.common.grainRate);
        mxlGrainInfo grain{};
        std::uint8_t* payload = nullptr;
        if (mxlFlowWriterOpenGrain(writer, index, &grain, &payload) != MXL_STATUS_OK)
        {
            std::cerr << "open failed at " << index << "\n";
            return 1;
        }
        if (payload != nullptr && grain.grainSize >= 8)
        {
            std::memcpy(payload, &index, sizeof(index));
        }
        grain.validSlices = grain.totalSlices;
        grain.flags &= ~MXL_GRAIN_FLAG_INVALID;
        grain.index = index;
        if (mxlFlowWriterCommitGrain(writer, &grain) != MXL_STATUS_OK)
        {
            std::cerr << "commit failed\n";
            return 1;
        }
        std::cout << index << "\n";
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
    }
    mxlReleaseFlowWriter(instance, writer);
    mxlDestroyInstance(instance);
    return 0;
}
