#pragma once
// One process-wide "about to exit" hook, for the paths that leave with std::_Exit (no destructors, no atexit): the owner of state that must reach the disk
// (the trip log's checkpoint) installs it once, and the exit path runs it right before leaving. Header-only so every target that links an exit path gets it.
#include <functional>
#include <mutex>
#include <utility>

namespace app {

inline std::mutex& exitHookMutex() { static std::mutex m; return m; }
inline std::function<void()>& exitHookSlot() { static std::function<void()> f; return f; }

inline void setBeforeExit(std::function<void()> f) { std::lock_guard<std::mutex> l(exitHookMutex()); exitHookSlot() = std::move(f); }

// Runs the hook (if any). The hook itself must bound how long it waits.
inline void runBeforeExit() {
    std::function<void()> f;
    { std::lock_guard<std::mutex> l(exitHookMutex()); f = exitHookSlot(); }
    if (f) f();
}

}  // namespace app
