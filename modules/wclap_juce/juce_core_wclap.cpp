// juce_core with the file and thread natives JUCE's own wasm target leaves out. Compile this instead of
// juce_core/juce_core.cpp.

#if ! defined (__EMSCRIPTEN__)
 #include <time.h>
 #include <atomic>

// JUCE converts this clock's milliseconds from double to uint32, which saturates if the host counts them from 1970 (a
// web host has nothing better in an audio worklet): the millisecond counter stood still and no timer ever fired.
// Counted from the first call instead.
static int clockSinceFirstCall (clockid_t id, timespec* t)
{
    const auto result = clock_gettime (id, t);
    if (id == CLOCK_MONOTONIC)
    {
        static std::atomic<time_t> start { -1 };
        auto first = start.load (std::memory_order_relaxed);
        if (first < 0 && start.compare_exchange_strong (first, t->tv_sec))
            first = t->tv_sec;
        t->tv_sec -= first;
    }
    return result;
}
 #define clock_gettime clockSinceFirstCall
#endif

#include <juce_core/juce_core.cpp>
#undef clock_gettime

#if JUCE_WASM
 #include "native/files.cpp"
#endif
