/*
    The notes of an editor's keyboard on their way to the audio thread, for all layers. While no audio runs nobody takes them, and the
    queue fills up. The end of a note must not get lost then, it would sound for good: a place stays free for the end of every held key,
    and what finds none is left out as a whole.
*/
#pragma once

#include <array>
#include <atomic>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace juce::webclap
{
class PageNotes
{
public:
    struct Message
    {
        uint8_t data[3];
        uint8_t size;
    };

    /** Main thread. 1 to 3 bytes of MIDI. */
    void push (const uint8_t* data, size_t size)
    {
        if (size < 1 || size > 3)
            return;
        Message message { {}, (uint8_t) size };
        std::memcpy (message.data, data, size);

        const auto kind = data[0] & 0xf0;
        if (size == 3 && (kind == 0x80 || kind == 0x90))
        {
            const auto key = (data[0] & 0x0fu) * 128u + (data[1] & 0x7fu);
            if (kind == 0x80 || data[2] == 0)
            {
                if (held[key])
                {
                    held[key] = false;
                    write (message);
                    return;
                }
            }
            else if (numFree() > held.count() + (held[key] ? 0 : 1)) // this one, and the ends of all, its own included
            {
                held[key] = true;
                write (message);
                return;
            }
            else
            {
                return;
            }
        }
        if (numFree() > held.count())
            write (message);
    }

    /** Main thread: the page is gone, lets go of its keys. */
    void releaseAll()
    {
        for (size_t key = 0; held.any() && key < held.size(); ++key)
            if (held[key])
            {
                held[key] = false;
                write ({ { uint8_t (0x80 | key / 128), uint8_t (key % 128), 0 }, 3 });
            }
    }

    /** Audio thread. */
    bool pop (Message& message)
    {
        const auto r = read.load (std::memory_order_relaxed);
        if (r == written.load (std::memory_order_acquire))
            return false;
        message = items[r % items.size()];
        read.store (r + 1, std::memory_order_release);
        return true;
    }

private:
    size_t numFree() const { return items.size() - (written.load (std::memory_order_relaxed) - read.load (std::memory_order_acquire)); }

    void write (const Message& message)
    {
        const auto w = written.load (std::memory_order_relaxed);
        items[w % items.size()] = message;
        written.store (w + 1, std::memory_order_release);
    }

    std::array<Message, 256> items {};
    std::atomic<size_t> written { 0 }, read { 0 };
    std::bitset<16 * 128> held; // channel * 128 + key
};
} // namespace juce::webclap
