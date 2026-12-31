// A juce::AudioProcessor as a WCLAP plugin, see plugin.h.
//
// Parameters keep JUCE's normalised range (0..1); their CLAP id is clapIdFor() (editor_bridge.h), so the editor, this
// module and the host name a parameter the same way.
//
// Who hears about a changed parameter depends on who changed it: the host's changes go to the page, the page's go to
// the host, the plugin's own go to both. Each direction is one atomic flag per parameter, set by whichever thread
// changed it and cleared by the thread that reports it, together with the value at that moment.

#include "plugin.h"

#include "editor_bridge.h"
#include "page_notes.h"

#include <clap/clap.h>
#include <clap/ext/draft/webview.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <string_view>
#include <unordered_map>
#include <vector>

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter();

namespace juce::webclap
{
int dispatchPendingMessages(); // native/messaging.cpp
int getNumPostedMessages();
}

namespace wclap_juce
{

__attribute__ ((weak)) std::unique_ptr<PageExtension> createPageExtension() { return nullptr; }

namespace
{
namespace protocol = juce::webclap::protocol;
using juce::webclap::PageNotes;

enum class Origin
{
    plugin,
    host,
    page
};

const clap_plugin_descriptor_t* getDescriptor();

thread_local Origin currentOrigin = Origin::plugin;

constexpr uint32_t programsHeight = 28; // of the page's menu, CSS pixels
constexpr char programMark[8] { 'J', 'U', 'C', 'E', 'p', 'r', 's', 't' }; // ends a state with a program's number

/** One producer, one consumer, no locks. */
template <typename T, size_t capacity>
class Ring
{
public:
    bool push (const T& value)
    {
        const auto w = writeIndex.load (std::memory_order_relaxed);
        if (w - readIndex.load (std::memory_order_acquire) == capacity)
            return false;
        items[w % capacity] = value;
        writeIndex.store (w + 1, std::memory_order_release);
        return true;
    }

    bool pop (T& value)
    {
        const auto r = readIndex.load (std::memory_order_relaxed);
        if (r == writeIndex.load (std::memory_order_acquire))
            return false;
        value = items[r % capacity];
        readIndex.store (r + 1, std::memory_order_release);
        return true;
    }

private:
    std::array<T, capacity> items {};
    std::atomic<size_t> writeIndex { 0 }, readIndex { 0 };
};

class PlayHead final : public juce::AudioPlayHead
{
public:
    void set (const clap_event_transport_t* t, double rate)
    {
        valid = t != nullptr;
        if (valid)
            transport = *t;
        sampleRate = rate;
    }

    juce::Optional<PositionInfo> getPosition() const override
    {
        if (! valid)
            return {};

        PositionInfo info;
        const auto has = [this] (uint32_t flag) { return (transport.flags & flag) != 0; };

        if (has (CLAP_TRANSPORT_HAS_TEMPO))
            info.setBpm (transport.tempo);
        if (has (CLAP_TRANSPORT_HAS_TIME_SIGNATURE))
            info.setTimeSignature (juce::AudioPlayHead::TimeSignature { transport.tsig_num, transport.tsig_denom });
        if (has (CLAP_TRANSPORT_HAS_BEATS_TIMELINE))
        {
            info.setPpqPosition ((double) transport.song_pos_beats / (double) CLAP_BEATTIME_FACTOR);
            info.setPpqPositionOfLastBarStart ((double) transport.bar_start / (double) CLAP_BEATTIME_FACTOR);
            info.setBarCount (transport.bar_number);
        }
        if (has (CLAP_TRANSPORT_HAS_SECONDS_TIMELINE))
        {
            const auto seconds = (double) transport.song_pos_seconds / (double) CLAP_SECTIME_FACTOR;
            info.setTimeInSeconds (seconds);
            info.setTimeInSamples ((juce::int64) std::llround (seconds * sampleRate));
        }
        info.setIsPlaying (has (CLAP_TRANSPORT_IS_PLAYING));
        info.setIsRecording (has (CLAP_TRANSPORT_IS_RECORDING));
        info.setIsLooping (has (CLAP_TRANSPORT_IS_LOOP_ACTIVE));
        if (has (CLAP_TRANSPORT_IS_LOOP_ACTIVE) && has (CLAP_TRANSPORT_HAS_BEATS_TIMELINE))
            info.setLoopPoints (juce::AudioPlayHead::LoopPoints { (double) transport.loop_start_beats / (double) CLAP_BEATTIME_FACTOR,
                                                                  (double) transport.loop_end_beats / (double) CLAP_BEATTIME_FACTOR });
        return info;
    }

private:
    clap_event_transport_t transport {};
    double sampleRate = 0.0;
    bool valid = false;
};

/** Also right with -ffast-math, where the compiler may take std::isnan() for always false. */
static bool isNan (float value)
{
    uint32_t bits = 0;
    std::memcpy (&bits, &value, sizeof (bits));
    return (bits & 0x7fffffffu) > 0x7f800000u;
}

/** The processor's programs as a parameter, see plugin.h. It isn't one of the processor's own, and it only stores what is asked for:
    the main thread changes the program. Requests are numbered: a value set after one belongs to it (Parameter::later). */
class ProgramParameter final : public juce::AudioProcessorParameter
{
public:
    struct Request
    {
        uint32_t number = 0; // of the last request
        int32_t program = -1; // -1: nothing to do
    };

    explicit ProgramParameter (juce::AudioProcessor& p)
        : processor (p), numPrograms (p.getNumPrograms()), defaultProgram (p.getCurrentProgram()) {}

    int getProgram() const
    {
        const auto asked = requested.load().program;
        return asked >= 0 ? asked : getProcessorsProgram();
    }

    int getProcessorsProgram() const { return juce::jlimit (0, numPrograms - 1, processor.getCurrentProgram()); }
    bool isRequested() const { return requested.load().program >= 0; }

    /** The plugin has changed it by itself, and nobody was told. */
    bool hasMoved() const { return ! isRequested() && getProcessorsProgram() != known; }

    /** Nothing to do any more, unless there is a newer request. */
    void finish (Request done) { requested.compare_exchange_strong (done, { done.number, -1 }); }

    int toProgram (float value) const { return juce::roundToInt (juce::jlimit (0.0f, 1.0f, value) * (float) (numPrograms - 1)); }
    float toValue (int program) const { return (float) program / (float) (numPrograms - 1); }

    float getValue() const override { return toValue (getProgram()); }
    void setValue (float value) override
    {
        auto last = requested.load();
        while (! requested.compare_exchange_weak (last, { last.number + 1, toProgram (value) })) {}
    }
    float getDefaultValue() const override { return toValue (juce::jlimit (0, numPrograms - 1, defaultProgram)); }
    juce::String getName (int length) const override { return juce::String ("Program").substring (0, length); }
    juce::String getLabel() const override { return {}; }
    int getNumSteps() const override { return numPrograms; }
    bool isDiscrete() const override { return true; }
    juce::String getText (float value, int length) const override { return getProgramName (toProgram (value)).substring (0, length); }

    juce::String getProgramName (int program) const
    {
        const auto name = processor.getProgramName (program).trim();
        return name.isNotEmpty() ? name : juce::String (program + 1);
    }

    float getValueForText (const juce::String& text) const override
    {
        for (int i = 0; i < numPrograms; ++i)
            if (getProgramName (i) == text.trim())
                return toValue (i);
        return std::numeric_limits<float>::quiet_NaN();
    }

    juce::AudioProcessor& processor;
    const int numPrograms, defaultProgram;
    std::atomic<Request> requested { Request {} };
    std::atomic<int> known { getProcessorsProgram() }; // what the host and the page were told, written on the main thread
    static_assert (std::atomic<Request>::is_always_lock_free);
};

//==============================================================================
class Plugin final : private juce::AudioProcessorListener
{
public:
    explicit Plugin (const clap_host_t* h);
    ~Plugin() override
    {
        if (timerId != CLAP_INVALID_ID)
            hostTimer->unregister_timer (host, timerId);
        if (processor != nullptr)
            processor->removeListener (this);
    }

    const clap_plugin_t* get() const { return &plugin; }

private:
    struct Gesture
    {
        clap_id id;
        bool begin;
    };

    struct Parameter
    {
        juce::AudioProcessorParameter* parameter = nullptr;
        clap_id id = 0;
        std::atomic<bool> tellHost { false };
        protocol::TellPage tellPage;
        /** The last value that the host set while a program was requested, which would overwrite it. */
        struct Later
        {
            uint32_t request = 0;
            float value = 0.0f;
        };
        std::atomic<Later> later { Later {} };
        static_assert (std::atomic<Later>::is_always_lock_free);
        double maximum = 1.0; // 1: JUCE's normalised range, more: whole numbers from 0

        double toHost (float value) const { return juce::exactlyEqual (maximum, 1.0) ? (double) value : std::round (value * maximum); }
        float fromHost (double value) const { return (float) (juce::exactlyEqual (maximum, 1.0) ? value : std::round (value) / maximum); }
        double get() const { return toHost (hostValue (*parameter)); }
    };

    static Plugin& self (const clap_plugin_t* p) { return *static_cast<Plugin*> (p->plugin_data); }

    template <typename Extension>
    void findHost (const Extension*& extension, const char* id)
    {
        extension = static_cast<const Extension*> (host->get_extension (host, id));
    }

    // main thread
    bool init();
    bool activate (double rate, uint32_t maxFrames);
    void deactivate();
    void runMainThread();
    const void* getExtension (const char* id) const;
    bool saveState (const clap_ostream_t& stream);
    bool loadState (const clap_istream_t& stream);
    void applyState (const void* data, size_t size);
    void applyProgram();
    void runMessages();
    void sendPrograms();
    bool receive (const void* data, size_t size);
    void sendSnapshot();
    void sendState();
    /** A page shows a state that arrives after the user's change there: it hears of its own value then. One of an older version says
        nothing when it has read a state: with that, for a second. Main thread */
    bool pageMayMissValue() const { return receipts.anyOnTheWay() || (! receipts.areGiven() && std::chrono::steady_clock::now() < echoUntil); }
    /** After a call of the host: what waits for runMainThread must not wait for the next block, audio may be stopped. */
    void requestMainThread()
    {
        if (timerId == CLAP_INVALID_ID && ((pageOpen && anyForPage) || latencyChanged || stateChanged || stateChangedByPage || infoChanged || programWaits())
            && ! callbackPending.exchange (true))
            host->request_callback (host);
    }
    void send (const protocol::Writer& w)
    {
        if (hostWebview != nullptr)
            hostWebview->send (host, w.bytes.data(), (uint32_t) w.bytes.size());
    }

    // audio thread
    clap_process_status process (const clap_process_t& process);

    // audio thread while active, main thread otherwise
    void readEvents (const clap_input_events_t& events, bool withNotes);
    void writeEvents (const clap_output_events_t& events);
    void writeMidi (const clap_output_events_t& events);

    // any thread
    void setFrom (Origin origin, Parameter& p, float value);
    void changed (Parameter& p, float value);
    void audioProcessorParameterChanged (juce::AudioProcessor*, int index, float value) override
    {
        if (juce::isPositiveAndBelow (index, (int) numParameters))
            changed (parameters[(size_t) index], value);
    }
    void audioProcessorParameterChangeGestureBegin (juce::AudioProcessor*, int index) override { gesture (index, true); }
    void audioProcessorParameterChangeGestureEnd (juce::AudioProcessor*, int index) override { gesture (index, false); }
    void gesture (int index, bool begin);

    // main thread
    void pageGesture (clap_id id, bool begin);
    void endPageGestures(); // the editor can close while the user holds a knob
    void audioProcessorChanged (juce::AudioProcessor*, const ChangeDetails& details) override;

    Parameter* find (clap_id id)
    {
        const auto it = indexById.find (id);
        return it != indexById.end() ? &parameters[it->second] : nullptr;
    }

    /** For the main thread: a request, or a program that the plugin changed by itself. */
    bool programWaits() const { return program != nullptr && (program->isRequested() || program->hasMoved()); }

    static float hostValue (const juce::AudioProcessorParameter& p) { return juce::jlimit (0.0f, 1.0f, p.getValue()); }

    clap_plugin_t plugin {};
    const clap_host_t* host;
    const clap_host_params_t* hostParams = nullptr;
    const clap_host_state_t* hostState = nullptr;
    const clap_host_gui_t* hostGui = nullptr;
    const clap_host_webview_t* hostWebview = nullptr;
    const clap_host_latency_t* hostLatency = nullptr;
    const clap_host_timer_support_t* hostTimer = nullptr;

    std::unique_ptr<juce::AudioProcessor> processor;
    std::unique_ptr<PageExtension> extension;
    std::unique_ptr<ProgramParameter> program; // only with JUCE_WEBCLAP_PROGRAMS
    std::unique_ptr<Parameter[]> parameters; // fixed after init: atomics can't move
    size_t numParameters = 0; // with the program, which is the last
    std::unordered_map<clap_id, size_t> indexById;

    // audio thread, sized in activate
    PlayHead playHead;
    juce::MidiBuffer midi, missedMidi; // missed: events of blocks the processor didn't get to see
    juce::AudioBuffer<float> scratch;
    std::vector<float*> channels;
    std::vector<int> inputPorts, outputPorts; // channels of each enabled bus, fixed after init
    double sampleRate = 0.0;

    // between the threads
    Ring<Gesture, 4096> pageGestures;   // main -> audio. A lost end leaves the host with a held knob, and one program can touch all parameters
    PageNotes pageMidi;                 // main -> audio
    std::atomic<bool> anyForHost { false }, anyForPage { false };
    /** What the user did just before a loaded state got to the page arrives here after it: the page has to hear of it. Main thread */
    std::chrono::steady_clock::time_point echoUntil {};
    protocol::ReadReceipts receipts;
    std::atomic<bool> latencyChanged { false }, stateChanged { false }, infoChanged { false }, callbackPending { false };
    std::atomic<bool> stateChangedByPage { false };
    std::atomic<int> dispatchedMessages { 0 };
    std::atomic<bool> pageOpen { false }; // written on the main thread

    // main thread
    std::vector<clap_id> heldByPage;
    clap_id timerId = CLAP_INVALID_ID;
    uint32_t width = 0, height = 0;
    int latency = 0;
    bool active = false;
    juce::uint32 lastPageUpdate = 0;
    bool programChanged = false; // the host has to read all values

    friend struct Extensions;
};

//==============================================================================
struct Extensions
{
    static Plugin& self (const clap_plugin_t* p) { return Plugin::self (p); }

    static void copy (char* destination, size_t size, const juce::String& text) { text.copyToUTF8 (destination, size); }

    static constexpr clap_plugin_params_t params {
        [] (const clap_plugin_t* p) { return (uint32_t) self (p).numParameters; },
        [] (const clap_plugin_t* p, uint32_t index, clap_param_info_t* info)
        {
            auto& s = self (p);
            if (index >= s.numParameters)
                return false;

            const auto& parameter = *s.parameters[index].parameter;
            *info = {};
            info->id = s.parameters[index].id;
            info->flags = parameter.isAutomatable() ? CLAP_PARAM_IS_AUTOMATABLE : 0u;
            if (parameter.isDiscrete() && parameter.getNumSteps() == 2)
                info->flags |= CLAP_PARAM_IS_ENUM;
            info->max_value = s.parameters[index].maximum;
            info->default_value = s.parameters[index].toHost (parameter.getDefaultValue());
            if (&parameter == s.program.get())
                info->flags |= CLAP_PARAM_IS_STEPPED | CLAP_PARAM_IS_ENUM;
            copy (info->name, sizeof (info->name), parameter.getName (CLAP_NAME_SIZE - 1));
            return true;
        },
        [] (const clap_plugin_t* p, clap_id id, double* value)
        {
            const auto* parameter = self (p).find (id);
            if (parameter != nullptr)
                *value = parameter->get();
            return parameter != nullptr;
        },
        [] (const clap_plugin_t* p, clap_id id, double value, char* text, uint32_t size)
        {
            const auto* parameter = self (p).find (id);
            if (parameter == nullptr)
                return false;
            const auto label = parameter->parameter->getLabel().trim(); // some have a space before the unit
            auto shown = parameter->parameter->getText (parameter->fromHost (value), 128).trim();
            if (label.isNotEmpty() && ! shown.endsWith (label)) // some plugins put the unit into both
                shown << " " << label;
            copy (text, size, shown);
            return true;
        },
        [] (const clap_plugin_t* p, clap_id id, const char* text, double* value)
        {
            const auto* parameter = self (p).find (id);
            if (parameter == nullptr)
                return false;
            const auto fromText = parameter->parameter->getValueForText (juce::String::fromUTF8 (text));
            if (isNan (fromText))
                return false;
            *value = parameter->toHost (juce::jlimit (0.0f, 1.0f, fromText));
            return true;
        },
        [] (const clap_plugin_t* p, const clap_input_events_t* in, const clap_output_events_t* out)
        {
            if (in != nullptr)
                self (p).readEvents (*in, false);
            if (out != nullptr)
                self (p).writeEvents (*out);
            self (p).requestMainThread();
        }
    };

    static constexpr clap_plugin_state_t state {
        [] (const clap_plugin_t* p, const clap_ostream_t* stream) { return self (p).saveState (*stream); },
        [] (const clap_plugin_t* p, const clap_istream_t* stream) { return self (p).loadState (*stream); }
    };

    /** The bus of a port: buses that are off have none. */
    static const juce::AudioProcessor::Bus* findBus (juce::AudioProcessor& processor, bool isInput, int port)
    {
        for (int i = 0; i < processor.getBusCount (isInput); ++i)
            if (auto* bus = processor.getBus (isInput, i); bus->getNumberOfChannels() > 0 && port-- == 0)
                return bus;
        return nullptr;
    }

    static constexpr clap_plugin_audio_ports_t audioPorts {
        [] (const clap_plugin_t* p, bool isInput) { return (uint32_t) (isInput ? self (p).inputPorts : self (p).outputPorts).size(); },
        [] (const clap_plugin_t* p, uint32_t index, bool isInput, clap_audio_port_info_t* info)
        {
            const auto& ports = isInput ? self (p).inputPorts : self (p).outputPorts;
            if (index >= ports.size())
                return false;
            const auto numChannels = ports[index];
            const auto* bus = findBus (*self (p).processor, isInput, (int) index);
            *info = {};
            info->id = index * 2 + (isInput ? 0 : 1);
            copy (info->name, sizeof (info->name), bus->getName());
            info->flags = bus->isMain() ? CLAP_AUDIO_PORT_IS_MAIN : 0u;
            info->channel_count = (uint32_t) numChannels;
            info->port_type = numChannels == 1 ? CLAP_PORT_MONO : numChannels == 2 ? CLAP_PORT_STEREO : nullptr;
            info->in_place_pair = CLAP_INVALID_ID;
            return true;
        }
    };

    static bool hasNotes (const clap_plugin_t* p, bool isInput) { return isInput ? self (p).processor->acceptsMidi() : self (p).processor->producesMidi(); }

    static constexpr clap_plugin_note_ports_t notePorts {
        [] (const clap_plugin_t* p, bool isInput) { return hasNotes (p, isInput) ? 1u : 0u; },
        [] (const clap_plugin_t* p, uint32_t index, bool isInput, clap_note_port_info_t* info)
        {
            if (index != 0 || ! hasNotes (p, isInput))
                return false;
            *info = {};
            info->id = isInput ? 0 : 1;
            info->supported_dialects = CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI;
            info->preferred_dialect = CLAP_NOTE_DIALECT_MIDI;
            copy (info->name, sizeof (info->name), "Notes");
            return true;
        }
    };

    static constexpr clap_plugin_latency_t latency { [] (const clap_plugin_t* p) { return (uint32_t) juce::jmax (0, self (p).processor->getLatencySamples()); } };

    static constexpr clap_plugin_tail_t tail {
        [] (const clap_plugin_t* p)
        {
            const auto seconds = self (p).processor->getTailLengthSeconds();
            const auto samples = seconds * self (p).sampleRate;
            return std::isfinite (samples) && samples < (double) INT32_MAX ? (uint32_t) juce::jmax (0.0, samples) : (uint32_t) INT32_MAX;
        }
    };

    static constexpr clap_plugin_timer_support_t timer { [] (const clap_plugin_t* p, clap_id) { self (p).runMainThread(); } };

    static constexpr clap_plugin_webview_t webview {
        [] (const clap_plugin_t*, char* uri, uint32_t capacity)
        {
            const auto* page = getPluginInfo().editorPage;
            const auto length = std::strlen (page) + 1;
            if (uri != nullptr && capacity > 0)
            {
                std::strncpy (uri, page, capacity);
                uri[capacity - 1] = 0;
            }
            return (int32_t) length;
        },
        [] (const clap_plugin_t*, const char*, char*, uint32_t, const clap_ostream_t*) { return false; }, // the host serves the bundle
        [] (const clap_plugin_t* p, const void* data, uint32_t size) { return self (p).receive (data, size); }
    };

    static bool isWebview (const char* api) { return api != nullptr && std::strcmp (api, CLAP_WINDOW_API_WEBVIEW) == 0; }

    static constexpr clap_plugin_gui_t gui {
        [] (const clap_plugin_t*, const char* api, bool isFloating) { return ! isFloating && isWebview (api); },
        [] (const clap_plugin_t*, const char** api, bool* isFloating)
        {
            *api = CLAP_WINDOW_API_WEBVIEW;
            *isFloating = false;
            return true;
        },
        [] (const clap_plugin_t*, const char* api, bool isFloating) { return ! isFloating && isWebview (api); },
        [] (const clap_plugin_t* p)
        {
            self (p).pageOpen = false;
            self (p).receipts.closed();
            self (p).endPageGestures();
        },
        [] (const clap_plugin_t*, double) { return false; },
        [] (const clap_plugin_t* p, uint32_t* width, uint32_t* height)
        {
            *width = self (p).width;
            *height = self (p).height;
            return true;
        },
        [] (const clap_plugin_t*) { return false; },
        [] (const clap_plugin_t*, clap_gui_resize_hints_t*) { return false; },
        [] (const clap_plugin_t* p, uint32_t* width, uint32_t* height)
        {
            *width = self (p).width;
            *height = self (p).height;
            return true;
        },
        [] (const clap_plugin_t* p, uint32_t width, uint32_t height) { return width == self (p).width && height == self (p).height; },
        [] (const clap_plugin_t*, const clap_window_t*) { return true; },
        [] (const clap_plugin_t*, const clap_window_t*) { return false; },
        [] (const clap_plugin_t*, const char*) {},
        [] (const clap_plugin_t*) { return true; },
        [] (const clap_plugin_t*) { return true; }
    };
};

//==============================================================================
Plugin::Plugin (const clap_host_t* h) : host (h)
{
    plugin.desc = getDescriptor();
    plugin.plugin_data = this;
    plugin.init = [] (const clap_plugin_t* p) { return self (p).init(); };
    plugin.destroy = [] (const clap_plugin_t* p) { delete &self (p); };
    plugin.activate = [] (const clap_plugin_t* p, double rate, uint32_t, uint32_t maxFrames) { return self (p).activate (rate, maxFrames); };
    plugin.deactivate = [] (const clap_plugin_t* p) { self (p).deactivate(); };
    plugin.start_processing = [] (const clap_plugin_t*) { return true; };
    plugin.stop_processing = [] (const clap_plugin_t*) {};
    plugin.reset = [] (const clap_plugin_t* p) { self (p).processor->reset(); };
    plugin.process = [] (const clap_plugin_t* p, const clap_process_t* process) { return self (p).process (*process); };
    plugin.get_extension = [] (const clap_plugin_t* p, const char* id) { return self (p).getExtension (id); };
    plugin.on_main_thread = [] (const clap_plugin_t* p)
    {
        self (p).callbackPending = false;
        self (p).runMainThread();
    };
}

bool Plugin::init()
{
    juce::MessageManager::getInstance();

    findHost (hostParams, CLAP_EXT_PARAMS);
    findHost (hostState, CLAP_EXT_STATE);
    findHost (hostGui, CLAP_EXT_GUI);
    findHost (hostWebview, CLAP_EXT_WEBVIEW);
    findHost (hostLatency, CLAP_EXT_LATENCY);
    findHost (hostTimer, CLAP_EXT_TIMER_SUPPORT);

    processor.reset (createPluginFilter());
    if (processor == nullptr)
        return false;

    const auto& all = processor->getParameters();
   #if JUCE_WEBCLAP_PROGRAMS
    if (processor->getNumPrograms() > 1)
        program = std::make_unique<ProgramParameter> (*processor);
   #endif
    numParameters = (size_t) all.size() + (program != nullptr ? 1 : 0);
    parameters = std::make_unique<Parameter[]> (numParameters);
    for (size_t i = 0; i < (size_t) all.size(); ++i)
    {
        parameters[i].parameter = all[(int) i];
        parameters[i].id = juce::webclap::clapIdFor (*all[(int) i]);
        indexById[parameters[i].id] = i;
    }
    if (program != nullptr)
    {
        auto& last = parameters[numParameters - 1];
        last.parameter = program.get();
        last.id = protocol::programId;
        last.maximum = program->numPrograms - 1;
        indexById[last.id] = numParameters - 1;
    }

    if (getPluginInfo().enableAllBuses)
        processor->enableAllBuses();
    for (const auto isInput : { true, false })
        for (int i = 0; i < processor->getBusCount (isInput); ++i)
            if (const auto numChannels = processor->getBus (isInput, i)->getNumberOfChannels(); numChannels > 0)
                (isInput ? inputPorts : outputPorts).push_back (numChannels);

    processor->setPlayHead (&playHead);
    processor->addListener (this);
    extension = createPageExtension();
    width = getPluginInfo().editorWidth;
    height = getPluginInfo().editorHeight + (program != nullptr ? programsHeight : 0);

    if (hostTimer == nullptr || ! hostTimer->register_timer (host, 16, &timerId))
        timerId = CLAP_INVALID_ID; // process asks for on_main_thread instead
    return true;
}

bool Plugin::activate (double rate, uint32_t maxFrames)
{
    const auto numIn = processor->getTotalNumInputChannels(), numOut = processor->getTotalNumOutputChannels();
    sampleRate = rate;
    processor->setRateAndBufferSizeDetails (rate, (int) maxFrames);
    processor->prepareToPlay (rate, (int) maxFrames);

    const auto numChannels = juce::jmax (numIn, numOut);
    scratch.setSize (juce::jmax (1, numChannels), (int) maxFrames);
    channels.assign ((size_t) numChannels, nullptr);
    midi.ensureSize (65536);
    missedMidi.ensureSize (65536);
    missedMidi.clear();

    if (processor->getLatencySamples() != latency && hostLatency != nullptr)
        hostLatency->changed (host);
    latency = processor->getLatencySamples();
    latencyChanged = false;
    active = true;
    return true;
}

void Plugin::deactivate()
{
    active = false;
    processor->releaseResources();
}

clap_process_status Plugin::process (const clap_process_t& process)
{
    const auto numFrames = (int) process.frames_count;
    playHead.set (process.transport, sampleRate);
    midi.clear();
    if (! missedMidi.isEmpty())
        midi.swapWith (missedMidi);

    PageNotes::Message note;
    while (pageMidi.pop (note))
        midi.addEvent (note.data, note.size, 0);
    if (process.in_events != nullptr)
        readEvents (*process.in_events, true);

    // The processor works in place on the outputs, the channels of all buses in a row; inputs without an output of their
    // own go through scratch
    size_t ch = 0;
    for (size_t port = 0; port < outputPorts.size(); ++port)
        for (int i = 0; i < outputPorts[port]; ++i, ++ch)
        {
            const auto* output = port < process.audio_outputs_count ? &process.audio_outputs[port] : nullptr;
            channels[ch] = output != nullptr && (uint32_t) i < output->channel_count ? output->data32[i] : scratch.getWritePointer ((int) ch);
        }
    for (; ch < channels.size(); ++ch)
        channels[ch] = scratch.getWritePointer ((int) ch);

    ch = 0;
    for (size_t port = 0; port < inputPorts.size(); ++port)
        for (int i = 0; i < inputPorts[port]; ++i, ++ch)
        {
            const auto* input = port < process.audio_inputs_count ? &process.audio_inputs[port] : nullptr;
            if (input == nullptr || (uint32_t) i >= input->channel_count)
                std::fill (channels[ch], channels[ch] + numFrames, 0.0f);
            else if (input->data32[i] != channels[ch])
                std::memcpy (channels[ch], input->data32[i], sizeof (float) * (size_t) numFrames);
        }
    for (; ch < channels.size(); ++ch)
        std::fill (channels[ch], channels[ch] + numFrames, 0.0f);

    juce::AudioBuffer<float> buffer (channels.data(), (int) channels.size(), numFrames);
    {
        // Held only while the plugin suspends itself or rebuilds on the main thread: silence, never a wait.
        // The notes reach it in the next block: a lost note off would hang.
        const juce::ScopedTryLock lock (processor->getCallbackLock());
        if (lock.isLocked() && ! processor->isSuspended())
            processor->processBlock (buffer, midi);
        else
        {
            for (const auto event : midi)
                if (missedMidi.data.size() < 32768) // never grows, a paused plugin drops what is too much
                    missedMidi.addEvent (event.data, event.numBytes, 0);
            buffer.clear();
            midi.clear(); // what is left in it goes out below
        }
    }

    if (process.out_events != nullptr)
    {
        writeEvents (*process.out_events); // all at the block's start, so before the notes
        if (processor->producesMidi())
            writeMidi (*process.out_events);
    }

    const auto extensionNeedsIt = extension != nullptr && extension->needsMainThread (*processor); // asked after every block, ports count with it
    if (timerId == CLAP_INVALID_ID && (extensionNeedsIt || pageOpen || anyForPage || latencyChanged || stateChanged || stateChangedByPage || infoChanged || programWaits()
            || juce::webclap::getNumPostedMessages() != dispatchedMessages)
        && ! callbackPending.exchange (true))
        host->request_callback (host);

    return CLAP_PROCESS_CONTINUE;
}

void Plugin::readEvents (const clap_input_events_t& events, bool withNotes)
{
    const auto count = events.size (&events);
    for (uint32_t i = 0; i < count; ++i)
    {
        const auto* header = events.get (&events, i);
        if (header == nullptr || header->space_id != CLAP_CORE_EVENT_SPACE_ID)
            continue;

        const auto time = (int) header->time;
        if (header->type == CLAP_EVENT_PARAM_VALUE)
        {
            const auto& event = *reinterpret_cast<const clap_event_param_value_t*> (header);
            if (auto* parameter = find (event.param_id))
                setFrom (Origin::host, *parameter, parameter->fromHost (event.value));
        }
        else if (withNotes && header->type == CLAP_EVENT_MIDI)
        {
            const auto& event = *reinterpret_cast<const clap_event_midi_t*> (header);
            midi.addEvent (event.data, juce::jlimit (1, 3, juce::MidiMessage::getMessageLengthFromFirstByte (event.data[0])), time);
        }
        else if (withNotes && (header->type == CLAP_EVENT_NOTE_ON || header->type == CLAP_EVENT_NOTE_OFF || header->type == CLAP_EVENT_NOTE_CHOKE))
        {
            const auto& event = *reinterpret_cast<const clap_event_note_t*> (header);
            const auto channel = (uint8_t) juce::jlimit (0, 15, (int) event.channel);
            const auto velocity = (uint8_t) juce::jlimit (0, 127, (int) std::lround (event.velocity * 127.0));
            const auto isOn = header->type == CLAP_EVENT_NOTE_ON;

            if (event.key < 0 && ! isOn)
            {
                const uint8_t allNotesOff[] { (uint8_t) (0xb0 | channel), 123, 0 };
                midi.addEvent (allNotesOff, 3, time);
            }
            else if (event.key >= 0)
            {
                const uint8_t data[] { (uint8_t) ((isOn ? 0x90 : 0x80) | channel), (uint8_t) (event.key & 127), isOn ? (uint8_t) juce::jmax (1, (int) velocity) : velocity };
                midi.addEvent (data, 3, time);
            }
        }
    }
}

void Plugin::writeEvents (const clap_output_events_t& events)
{
    const auto writeValue = [&] (Parameter& p)
    {
        if (! p.tellHost.exchange (false))
            return;
        clap_event_param_value_t event {};
        event.header = { sizeof (event), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0 };
        event.param_id = p.id;
        event.note_id = event.port_index = event.channel = event.key = -1;
        event.value = p.get();
        events.try_push (&events, &event.header);
    };

    // A gesture's value lies between its begin and its end. Those of other parameters wait: their gestures may follow
    Gesture g;
    while (pageGestures.pop (g))
    {
        if (auto* p = g.begin ? nullptr : find (g.id))
            writeValue (*p);
        clap_event_param_gesture_t event {};
        event.header = { sizeof (event), 0, CLAP_CORE_EVENT_SPACE_ID, (uint16_t) (g.begin ? CLAP_EVENT_PARAM_GESTURE_BEGIN : CLAP_EVENT_PARAM_GESTURE_END), 0 };
        event.param_id = g.id;
        events.try_push (&events, &event.header);
    }
    if (anyForHost.exchange (false))
        for (size_t i = 0; i < numParameters; ++i)
            writeValue (parameters[i]);
}

void Plugin::writeMidi (const clap_output_events_t& events)
{
    for (const auto message : midi)
    {
        if (message.numBytes > 3) // no sysex
            continue;
        clap_event_midi_t event {};
        event.header = { sizeof (event), (uint32_t) message.samplePosition, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI, 0 };
        std::copy (message.data, message.data + message.numBytes, event.data);
        events.try_push (&events, &event.header);
    }
}

void Plugin::setFrom (Origin origin, Parameter& p, float value)
{
    if (isNan (value)) // limiting keeps it, and some plugins never return from a block with one
        return;
    const auto v = juce::jlimit (0.0f, 1.0f, value);
    if (program != nullptr && p.parameter != program.get()) // before the value itself is set: applyProgram relies on it
        if (const auto asked = program->requested.load(); asked.program >= 0)
            p.later = { asked.number, v };
    // The host's values exactly, as in JUCE's VST3 wrapper. The page's come back from rounded controls
    const auto current = hostValue (*p.parameter);
    if (origin == Origin::host ? juce::exactlyEqual (current, v) : juce::approximatelyEqual (current, v))
        return;

    const juce::ScopedValueSetter<Origin> scope (currentOrigin, origin);
    p.parameter->setValue (v);
    if (p.parameter == program.get())
        changed (p, v); // the processor, who would say so, doesn't know this parameter
    else
        p.parameter->sendValueChangedMessageToListeners (v);
}

void Plugin::changed (Parameter& p, float)
{
    if (currentOrigin != Origin::host)
    {
        p.tellHost = true;
        anyForHost = true;
    }
    if (currentOrigin != Origin::page)
    {
        p.tellPage = true;
        anyForPage = true;
    }
    else if (pageMayMissValue())
    {
        p.tellPage.sendBack();
        anyForPage = true;
    }
}

void Plugin::gesture (int index, bool begin)
{
    // Only the main thread produces gestures (the page, or the plugin's own message callbacks)
    if (juce::isPositiveAndBelow (index, (int) numParameters) && juce::MessageManager::existsAndIsCurrentThread())
        pageGestures.push ({ parameters[(size_t) index].id, begin });
}

void Plugin::pageGesture (clap_id id, bool begin)
{
    const auto held = std::find (heldByPage.begin(), heldByPage.end(), id);
    if (begin == (held != heldByPage.end()))
        return;
    if (begin)
        heldByPage.push_back (id);
    else
        heldByPage.erase (held);
    pageGestures.push ({ id, begin });
    anyForHost = true; // a flush has to bring it if no audio runs
}

void Plugin::endPageGestures()
{
    pageMidi.releaseAll();

    if (extension != nullptr)
        extension->releaseHeld (*processor);

    if (heldByPage.empty())
        return;
    for (const auto id : std::exchange (heldByPage, {}))
        pageGestures.push ({ id, false });
    anyForHost = true;
    if (hostParams != nullptr)
        hostParams->request_flush (host);
}

void Plugin::audioProcessorChanged (juce::AudioProcessor*, const ChangeDetails& details)
{
    if (details.latencyChanged)
        latencyChanged = true;
    if (details.parameterInfoChanged)
        infoChanged = true;
    if (details.nonParameterStateChanged || details.programChanged)
        (currentOrigin == Origin::page ? stateChangedByPage : stateChanged) = true; // the page knows its own edits
}

/** Main thread: many plugins allocate in setCurrentProgram. What the host set after it asked for the program is set again. */
void Plugin::applyProgram()
{
    if (program == nullptr)
        return;

    auto& parameter = parameters[numParameters - 1];
    if (const auto asked = program->requested.load(); asked.program >= 0)
    {
        const juce::ScopedValueSetter<Origin> scope (currentOrigin, Origin::plugin); // the host and the page don't know the values it sets
        processor->setCurrentProgram (asked.program);
        runMessages(); // some plugins apply it in one

        for (size_t i = 0; i < numParameters - 1; ++i)
        {
            auto& p = parameters[i];
            // The host may set the next value meanwhile. It stores it first, so the last one stored is the last one set
            for (auto later = p.later.load(); later.request == asked.number;)
            {
                if (! juce::exactlyEqual (hostValue (*p.parameter), later.value))
                    p.parameter->setValueNotifyingHost (later.value);
                const auto now = p.later.load();
                if (now.request == later.request && juce::exactlyEqual (now.value, later.value))
                    break;
                later = now;
            }
        }

        program->known = asked.program;
        program->finish (asked);
        parameter.tellPage = true;
        anyForPage = true;
        programChanged = stateChanged = true; // the page gets the whole state: a program can have more than parameters
        echoUntil = std::chrono::steady_clock::now() + std::chrono::seconds (1);
    }

    if (program->hasMoved()) // refused, or changed by the plugin itself (MIDI, its editor)
    {
        program->known = program->getProcessorsProgram();
        parameter.tellHost = parameter.tellPage = true;
        anyForHost = anyForPage = true;
        programChanged = stateChanged = true;
    }
}

void Plugin::sendPrograms()
{
    protocol::Writer w (protocol::programs);
    w.u32 (programsHeight);
    w.u32 ((uint32_t) program->getProgram());
    w.u32 ((uint32_t) program->numPrograms);
    for (int i = 0; i < program->numPrograms; ++i)
    {
        const auto name = program->getProgramName (i).substring (0, 256).toStdString();
        w.u16 ((uint16_t) name.size());
        w.put (name.data(), name.size());
    }
    send (w);
}

void Plugin::runMessages()
{
    dispatchedMessages = juce::webclap::getNumPostedMessages();
    juce::webclap::dispatchPendingMessages();
}

void Plugin::runMainThread()
{
    applyProgram();
    if (std::exchange (programChanged, false) && hostParams != nullptr)
        hostParams->rescan (host, CLAP_PARAM_RESCAN_VALUES); // some plugins tell nobody what a program sets
    runMessages();
    juce::Timer::callPendingTimersSynchronously();
    if (extension != nullptr)
        extension->runMainThread (*processor);

    if (latencyChanged.exchange (false) && processor->getLatencySamples() != latency)
    {
        if (active)
            host->request_restart (host); // activate reports it
        else if (hostLatency != nullptr)
            hostLatency->changed (host);
    }
    if (infoChanged.exchange (false) && hostParams != nullptr)
        hostParams->rescan (host, CLAP_PARAM_RESCAN_VALUES | CLAP_PARAM_RESCAN_TEXT | CLAP_PARAM_RESCAN_INFO);
    if (stateChangedByPage.exchange (false) && hostState != nullptr)
        hostState->mark_dirty (host);
    if (stateChanged.exchange (false))
    {
        if (hostState != nullptr)
            hostState->mark_dirty (host);
        if (pageOpen)
            sendState();
    }
    if (anyForHost && hostParams != nullptr)
        hostParams->request_flush (host);

    if (! pageOpen)
        return;

    if (anyForPage.exchange (false))
    {
        for (size_t i = 0; i < numParameters; ++i)
        {
            uint8_t flags = 0;
            if (! parameters[i].tellPage.take (flags))
                continue;
            protocol::Writer w (protocol::param, flags);
            w.u32 (parameters[i].id);
            w.f64 (parameters[i].get());
            send (w);
        }
    }

    const auto now = juce::Time::getMillisecondCounter();
    if (extension != nullptr && now - lastPageUpdate >= 30)
    {
        lastPageUpdate = now;
        extension->update (*processor, [this] (uint8_t type, const void* payload, size_t size)
        {
            protocol::Writer w (type);
            w.put (payload, size);
            send (w);
        });
    }
}

bool Plugin::saveState (const clap_ostream_t& stream)
{
    applyProgram(); // one the host has just asked for
    juce::MemoryBlock block;
    processor->getStateInformation (block);
    if (program != nullptr)
    {
        const auto number = (uint32_t) program->getProcessorsProgram(); // the one the values are from
        block.append (&number, sizeof (number));
        block.append (programMark, sizeof (programMark));
    }

    const auto* data = static_cast<const char*> (block.getData());
    for (size_t done = 0; done < block.getSize();)
    {
        const auto written = stream.write (&stream, data + done, block.getSize() - done);
        if (written <= 0)
            return false;
        done += (size_t) written;
    }
    requestMainThread();
    return true;
}

/** Takes value="nan" out of a state as JUCE's plugins write them (XML with a header). AudioProcessorValueTreeState then uses
    the default. Returns null if there is none. */
static std::unique_ptr<juce::XmlElement> withoutNan (const void* data, size_t size)
{
    const std::string_view text (static_cast<const char*> (data), size);
    const auto isNanText = [] (const juce::XmlElement& element)
    {
        const auto value = element.getStringAttribute ("value").trim();
        const auto number = value.trimCharactersAtStart ("+-");
        // JUCE reads every spelling as a number. Elsewhere it may be a name, so only what a program writes
        return element.hasTagName ("PARAM") ? number.equalsIgnoreCase ("nan") || number.startsWithIgnoreCase ("nan(")
                                            : number == "nan" || number.startsWith ("nan(");
    };
    const auto isN = [] (char c) { return c == 'n' || c == 'N'; };
    auto mayHaveOne = false;
    for (size_t i = 0; i + 2 < text.size() && ! mayHaveOne; ++i)
        mayHaveOne = isN (text[i]) && (text[i + 1] == 'a' || text[i + 1] == 'A') && isN (text[i + 2]);
    if (! mayHaveOne)
        return nullptr;

    auto xml = juce::AudioProcessor::getXmlFromBinary (data, (int) size);
    auto found = false;
    const std::function<void (juce::XmlElement&)> clean = [&] (juce::XmlElement& element)
    {
        if (isNanText (element))
        {
            element.removeAttribute ("value");
            found = true;
        }
        for (auto* child : element.getChildIterator())
            clean (*child);
    };
    if (xml != nullptr)
        clean (*xml);
    return found ? std::move (xml) : nullptr;
}

/** A NaN from a damaged state would stay in filters and delays, also after a good state. */
void Plugin::applyState (const void* data, size_t size)
{
    juce::MemoryBlock cleaned;
    if (const auto xml = withoutNan (data, size))
    {
        juce::AudioProcessor::copyXmlToBinary (*xml, cleaned);
        data = cleaned.getData();
        size = cleaned.getSize();
    }
    processor->setStateInformation (data, (int) size);

    for (auto* parameter : processor->getParameters()) // from states of another kind
        if (isNan (parameter->getValue()))
            parameter->setValueNotifyingHost (parameter->getDefaultValue());
}

bool Plugin::loadState (const clap_istream_t& stream)
{
    juce::MemoryOutputStream all;
    std::vector<char> chunk (65536);
    for (;;)
    {
        const auto size = stream.read (&stream, chunk.data(), chunk.size());
        if (size < 0)
            return false;
        if (size == 0)
            break;
        all.write (chunk.data(), (size_t) size);
    }

    {
        const juce::ScopedValueSetter<Origin> scope (currentOrigin, Origin::host);
        const auto* data = static_cast<const char*> (all.getData());
        auto size = all.getDataSize();
        if (program != nullptr)
        {
            program->finish (program->requested);
            uint32_t number = 0;
            if (constexpr auto extra = sizeof (number) + sizeof (programMark);
                size >= extra && std::memcmp (data + size - sizeof (programMark), programMark, sizeof (programMark)) == 0)
            {
                size -= extra;
                std::memcpy (&number, data + size, sizeof (number));
                if (number < (uint32_t) program->numPrograms && (int) number != processor->getCurrentProgram())
                    processor->setCurrentProgram ((int) number); // before the state, which has the last word
            }
            runMessages(); // some plugins apply a program in one
        }
        applyState (data, size);
        if (program != nullptr)
        {
            program->known = program->getProcessorsProgram();
            parameters[numParameters - 1].tellPage = true;
            anyForPage = true;
        }
    }
    if (hostParams != nullptr)
        hostParams->rescan (host, CLAP_PARAM_RESCAN_VALUES);
    if (pageOpen)
        sendState();
    echoUntil = std::chrono::steady_clock::now() + std::chrono::seconds (1);
    requestMainThread();
    return true;
}

void Plugin::sendState()
{
    const auto number = receipts.sending();
    for (size_t i = 0; i < numParameters; ++i)
        parameters[i].tellPage.beforeState(); // the plugin may have set some while it loaded
    juce::MemoryBlock block;
    processor->getStateInformation (block);
    protocol::Writer w (protocol::state, 0, number);
    w.put (block.getData(), block.getSize());
    send (w);
}

void Plugin::sendSnapshot()
{
    const auto number = receipts.sending();
    juce::MemoryBlock block;
    processor->getStateInformation (block);

    protocol::Writer w (protocol::snapshot, 0, number);
    w.u32 ((uint32_t) numParameters);
    for (size_t i = 0; i < numParameters; ++i)
    {
        parameters[i].tellPage = false;
        w.u32 (parameters[i].id);
        w.f64 (parameters[i].get());
    }
    w.u32 ((uint32_t) block.getSize());
    w.put (block.getData(), block.getSize());
    send (w);
}

bool Plugin::receive (const void* data, size_t size)
{
    protocol::Reader r (data, size);
    const auto type = r.get<uint8_t>();
    r.get<uint8_t>();
    const auto number = r.get<uint16_t>();
    if (! r.ok)
        return false;

    if (program != nullptr && program->isRequested())
        applyProgram(); // what the page sends now comes after it
    const auto rest = (size_t) (r.end - r.p);
    const juce::ScopedValueSetter<Origin> scope (currentOrigin, Origin::page);

    switch (type)
    {
        case protocol::hello:
            endPageGestures(); // of a page that is gone
            pageOpen = true;
            receipts.opened (r.get<uint32_t>());
            if (extension != nullptr)
                extension->opened();
            sendSnapshot();
            if (program != nullptr)
                sendPrograms();
            if (extension != nullptr)
            {
                lastPageUpdate = juce::Time::getMillisecondCounter() - 30; // the first update is due now, also while no audio runs
                host->request_callback (host);
            }
            return true;

        case protocol::param:
        {
            const auto id = r.get<uint32_t>();
            const auto value = r.get<double>();
            auto* parameter = r.ok ? find (id) : nullptr;
            if (parameter != nullptr)
                setFrom (Origin::page, *parameter, parameter->fromHost (value));
            break;
        }

        case protocol::gesture:
        {
            const auto id = r.get<uint32_t>();
            const auto begin = r.get<uint8_t>() != 0;
            if (r.ok && find (id) != nullptr)
                pageGesture (id, begin);
            break;
        }

        case protocol::state:
            applyState (r.p, (size_t) rest);
            if (hostState != nullptr)
                hostState->mark_dirty (host);
            break;

        case protocol::read:
            receipts.read (number);
            break;

        case protocol::resize:
        {
            const auto w = r.get<uint32_t>(), editorHeight = r.get<uint32_t>();
            const auto h = editorHeight + (program != nullptr ? programsHeight : 0);
            if (r.ok && w > 0 && editorHeight > 0 && (w != width || h != height))
            {
                width = w;
                height = h;
                if (hostGui != nullptr)
                    hostGui->request_resize (host, w, h);
            }
            break;
        }

        case protocol::midi:
            pageMidi.push (r.p, rest);
            break;

        default:
            if (type >= protocol::firstPluginType && extension != nullptr)
            {
                extension->receive (*processor, type, r.p, rest);

                if (std::exchange (extension->pageEditedState, false) && hostState != nullptr)
                    hostState->mark_dirty (host);
            }
            break;
    }

    if (anyForHost && hostParams != nullptr)
        hostParams->request_flush (host);
    requestMainThread();
    return r.ok;
}

const void* Plugin::getExtension (const char* id) const
{
    const auto is = [id] (const char* other) { return std::strcmp (id, other) == 0; };

    if (is (CLAP_EXT_PARAMS))        return &Extensions::params;
    if (is (CLAP_EXT_STATE))         return &Extensions::state;
    if (is (CLAP_EXT_AUDIO_PORTS))   return &Extensions::audioPorts;
    if (is (CLAP_EXT_NOTE_PORTS))    return processor->acceptsMidi() || processor->producesMidi() ? &Extensions::notePorts : nullptr;
    if (is (CLAP_EXT_LATENCY))       return &Extensions::latency;
    if (is (CLAP_EXT_TAIL))          return &Extensions::tail;
    if (is (CLAP_EXT_TIMER_SUPPORT)) return &Extensions::timer;

    if (getPluginInfo().editorPage != nullptr)
    {
        if (is (CLAP_EXT_WEBVIEW))   return &Extensions::webview;
        if (is (CLAP_EXT_GUI))       return &Extensions::gui;
    }
    return nullptr;
}

//==============================================================================
const clap_plugin_descriptor_t* getDescriptor()
{
    static const clap_plugin_descriptor_t descriptor = []
    {
        const auto& info = getPluginInfo();
        return clap_plugin_descriptor_t { CLAP_VERSION, info.id, info.name, info.vendor, info.url, "", "", info.version, info.description, info.features };
    }();
    return &descriptor;
}

const clap_plugin_factory_t factory {
    [] (const clap_plugin_factory_t*) { return 1u; },
    [] (const clap_plugin_factory_t*, uint32_t index) { return index == 0 ? getDescriptor() : nullptr; },
    [] (const clap_plugin_factory_t*, const clap_host_t* host, const char* id) -> const clap_plugin_t*
    {
        return std::strcmp (id, getPluginInfo().id) == 0 ? (new Plugin (host))->get() : nullptr;
    }
};
} // namespace
} // namespace wclap_juce

extern "C" const clap_plugin_entry_t clap_entry {
    CLAP_VERSION,
    [] (const char*) { return true; },
    [] {},
    [] (const char* id) -> const void* { return std::strcmp (id, CLAP_PLUGIN_FACTORY_ID) == 0 ? &wclap_juce::factory : nullptr; }
};
