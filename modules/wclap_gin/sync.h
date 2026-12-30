/*
    What the editor (ui.wasm) and the engine (module.wasm) exchange beside parameters and whole states. Both sides hold a complete
    processor. The editor's never plays: it is what the editor edits and reads.

        scope     module -> UI   samples of the output for the oscilloscope, one float each
        file      both           a file of the user's folder (presets and settings), see wclap_juce/file_sync.h
        filesDone module -> UI   all of the user's files were sent
        scale     UI -> module   the size of a gin::ScaledPluginEditor, f32, 1 for 100 %
        key       UI -> module   played on an on-screen keyboard: u8 channel, u8 key, f32 velocity, 0 for let go
        held      module -> UI   the keys that are down: for each keyboard 128 u16, a bit for each channel
*/

#pragma once

#include GIN_PROCESSOR_HEADER

#include <wclap_juce/file_sync.h>
#include <wclap_juce/protocol.h>

namespace gin_sync
{
enum Frame : uint8_t
{
    kScope = juce::webclap::protocol::firstPluginType,
    kFile,
    kFilesDone,
    kScale,
    kKey,
    kHeld
};

/** Of one frame. The rest waits for the next one. */
constexpr int maxScopeSamples = 16384;

/** The size of a gin::ScaledPluginEditor is in the state. The editor would take any number from there. */
inline bool isScale (float scale) { return scale >= 0.25f && scale <= 4.0f; }

inline void setEditorScale (gin::Processor& processor, float scale)
{
    if (isScale (scale))
        processor.state.getOrCreateChildWithName ("instance", nullptr).setProperty ("editorScale", scale, nullptr);
}

// Plugins with an oscilloscope have a gin::AudioFifo of one channel called fifo

template <typename Processor>
void clearScope (Processor& processor)
{
    if constexpr (requires { processor.fifo; })
        processor.fifo.pop (processor.fifo.getNumReady());
}

/** Empty if there is nothing to show. */
template <typename Processor>
void readScope (Processor& processor, std::vector<float>& samples)
{
    samples.clear();

    if constexpr (requires { processor.fifo; })
    {
        if (const auto numSamples = std::min (processor.fifo.getNumReady(), maxScopeSamples); numSamples > 0)
        {
            samples.resize ((size_t) numSamples);
            processor.fifo.readMono (samples.data(), numSamples);
        }
    }
}

template <typename Processor>
void writeScope (Processor& processor, const std::vector<float>& samples)
{
    if constexpr (requires { processor.fifo; })
        if (processor.fifo.getFreeSpace() >= (int) samples.size())
            processor.fifo.writeMono (samples.data(), (int) samples.size());
}

// Plugins with on-screen keyboards have
//   std::array<juce::MidiKeyboardState*, N> getKeyboards();                    of the keys that are down
//   void playKey (int channel, int key, float velocity);                       main thread, velocity 0 lets go
template <typename Processor>
constexpr bool hasKeyboards = requires (Processor& p) { p.getKeyboards(); p.playKey (1, 60, 1.0f); };

constexpr size_t keyFrameSize = 6;

template <typename Processor>
std::vector<juce::MidiKeyboardState*> getKeyboards (Processor& processor)
{
    if constexpr (hasKeyboards<Processor>)
    {
        const auto all = processor.getKeyboards();
        return { all.begin(), all.end() };
    }
    return {};
}

template <typename Processor>
void playKey (Processor& processor, int channel, int key, float velocity)
{
    if constexpr (hasKeyboards<Processor>)
        processor.playKey (channel, key, velocity);
}

template <typename Processor>
std::vector<uint16_t> getHeld (Processor& processor)
{
    std::vector<uint16_t> held;
    for (auto* keyboard : getKeyboards (processor))
        for (int key = 0; key < 128; ++key)
        {
            uint16_t channels = 0;
            for (int channel = 1; channel <= 16; ++channel)
                channels |= (uint16_t) (keyboard->isNoteOn (channel, key) ? 1 << (channel - 1) : 0);
            held.push_back (channels);
        }
    return held;
}
} // namespace gin_sync
