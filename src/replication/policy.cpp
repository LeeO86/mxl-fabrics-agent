#include "replication/policy.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace mfa
{
std::chrono::milliseconds nextBackoff(std::chrono::milliseconds current)
{
    return std::clamp(current * 2, std::chrono::milliseconds(250), std::chrono::milliseconds(30000));
}

bool shouldRebuild(StallInput const& in)
{
    if (!in.destError && !in.sourceError && !in.originMoved && !in.destClosed)
    {
        return false;
    }
    auto const base = in.sourceError || in.destClosed ? std::chrono::seconds(1) : std::chrono::seconds(5);
    return in.sinceGrain > base * (1LL << std::min<std::uint64_t>(in.stalls, 3));
}

bool originGap(std::uint64_t index, std::uint64_t head, bool readable, bool invalidEmpty, std::uint64_t slotIndex)
{
    return head != UINT64_MAX && index < head && (!readable || invalidEmpty || slotIndex != index);
}

bool rescanDue(bool linkUp, std::string const& netdev, std::chrono::steady_clock::duration sinceLast)
{
    return linkUp && !netdev.empty() && sinceLast >= std::chrono::seconds(5);
}

std::uint64_t fileInode(std::string const& path)
{
    struct stat st{};
    return ::stat(path.c_str(), &st) == 0 ? static_cast<std::uint64_t>(st.st_ino) : 0;
}

std::string originChange(std::string const& dataFile, std::uint64_t inode)
{
    auto const now = fileInode(dataFile);
    if (now == 0)
    {
        return "origin flow deleted";
    }
    return now == inode ? std::string() : std::string("origin flow re-created");
}

namespace
{
// Offsets in MXL's flow data file (mxlFlowInfo, version 1): 8 bytes version and size, 128 bytes common
// configuration, then the discrete one (4 slice sizes, grain count) or the continuous one (channel count,
// buffer length). A grain file starts with mxlGrainInfo: version, size, index, flags, grainSize, totalSlices.
constexpr std::size_t kFormatOffset = 8 + 16;
constexpr std::size_t kSpecificOffset = 8 + 128;
constexpr std::size_t kGrainSizeOffset = 20;
constexpr std::size_t kGrainHeaderBytes = 8192;

template<typename T>
T readAt(unsigned char const* buf, std::size_t offset)
{
    T value{};
    std::memcpy(&value, buf + offset, sizeof(value));
    return value;
}

std::string range(std::uint64_t low, std::uint64_t high)
{
    return low == high ? std::to_string(low) : std::to_string(low) + ".." + std::to_string(high);
}
} // namespace

FlowLayout readFlowLayout(std::string const& flowDir)
{
    FlowLayout layout;
    int fd = ::open((flowDir + "/data").c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
    {
        return layout;
    }
    struct stat st{};
    unsigned char buf[kSpecificOffset + 20];
    bool const ok = ::fstat(fd, &st) == 0 && ::pread(fd, buf, sizeof(buf), 0) == static_cast<ssize_t>(sizeof(buf));
    ::close(fd);
    if (!ok || readAt<std::uint32_t>(buf, 0) != 1)
    {
        return layout;
    }
    layout.inode = static_cast<std::uint64_t>(st.st_ino);
    // MXL_DATA_FORMAT_AUDIO is 2: the only continuous format.
    if (readAt<std::uint32_t>(buf, kFormatOffset) == 2)
    {
        layout.ring = readAt<std::uint32_t>(buf, kSpecificOffset + 4);
        return layout;
    }
    layout.sliceSize = readAt<std::uint32_t>(buf, kSpecificOffset);
    layout.ring = readAt<std::uint32_t>(buf, kSpecificOffset + 16);
    for (std::uint32_t i = 0; i < layout.ring && i < 4096; ++i)
    {
        int grain = ::open((flowDir + "/grains/data." + std::to_string(i)).c_str(), O_RDONLY | O_CLOEXEC);
        if (grain < 0)
        {
            continue;
        }
        unsigned char header[kGrainSizeOffset + 6];
        if (::fstat(grain, &st) == 0 && ::pread(grain, header, sizeof(header), 0) == static_cast<ssize_t>(sizeof(header)))
        {
            auto const size = readAt<std::uint32_t>(header, kGrainSizeOffset);
            auto const slices = readAt<std::uint16_t>(header, kGrainSizeOffset + 4);
            auto const file = static_cast<std::uint64_t>(st.st_size);
            bool const first = layout.fileMax == 0;
            layout.grainSizeMin = first ? size : std::min(layout.grainSizeMin, size);
            layout.grainSizeMax = std::max(layout.grainSizeMax, size);
            layout.slicesMin = first ? slices : std::min<std::uint32_t>(layout.slicesMin, slices);
            layout.slicesMax = std::max<std::uint32_t>(layout.slicesMax, slices);
            layout.fileMin = first ? file : std::min(layout.fileMin, file);
            layout.fileMax = std::max(layout.fileMax, file);
        }
        ::close(grain);
    }
    return layout;
}

std::size_t repairGrainHeaders(std::string const& flowDir)
{
    auto const layout = readFlowLayout(flowDir);
    if (layout.fileMax == 0 || (layout.grainSizeMin == layout.grainSizeMax && layout.grainSizeMin + kGrainHeaderBytes == layout.fileMin &&
                                   layout.fileMin == layout.fileMax))
    {
        return 0;
    }
    std::size_t fixed = 0;
    for (std::uint32_t i = 0; i < layout.ring; ++i)
    {
        int const grain = ::open((flowDir + "/grains/data." + std::to_string(i)).c_str(), O_RDWR | O_CLOEXEC);
        if (grain < 0)
        {
            continue;
        }
        struct stat st{};
        std::uint32_t size = 0;
        if (::fstat(grain, &st) == 0 && static_cast<std::uint64_t>(st.st_size) > kGrainHeaderBytes &&
            ::pread(grain, &size, sizeof(size), kGrainSizeOffset) == static_cast<ssize_t>(sizeof(size)))
        {
            auto const want = static_cast<std::uint32_t>(static_cast<std::uint64_t>(st.st_size) - kGrainHeaderBytes);
            if (size != want && ::pwrite(grain, &want, sizeof(want), kGrainSizeOffset) == static_cast<ssize_t>(sizeof(want)))
            {
                ++fixed;
            }
        }
        ::close(grain);
    }
    return fixed;
}

std::string layoutText(FlowLayout const& layout)
{
    if (layout.inode == 0)
    {
        return {};
    }
    auto text = "inode=" + std::to_string(layout.inode) + " ring=" + std::to_string(layout.ring);
    if (layout.fileMax != 0)
    {
        text += " slice=" + std::to_string(layout.sliceSize) + " grain_size=" + range(layout.grainSizeMin, layout.grainSizeMax) +
                " slices=" + range(layout.slicesMin, layout.slicesMax) + " grain_file=" + range(layout.fileMin, layout.fileMax);
    }
    return text;
}

FlowLayout parseLayoutText(std::string const& text)
{
    FlowLayout layout;
    std::size_t at = 0;
    while (at < text.size())
    {
        auto const end = std::min(text.find(' ', at), text.size());
        auto const item = text.substr(at, end - at);
        at = end + 1;
        auto const eq = item.find('=');
        if (eq == std::string::npos)
        {
            continue;
        }
        auto const key = item.substr(0, eq);
        auto const value = item.substr(eq + 1);
        auto const dots = value.find("..");
        auto const low = std::strtoull(value.c_str(), nullptr, 10);
        auto const high = dots == std::string::npos ? low : std::strtoull(value.c_str() + dots + 2, nullptr, 10);
        if (key == "inode")
        {
            layout.inode = low;
        }
        else if (key == "ring")
        {
            layout.ring = static_cast<std::uint32_t>(low);
        }
        else if (key == "slice")
        {
            layout.sliceSize = static_cast<std::uint32_t>(low);
        }
        else if (key == "grain_size")
        {
            layout.grainSizeMin = static_cast<std::uint32_t>(low);
            layout.grainSizeMax = static_cast<std::uint32_t>(high);
        }
        else if (key == "slices")
        {
            layout.slicesMin = static_cast<std::uint32_t>(low);
            layout.slicesMax = static_cast<std::uint32_t>(high);
        }
        else if (key == "grain_file")
        {
            layout.fileMin = low;
            layout.fileMax = high;
        }
    }
    return layout;
}

std::string layoutMismatch(FlowLayout const& origin, FlowLayout const& mirror)
{
    if (origin.fileMax == 0)
    {
        return {};
    }
    if (origin.grainSizeMax + kGrainHeaderBytes > origin.fileMin)
    {
        return "an origin grain header says " + std::to_string(origin.grainSizeMax) + " payload bytes, its file holds " +
               std::to_string(origin.fileMin - std::min<std::uint64_t>(origin.fileMin, kGrainHeaderBytes));
    }
    // A mirror header that says less than its file: a target set up from it is too short for a whole grain
    // (repairGrainHeaders puts the headers right before every target set-up).
    if (mirror.fileMax != 0 && mirror.grainSizeMin + kGrainHeaderBytes < mirror.fileMin)
    {
        return "a mirror grain header says " + std::to_string(mirror.grainSizeMin) + " payload bytes, its file holds " +
               std::to_string(mirror.fileMin - kGrainHeaderBytes);
    }
    // The source sends a whole grain with the size its header had when the replication was set up.
    if (origin.grainSizeMin + kGrainHeaderBytes < origin.fileMin)
    {
        return "an origin grain header says " + std::to_string(origin.grainSizeMin) + " payload bytes, its file holds " +
               std::to_string(origin.fileMin - kGrainHeaderBytes);
    }
    if (origin.grainSizeMin != origin.grainSizeMax || origin.slicesMin != origin.slicesMax)
    {
        return "the origin's grain headers differ (grain_size " + range(origin.grainSizeMin, origin.grainSizeMax) + ", slices " +
               range(origin.slicesMin, origin.slicesMax) + ")";
    }
    if (mirror.fileMax == 0)
    {
        return {};
    }
    if (origin.grainSizeMax + kGrainHeaderBytes > mirror.fileMin)
    {
        return "an origin grain has " + std::to_string(origin.grainSizeMax) + " payload bytes, a mirror grain file holds " +
               std::to_string(mirror.fileMin - std::min<std::uint64_t>(mirror.fileMin, kGrainHeaderBytes));
    }
    if (origin.sliceSize != mirror.sliceSize)
    {
        return "slice size " + std::to_string(origin.sliceSize) + " in the origin, " + std::to_string(mirror.sliceSize) + " in the mirror";
    }
    return {};
}

void FailureWindow::note(std::chrono::steady_clock::time_point now)
{
    times_.erase(std::remove_if(times_.begin(), times_.end(), [&](auto const& t) { return now - t > std::chrono::seconds(60); }), times_.end());
    times_.push_back(now);
}

std::size_t FailureWindow::count(std::chrono::steady_clock::time_point now) const
{
    return static_cast<std::size_t>(
        std::count_if(times_.begin(), times_.end(), [&](auto const& t) { return now - t <= std::chrono::seconds(60); }));
}

bool FailureWindow::logDue(std::chrono::steady_clock::time_point now)
{
    if (!failing(now) || (loggedAt_ != std::chrono::steady_clock::time_point{} && now - loggedAt_ < std::chrono::minutes(10)))
    {
        return false;
    }
    loggedAt_ = now;
    return true;
}

std::string chooseOrigin(std::vector<OriginCandidate> const& candidates, std::string const& current)
{
    auto rank = [](OriginCandidate const& c) { return c.live ? 2 : c.active ? 1 : 0; };
    OriginCandidate const* best = nullptr;
    for (auto const& c : candidates)
    {
        if (best == nullptr || rank(c) > rank(*best) ||
            (rank(c) == rank(*best) && c.host != best->host && (c.host == current || (best->host != current && c.host < best->host))))
        {
            best = &c;
        }
    }
    return best != nullptr ? best->host : std::string();
}

double indexesToMs(std::uint64_t indexes, std::int64_t numerator, std::int64_t denominator)
{
    if (numerator <= 0 || denominator <= 0)
    {
        return 0.0;
    }
    auto const ms = static_cast<double>(indexes) * 1000.0 * static_cast<double>(denominator) / static_cast<double>(numerator);
    return std::round(ms * 1000.0) / 1000.0; // whole microseconds
}
} // namespace mfa
