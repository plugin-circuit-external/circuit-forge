/*
    What the user does on the page, on its way from the main thread to the audio thread, for the layers with one queue for values
    and gestures. While no audio runs nobody takes the events, and the queue fills up. One left out would leave the page with a value the
    module doesn't have, so the rest waits on the main thread until there is room.
*/
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <vector>

namespace juce::webclap
{
/** Event has an index, and isValue() for those that a later value of the same index replaces. One producer, one consumer, no locks. */
template <typename Event, size_t capacity>
class PageQueue
{
public:
    // main thread
    void push (const Event& event)
    {
        if (waiting.empty() && write (event))
            return;
        if (event.isValue())
        {
            const auto last = std::find_if (waiting.rbegin(), waiting.rend(), [&] (const Event& e) { return e.index == event.index; });
            if (last != waiting.rend() && last->isValue() && last->type == event.type)
            {
                *last = event;
                return;
            }
        }
        waiting.push_back (event);
        someWait = true;
    }

    /** Often, for what found no room. True if some of it is on its way now: a host without audio has to be asked for a flush. */
    bool pushWaiting()
    {
        size_t numWritten = 0;
        while (numWritten < waiting.size() && write (waiting[numWritten]))
            ++numWritten;
        waiting.erase (waiting.begin(), waiting.begin() + (std::ptrdiff_t) numWritten);
        someWait = ! waiting.empty();
        return numWritten > 0;
    }

    /** The values so far are older than a state from the page. The audio thread leaves those out that numPopped() says are among them. */
    size_t forgetValues()
    {
        waiting.erase (std::remove_if (waiting.begin(), waiting.end(), [] (const Event& e) { return e.isValue(); }), waiting.end());
        someWait = ! waiting.empty();
        return writeIndex.load (std::memory_order_relaxed);
    }

    // any thread
    bool isWaiting() const { return someWait; }

    // audio thread
    bool pop (Event& event)
    {
        const auto r = readIndex.load (std::memory_order_relaxed);
        if (r == writeIndex.load (std::memory_order_acquire))
            return false;
        event = items[r % capacity];
        readIndex.store (r + 1, std::memory_order_release);
        return true;
    }

    size_t numPopped() const { return readIndex.load (std::memory_order_relaxed); }

private:
    bool write (const Event& event)
    {
        const auto w = writeIndex.load (std::memory_order_relaxed);
        if (w - readIndex.load (std::memory_order_acquire) == capacity)
            return false;
        items[w % capacity] = event;
        writeIndex.store (w + 1, std::memory_order_release);
        return true;
    }

    std::array<Event, capacity> items {};
    std::atomic<size_t> writeIndex { 0 }, readIndex { 0 };
    std::vector<Event> waiting;
    std::atomic<bool> someWait { false };
};
} // namespace juce::webclap
