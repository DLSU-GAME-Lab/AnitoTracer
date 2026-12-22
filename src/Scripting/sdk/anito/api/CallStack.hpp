#pragma once

// Script call stack: gives runtime errors a stack trace and turns runaway recursion into a
// reported "stack overflow" instead of a native crash.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>

namespace anito {

constexpr std::size_t kMaxCallDepth = 500;

namespace detail {
// Plain data on purpose: a thread_local with a destructor (e.g. std::vector) inside a hot-reloaded
// DLL leaves a dangling destructor behind when the DLL is unloaded, which crashes the host.
struct CallStackState {
    const char* names[kMaxCallDepth + 1];
    std::uintptr_t addresses[kMaxCallDepth + 1];
    std::size_t depth;
    bool overflowed; // Set until the outermost script call returns, so one overflow is reported once.
};

inline CallStackState& CallStack() {
    static thread_local CallStackState state{};
    return state;
}
} // namespace detail

// Prints the active script frames, innermost first. Consecutive repeats (recursion) are collapsed.
inline void PrintStackTrace() {
    const auto& state = detail::CallStack();
    for (std::size_t i = state.depth; i > 0;) {
        const char* name = state.names[i - 1];
        std::size_t run = 1;
        while (i > run && std::strcmp(state.names[i - 1 - run], name) == 0) ++run;
        std::cout << "    at " << name;
        if (run > 1) std::cout << " (x" << run << ")";
        std::cout << std::endl;
        i -= run;
    }
}

// Declared first in every script function. When ok() is false the function must return immediately.
class CallFrame {
public:
    explicit CallFrame(const char* name) {
        auto& state = detail::CallStack();
        const auto address = reinterpret_cast<std::uintptr_t>(this);
        // The stack grows downwards, so frames at or below this address belong to calls that were
        // abandoned (e.g. the host recovered from a fault) and never ran their destructors.
        while (state.depth > 0 && state.addresses[state.depth - 1] <= address) --state.depth;
        if (state.depth == 0) state.overflowed = false;

        if (state.overflowed) {
            m_ok = false;
            return;
        }
        if (state.depth >= kMaxCallDepth) {
            state.overflowed = true;
            m_ok = false;
            std::cout << "[Script] Runtime error: stack overflow (call depth exceeded " << kMaxCallDepth << ")" << std::endl;
            PrintStackTrace();
            return;
        }
        state.names[state.depth] = name;
        state.addresses[state.depth] = address;
        ++state.depth;
        m_pushed = true;
    }
    ~CallFrame() {
        auto& state = detail::CallStack();
        if (m_pushed && state.depth > 0) --state.depth;
    }
    CallFrame(const CallFrame&) = delete;
    CallFrame& operator=(const CallFrame&) = delete;

    bool ok() const { return m_ok; }

private:
    bool m_ok = true;
    bool m_pushed = false;
};

} // namespace anito
