#pragma once

#include <atomic>
#include <functional>

// Between MXL and libfabric in lane-tests (fabric_shim.cpp): the tcp provider then asks for a posted receive per write with
// immediate data (FI_RX_CQ_DATA), as verbs does, and the calls that matter are counted. It shows what MXL posts and when,
// not what a NIC does without a receive.
namespace shim
{
inline std::atomic<bool> needReceives{false}; // set before the MXL fabrics are opened
inline std::atomic<int> posted{0};            // receives posted
inline std::atomic<int> refuse{0};            // so many posts fail with -FI_EAGAIN
inline std::atomic<int> refused{0};
inline std::atomic<int> written{0};           // completions of writes with immediate data that were read
inline std::atomic<bool> hold{false};         // completions of such writes stay in the queue: the target is not read
inline std::atomic<int> waiting{0};           // so many wait
inline std::function<void()> onRead;          // called with each of them, on the thread that reads it (set before hold is cleared)
inline std::atomic<bool> failRead{false};     // the next read of a target's completion queue gives an error completion
inline std::atomic<bool> noMemory{false};     // registrations of memory fail with -FI_ENOMEM
inline std::atomic<int> regions{0};           // memory regions registered and not closed
} // namespace shim
