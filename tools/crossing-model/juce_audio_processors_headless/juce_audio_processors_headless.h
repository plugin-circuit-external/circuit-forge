// The little of JUCE that modules/wclap_juce/editor_bridge.h needs, with a clock of the test's own
#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#define jassert(x)

namespace juce
{
using uint8 = std::uint8_t;
using uint16 = std::uint16_t;
using uint32 = std::uint32_t;
using int32 = std::int32_t;

struct String
{
    std::string text;
    String (int number) : text (std::to_string (number)) {}
    int hashCode() const { return (int) std::hash<std::string> {} (text); }
};

template <typename T> bool approximatelyEqual (T a, T b) { return a == b || std::abs (a - b) <= (T) 1e-7; }
template <typename T> T jlimit (T low, T high, T value) { return value < low ? low : (value > high ? high : value); }
template <typename T> T jmax (T a, T b) { return a > b ? a : b; }

struct Time
{
    static inline uint32 now = 1000;
    static uint32 getMillisecondCounter() { return now; }
};

template <typename T>
struct ScopedValueSetter
{
    ScopedValueSetter (T& target, T value) : v (target), old (target) { v = value; }
    ~ScopedValueSetter() { v = old; }
    T& v;
    T old;
};

struct MemoryBlock
{
    std::vector<char> bytes;
    MemoryBlock() = default;
    MemoryBlock (const void* data, size_t size) : bytes ((const char*) data, (const char*) data + size) {}
    void reset() { bytes.clear(); }
    void* getData() { return bytes.data(); }
    size_t getSize() const { return bytes.size(); }
    bool operator== (const MemoryBlock& other) const { return bytes == other.bytes; }
};

struct MidiMessage
{
    const uint8* getRawData() const { return nullptr; }
    int getRawDataSize() const { return 0; }
    static MidiMessage noteOn (int, int, float) { return {}; }
    static MidiMessage noteOff (int, int, float) { return {}; }
};

struct MidiKeyboardState
{
    struct Listener
    {
        virtual ~Listener() = default;
        virtual void handleNoteOn (MidiKeyboardState*, int, int, float) = 0;
        virtual void handleNoteOff (MidiKeyboardState*, int, int, float) = 0;
    };
    void addListener (Listener*) {}
    void removeListener (Listener*) {}
};

struct AudioProcessor;

struct AudioProcessorParameter
{
    virtual ~AudioProcessorParameter() = default;
    int getParameterIndex() const { return 0; }
    float getValue() const { return value; }
    void setValue (float v) { value = v; }
    void sendValueChangedMessageToListeners (float);
    AudioProcessor* processor = nullptr;
    float value = 0.0f;
};

struct AudioProcessorParameterWithID : AudioProcessorParameter
{
    String paramID { 0 };
};

struct AudioProcessorListener
{
    struct ChangeDetails
    {
        bool nonParameterStateChanged = false;
    };
    virtual ~AudioProcessorListener() = default;
    virtual void audioProcessorParameterChanged (AudioProcessor*, int, float) = 0;
    virtual void audioProcessorChanged (AudioProcessor*, const ChangeDetails&) = 0;
    virtual void audioProcessorParameterChangeGestureBegin (AudioProcessor*, int) {}
    virtual void audioProcessorParameterChangeGestureEnd (AudioProcessor*, int) {}
};

/** One parameter, and the state is its value. */
struct AudioProcessor
{
    std::vector<AudioProcessorParameter*> parameters;
    AudioProcessorListener* listener = nullptr;

    std::vector<AudioProcessorParameter*>& getParameters() { return parameters; }
    void addListener (AudioProcessorListener* l) { listener = l; }
    void removeListener (AudioProcessorListener*) { listener = nullptr; }
    void getStateInformation (MemoryBlock& state) { state = { &parameters[0]->value, sizeof (float) }; }
    void setStateInformation (const void* data, int size)
    {
        if (size != sizeof (float))
            return;
        std::memcpy (&parameters[0]->value, data, sizeof (float));
        parameters[0]->sendValueChangedMessageToListeners (parameters[0]->value);
    }
};

inline void AudioProcessorParameter::sendValueChangedMessageToListeners (float v)
{
    if (processor->listener != nullptr)
        processor->listener->audioProcessorParameterChanged (processor, 0, v);
}
} // namespace juce
