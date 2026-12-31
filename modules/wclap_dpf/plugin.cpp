// A DISTRHO::Plugin as a WCLAP plugin, see plugin.h. Behaviour follows dpf/distrho/src/DistrhoPluginCLAP.cpp
// (Copyright 2012-2025 Filipe Coelho, ISC licence), which this replaces; the audio bus layout and the time position are
// taken from there.
//
// Threads: the page's parameter changes go through a queue to the audio thread, as in DPF. States are set and read on
// the main thread, also as in DPF: the plugin has to cope with run() at the same time.

#include "DistrhoPluginInfo.h"

// DPF turns DISTRHO_PLUGIN_HAS_UI off in builds without DGL, like this one: the page is a program of its own
#if DISTRHO_PLUGIN_HAS_UI
 #define WCLAP_DPF_HAS_PAGE 1
#else
 #define WCLAP_DPF_HAS_PAGE 0
#endif

#include "src/DistrhoPlugin.cpp"

#include "plugin.h"

#include "../wclap_juce/page_notes.h"
#include "../wclap_juce/protocol.h"

#include <clap/clap.h>
#include <clap/ext/draft/webview.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#if DISTRHO_PLUGIN_WANT_DIRECT_ACCESS
 #error "The editor runs in a web page: DISTRHO_PLUGIN_WANT_DIRECT_ACCESS must be 0"
#endif
#ifndef DISTRHO_PLUGIN_CLAP_ID
 #error "DISTRHO_PLUGIN_CLAP_ID is missing"
#endif

#include "DistrhoPluginUtils.hpp"

START_NAMESPACE_DISTRHO

// What DistrhoUtils.cpp asks the operating system for
const char* getBinaryFilename() { return ""; }
const char* getPluginFormatName() noexcept { return "CLAP"; }
const char* getSpecialDir (SpecialDir) { return "/tmp/"; }
const char* getResourcePath (const char*) noexcept { return "/resources"; }
bool isUsingNativeAudio() noexcept { return false; }
bool supportsAudioInput() { return false; }
bool supportsBufferSizeChanges() { return false; }
bool supportsMIDI() { return false; }
bool isAudioInputEnabled() { return false; }
bool isMIDIEnabled() { return false; }
uint getBufferSize() { return 0; }
bool requestAudioInput() { return false; }
bool requestBufferSizeChange (uint) { return false; }
bool requestMIDI() { return false; }

END_NAMESPACE_DISTRHO

namespace wclap_dpf
{
__attribute__ ((weak)) std::unique_ptr<PageExtension> createPageExtension (DISTRHO_NAMESPACE::Plugin&) { return nullptr; }

namespace
{
using namespace DISTRHO_NAMESPACE;
namespace protocol = juce::webclap::protocol;

const clap_plugin_descriptor_t* getDescriptor();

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

    bool isEmpty() const { return readIndex.load (std::memory_order_acquire) == writeIndex.load (std::memory_order_acquire); }

private:
    std::array<T, capacity> items {};
    std::atomic<size_t> writeIndex { 0 }, readIndex { 0 };
};

void copyText (char* destination, size_t size, const char* text)
{
    std::strncpy (destination, text, size - 1);
    destination[size - 1] = 0;
}

struct Bus
{
    char name[CLAP_NAME_SIZE] {};
    uint32_t numChannels = 1;
    bool hasPair = false, isMain = false;
    uint32_t id = 0;
};

/** Also right with -ffast-math, where the compiler may take std::isnan() for always false. */
static bool isNan (float value)
{
    uint32_t bits = 0;
    std::memcpy (&bits, &value, sizeof (bits));
    return (bits & 0x7fffffffu) > 0x7f800000u;
}

class PluginClap
{
public:
    explicit PluginClap (const clap_host_t* h);

    ~PluginClap()
    {
        if (timerId != CLAP_INVALID_ID)
            hostTimer->unregister_timer (host, timerId);
        extension.reset();
    }

    const clap_plugin_t* get() const { return &plugin; }

private:
    struct PageEvent
    {
        enum Type { begin, value, end } type;
        uint32_t index;
        float newValue;
        uint32_t pageState = 0; // see ReadReceipts
    };

    struct Parameter
    {
        std::atomic<bool> tellHost { false };
        protocol::TellPage tellPage;
        float lastOutput = 0.0f; // audio thread: outputs and triggers
    };

    static PluginClap& self (const clap_plugin_t* p) { return *static_cast<PluginClap*> (p->plugin_data); }

    template <typename Extension>
    void findHost (const Extension*& wanted, const char* id)
    {
        wanted = static_cast<const Extension*> (host->get_extension (host, id));
    }

    // main thread
    bool init();
    void runMainThread();
    const void* getExtension (const char* id) const;
    std::string makeState();
    bool saveState (const clap_ostream_t& stream);
    bool loadState (const clap_istream_t& stream);
    void setState (const std::string& key, const char* value);
    bool receive (const void* data, size_t size);
    void sendSnapshot();
    /** A page shows a state that arrives after the user's change there: it hears of its own value then. One of an older version says
        nothing when it has read a state: with that, for a second. Main thread */
    bool pageMayMissValue() const { return receipts.anyOnTheWay() || (! receipts.areGiven() && std::chrono::steady_clock::now() < echoUntil); }
    void addStates (protocol::Writer&);
    void fillBuses (bool isInput);
    PageExtension::Send sender()
    {
        return [this] (uint8_t type, const void* payload, size_t size)
        {
            protocol::Writer w (type);
            w.put (payload, size);
            send (w);
        };
    }
    void send (const protocol::Writer& w)
    {
        if (hostWebview != nullptr)
            hostWebview->send (host, w.bytes.data(), (uint32_t) w.bytes.size());
    }

    // audio thread
    clap_process_status process (const clap_process_t& process);
    void setTime (const clap_process_t& process);
    void addMidi (const uint8_t* data, uint32_t size, uint32_t time);

    // audio thread while active, main thread otherwise
    void readEvents (const clap_input_events_t& events, bool withNotes);
    void exchangeEvents (const clap_output_events_t* events, uint32_t lastFrame, bool hasRun);
    /** A value far outside its range can be loud enough to do harm. */
    float limited (uint32_t index, float value) const
    {
        const auto& ranges = exporter->getParameterRanges (index);
        return std::clamp (value, ranges.min, ranges.max);
    }
    /** Any thread. Also after a flush: without audio no block would bring the host's values to the page. */
    void requestMainThread()
    {
        if (timerId == CLAP_INVALID_ID && (pageOpen || stateDirty) && ! callbackPending.exchange (true))
            host->request_callback (host);
    }

    // from DPF, in run()
    bool writeMidi (const MidiEvent& event);
    bool requestParameterValue (uint32_t index, float value);

    clap_plugin_t plugin {};
    const clap_host_t* host;
    const clap_host_params_t* hostParams = nullptr;
    const clap_host_state_t* hostState = nullptr;
    const clap_host_gui_t* hostGui = nullptr;
    const clap_host_webview_t* hostWebview = nullptr;
    const clap_host_latency_t* hostLatency = nullptr;
    const clap_host_timer_support_t* hostTimer = nullptr;

    std::unique_ptr<PluginExporter> exporter;
    std::unique_ptr<PageExtension> extension;
    std::unique_ptr<Parameter[]> parameters;
    uint32_t numParameters = 0, resetParameter = UINT32_MAX;
    std::vector<Bus> buses[2]; // [isInput]
    bool usesCv = false;

    // audio thread
    const clap_output_events_t* outEvents = nullptr;
    double sampleRate = 48000.0, framesSinceOutputs = 0.0;
    const float* inputs[DISTRHO_PLUGIN_NUM_INPUTS + 1] {};
    float* outputs[DISTRHO_PLUGIN_NUM_OUTPUTS + 1] {};
#if DISTRHO_PLUGIN_WANT_MIDI_INPUT
    MidiEvent midi[kMaxMidiEvents];
    uint32_t numMidi = 0;
    bool soundOff = false;
#endif
#if DISTRHO_PLUGIN_WANT_TIMEPOS
    TimePosition time;
#endif

    // between the threads
    Ring<PageEvent, 1024> pageEvents; // main -> audio
    juce::webclap::PageNotes pageNotes; // main -> audio
    std::atomic<bool> anyForHost { false }, anyForPage { false }, callbackPending { false }, stateDirty { false };
    protocol::ReadReceipts receipts;
    std::chrono::steady_clock::time_point echoUntil {}; // main thread
    std::atomic<bool> pageOpen { false }; // written on the main thread
    bool hasProcessed = false;            // since the activation, audio thread while active

    // main thread
    /** The editor can close while the user holds a knob. */
    void endPageGestures()
    {
        pageNotes.releaseAll();
        if (heldByPage.empty())
            return;
        for (const auto index : heldByPage)
            pageEvents.push ({ PageEvent::end, index, 0.0f });
        heldByPage.clear();
        if (hostParams != nullptr)
            hostParams->request_flush (host);
    }
    std::vector<uint32_t> heldByPage;
    std::map<std::string, std::string> states; // sorted, as in DPF
    uint32_t currentProgram = 0;
    clap_id timerId = CLAP_INVALID_ID;
    uint32_t width = 0, height = 0;
    uint32_t latency = 0;
    bool active = false;
    std::chrono::steady_clock::time_point lastPageUpdate;

    friend struct Extensions;
};

//==============================================================================
struct Extensions
{
    static PluginClap& self (const clap_plugin_t* p) { return PluginClap::self (p); }

    static constexpr clap_plugin_params_t params {
        [] (const clap_plugin_t* p) { return self (p).numParameters; },
        [] (const clap_plugin_t* p, uint32_t index, clap_param_info_t* info)
        {
            const auto& exporter = *self (p).exporter;
            if (index >= self (p).numParameters)
                return false;

            *info = {};
            info->id = index;
            const auto& ranges = exporter.getParameterRanges (index);
            info->min_value = ranges.min;
            info->max_value = ranges.max;
            info->default_value = ranges.def;

            switch (exporter.getParameterDesignation (index))
            {
                case kParameterDesignationBypass:
                    info->flags = CLAP_PARAM_IS_STEPPED | CLAP_PARAM_IS_BYPASS | CLAP_PARAM_IS_AUTOMATABLE;
                    copyText (info->name, CLAP_NAME_SIZE, "Bypass");
                    copyText (info->module, CLAP_PATH_SIZE, "dpf_bypass");
                    return true;
                case kParameterDesignationReset:
                    info->flags = CLAP_PARAM_IS_STEPPED | CLAP_PARAM_IS_READONLY;
                    copyText (info->name, CLAP_NAME_SIZE, "Reset");
                    copyText (info->module, CLAP_PATH_SIZE, "dpf_reset");
                    return true;
                default:
                    break;
            }

            const auto hints = exporter.getParameterHints (index);
            if ((hints & kParameterIsOutput) != 0)
                info->flags |= CLAP_PARAM_IS_READONLY;
            else if ((hints & kParameterIsAutomatable) != 0)
                info->flags |= CLAP_PARAM_IS_AUTOMATABLE;
            if ((hints & (kParameterIsBoolean | kParameterIsInteger)) != 0)
                info->flags |= CLAP_PARAM_IS_STEPPED;

            copyText (info->name, CLAP_NAME_SIZE, exporter.getParameterName (index));
            std::string module;
            if (const auto group = exporter.getParameterGroupId (index); group != kPortGroupNone)
                module = std::string (exporter.getPortGroupById (group).symbol) + "/";
            copyText (info->module, CLAP_PATH_SIZE, (module + exporter.getParameterSymbol (index).buffer()).c_str());
            return true;
        },
        [] (const clap_plugin_t* p, clap_id id, double* value)
        {
            if (id >= self (p).numParameters)
                return false;
            *value = self (p).exporter->getParameterValue (id);
            return true;
        },
        [] (const clap_plugin_t* p, clap_id id, double value, char* text, uint32_t size)
        {
            if (id >= self (p).numParameters || size == 0)
                return false;
            const auto& exporter = *self (p).exporter;
            const auto& ranges = exporter.getParameterRanges (id);
            const auto& labels = exporter.getParameterEnumValues (id);
            const auto hints = exporter.getParameterHints (id);
            if ((hints & kParameterIsBoolean) != 0)
                value = value > ranges.min + (ranges.max - ranges.min) * 0.5f ? ranges.max : ranges.min;
            else if ((hints & kParameterIsInteger) != 0)
                value = std::round (value);

            for (uint32_t i = 0; i < labels.count; ++i)
                if (d_isEqual ((double) labels.values[i].value, value))
                {
                    copyText (text, size, labels.values[i].label);
                    return true;
                }

            const auto& unit = self (p).exporter->getParameterUnit (id); // as in newer versions of DPF
            const auto* space = unit.isNotEmpty() ? " " : "";
            if ((hints & kParameterIsInteger) != 0)
                std::snprintf (text, size, "%d%s%s", (int) value, space, unit.buffer());
            else
                std::snprintf (text, size, "%f%s%s", value, space, unit.buffer());
            return true;
        },
        [] (const clap_plugin_t* p, clap_id id, const char* text, double* value)
        {
            if (id >= self (p).numParameters)
                return false;
            const auto& labels = self (p).exporter->getParameterEnumValues (id);
            for (uint32_t i = 0; i < labels.count; ++i)
                if (std::strcmp (text, labels.values[i].label) == 0)
                {
                    *value = labels.values[i].value;
                    return true;
                }
            *value = self (p).exporter->isParameterInteger (id) ? std::atoi (text) : std::atof (text);
            return ! isNan ((float) *value);
        },
        [] (const clap_plugin_t* p, const clap_input_events_t* in, const clap_output_events_t* out)
        {
            if (in != nullptr)
                self (p).readEvents (*in, false);
            self (p).exchangeEvents (out, 0, false);
            self (p).requestMainThread();
        }
    };

    static constexpr clap_plugin_state_t state {
        [] (const clap_plugin_t* p, const clap_ostream_t* stream) { return self (p).saveState (*stream); },
        [] (const clap_plugin_t* p, const clap_istream_t* stream) { return self (p).loadState (*stream); }
    };

    static constexpr clap_plugin_audio_ports_t audioPorts {
        [] (const clap_plugin_t* p, bool isInput) { return (uint32_t) self (p).buses[isInput].size(); },
        [] (const clap_plugin_t* p, uint32_t index, bool isInput, clap_audio_port_info_t* info)
        {
            const auto& buses = self (p).buses[isInput];
            if (index >= buses.size())
                return false;
            const auto& bus = buses[index];
            *info = {};
            info->id = bus.id;
            copyText (info->name, CLAP_NAME_SIZE, bus.name);
            info->flags = bus.isMain ? CLAP_AUDIO_PORT_IS_MAIN : 0u;
            info->channel_count = bus.numChannels;
            info->port_type = bus.numChannels == 1 ? CLAP_PORT_MONO : bus.numChannels == 2 ? CLAP_PORT_STEREO : nullptr;
            info->in_place_pair = bus.hasPair ? bus.id : CLAP_INVALID_ID;
            return true;
        }
    };

    static constexpr clap_plugin_note_ports_t notePorts {
        [] (const clap_plugin_t*, bool isInput) { return (uint32_t) (isInput ? DISTRHO_PLUGIN_WANT_MIDI_INPUT : DISTRHO_PLUGIN_WANT_MIDI_OUTPUT); },
        [] (const clap_plugin_t*, uint32_t index, bool isInput, clap_note_port_info_t* info)
        {
            if (index != 0 || ! (isInput ? DISTRHO_PLUGIN_WANT_MIDI_INPUT : DISTRHO_PLUGIN_WANT_MIDI_OUTPUT))
                return false;
            *info = {};
            info->id = isInput ? 0 : 1;
            info->supported_dialects = info->preferred_dialect = CLAP_NOTE_DIALECT_MIDI;
            copyText (info->name, CLAP_NAME_SIZE, isInput ? "Event Input" : "Event Output");
            return true;
        }
    };

#if DISTRHO_PLUGIN_WANT_LATENCY
    static constexpr clap_plugin_latency_t latency { [] (const clap_plugin_t* p) { return self (p).exporter->getLatency(); } };
#endif

    static constexpr clap_plugin_timer_support_t timer { [] (const clap_plugin_t* p, clap_id) { self (p).runMainThread(); } };

#if WCLAP_DPF_HAS_PAGE
    static constexpr clap_plugin_webview_t webview {
        [] (const clap_plugin_t*, char* uri, uint32_t capacity)
        {
            static constexpr char page[] = "/ui/index.html";
            if (uri != nullptr && capacity > 0)
                copyText (uri, capacity, page);
            return (int32_t) sizeof (page);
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
        [] (const clap_plugin_t*) { return (bool) DISTRHO_UI_USER_RESIZABLE; },
        [] (const clap_plugin_t*, clap_gui_resize_hints_t* hints)
        {
            *hints = {};
            hints->can_resize_horizontally = hints->can_resize_vertically = DISTRHO_UI_USER_RESIZABLE;
            return (bool) DISTRHO_UI_USER_RESIZABLE;
        },
        [] (const clap_plugin_t* p, uint32_t* width, uint32_t* height)
        {
            if (! DISTRHO_UI_USER_RESIZABLE)
            {
                *width = self (p).width;
                *height = self (p).height;
            }
            return true;
        },
        [] (const clap_plugin_t* p, uint32_t width, uint32_t height)
        {
            // The page sees its own size
            if (DISTRHO_UI_USER_RESIZABLE)
            {
                self (p).width = width;
                self (p).height = height;
            }
            return width == self (p).width && height == self (p).height;
        },
        [] (const clap_plugin_t*, const clap_window_t*) { return true; },
        [] (const clap_plugin_t*, const clap_window_t*) { return false; },
        [] (const clap_plugin_t*, const char*) {},
        [] (const clap_plugin_t*) { return true; },
        [] (const clap_plugin_t*) { return true; }
    };
#endif
};

//==============================================================================
PluginClap::PluginClap (const clap_host_t* h) : host (h)
{
    plugin.desc = getDescriptor();
    plugin.plugin_data = this;
    plugin.init = [] (const clap_plugin_t* p) { return self (p).init(); };
    plugin.destroy = [] (const clap_plugin_t* p) { delete &self (p); };
    plugin.activate = [] (const clap_plugin_t* p, double rate, uint32_t, uint32_t maxFrames)
    {
        auto& s = self (p);
        s.exporter->setSampleRate (rate, true);
        s.sampleRate = rate;
        s.exporter->setBufferSize (maxFrames, true);
        s.exporter->activate();
#if DISTRHO_PLUGIN_WANT_LATENCY
        if (s.exporter->getLatency() != s.latency && s.hostLatency != nullptr)
            s.hostLatency->changed (s.host);
        s.latency = s.exporter->getLatency();
#endif
        s.hasProcessed = false;
        s.active = true;
        return true;
    };
    plugin.deactivate = [] (const clap_plugin_t* p)
    {
        self (p).active = false;
        self (p).exporter->deactivate();
    };
    plugin.start_processing = [] (const clap_plugin_t*) { return true; };
    plugin.stop_processing = [] (const clap_plugin_t*) {};
    plugin.reset = [] (const clap_plugin_t* p)
    {
        auto& s = self (p);
        if (s.resetParameter != UINT32_MAX)
        {
            s.exporter->setParameterValue (s.resetParameter, 1.0f);
            s.exporter->setParameterValue (s.resetParameter, 0.0f);
        }
#if DISTRHO_PLUGIN_WANT_MIDI_INPUT
        else
        {
            s.soundOff = true; // DPF asks the host for a restart here. All sound off in the next block instead: no gap
        }
#else
        else if (s.hasProcessed) // as in DPF. A host may reset after every activation: that must not go in circles
        {
            s.host->request_restart (s.host);
        }
#endif
    };
    plugin.process = [] (const clap_plugin_t* p, const clap_process_t* process) { return self (p).process (*process); };
    plugin.get_extension = [] (const clap_plugin_t* p, const char* id) { return self (p).getExtension (id); };
    plugin.on_main_thread = [] (const clap_plugin_t* p)
    {
        self (p).callbackPending = false;
        self (p).runMainThread();
    };
}

bool PluginClap::init()
{
    findHost (hostParams, CLAP_EXT_PARAMS);
    findHost (hostState, CLAP_EXT_STATE);
    findHost (hostGui, CLAP_EXT_GUI);
    findHost (hostWebview, CLAP_EXT_WEBVIEW);
    findHost (hostLatency, CLAP_EXT_LATENCY);
    findHost (hostTimer, CLAP_EXT_TIMER_SUPPORT);

    // DPF's plugins read these in their constructors
    d_nextBufferSize = 1024;
    d_nextSampleRate = 44100.0;
    d_nextBundlePath = "";
    d_nextPluginIsDummy = false;
    d_nextCanRequestParameterValueChanges = true;
    exporter = std::make_unique<PluginExporter> (
        this,
#if DISTRHO_PLUGIN_WANT_MIDI_OUTPUT
        [] (void* p, const MidiEvent& event) { return static_cast<PluginClap*> (p)->writeMidi (event); },
#else
        nullptr,
#endif
#if DISTRHO_PLUGIN_WANT_PARAMETER_VALUE_CHANGE_REQUEST
        [] (void* p, uint32_t index, float value) { return static_cast<PluginClap*> (p)->requestParameterValue (index, value); },
#else
        nullptr,
#endif
#if DISTRHO_PLUGIN_WANT_STATE
        [] (void* p, const char*, const char*)
        {
            static_cast<PluginClap*> (p)->stateDirty = true; // the value itself is read on the next save
            return true;
        }
#else
        nullptr
#endif
    );

    numParameters = exporter->getParameterCount();
    parameters = std::make_unique<Parameter[]> (numParameters);
    for (uint32_t i = 0; i < numParameters; ++i)
    {
        parameters[i].lastOutput = exporter->getParameterValue (i);
        if (exporter->getParameterDesignation (i) == kParameterDesignationReset)
            resetParameter = i;
    }

#if DISTRHO_PLUGIN_WANT_STATE
    for (uint32_t i = 0; i < exporter->getStateCount(); ++i)
        states[exporter->getStateKey (i).buffer()] = exporter->getStateDefaultValue (i).buffer();
#endif

    fillBuses (true);
    fillBuses (false);
    for (size_t i = 0; i < std::min (buses[0].size(), buses[1].size()); ++i)
    {
        auto &in = buses[1][i], &out = buses[0][i];
        if (in.id != out.id || in.numChannels != out.numChannels || in.isMain != out.isMain)
            break;
        in.hasPair = out.hasPair = true;
    }

    extension = createPageExtension (*static_cast<DISTRHO_NAMESPACE::Plugin*> (exporter->getInstancePointer()));
#ifdef DISTRHO_UI_DEFAULT_WIDTH
    width = DISTRHO_UI_DEFAULT_WIDTH;
    height = DISTRHO_UI_DEFAULT_HEIGHT;
#else
    width = 640;
    height = 480;
#endif

    if (hostTimer == nullptr || ! hostTimer->register_timer (host, 16, &timerId))
        timerId = CLAP_INVALID_ID; // process asks for on_main_thread instead
    return true;
}

void PluginClap::fillBuses (bool isInput)
{
#if DISTRHO_PLUGIN_NUM_INPUTS + DISTRHO_PLUGIN_NUM_OUTPUTS > 0
    enum { none, audio, sidechain, cv, group } last = none;
    uint32_t lastGroup = kPortGroupNone, nextAudioId = 0, nextSidechainId = 0x20000000;
    auto& list = buses[isInput];

    for (uint32_t i = 0; i < (uint32_t) (isInput ? DISTRHO_PLUGIN_NUM_INPUTS : DISTRHO_PLUGIN_NUM_OUTPUTS); ++i)
    {
        const auto& port = exporter->getAudioPort (isInput, i);
        const auto* mainName = isInput ? "Audio Input" : "Audio Output";
        const auto add = [&] (const char* name, bool isMain, uint32_t id)
        {
            Bus bus;
            copyText (bus.name, CLAP_NAME_SIZE, name);
            bus.isMain = isMain;
            bus.id = id;
            list.push_back (bus);
        };

        if (port.groupId != kPortGroupNone)
        {
            if (last == group && lastGroup == port.groupId)
            {
                ++list.back().numChannels;
                continue;
            }
            last = group;
            lastGroup = port.groupId;
            const auto& portGroup = exporter->getPortGroupById (port.groupId);
            const auto standard = port.groupId == kPortGroupStereo || port.groupId == kPortGroupMono;
            add (standard && list.empty() ? mainName : portGroup.name.isNotEmpty() ? portGroup.name.buffer() : port.name.buffer(),
                 list.empty(), port.groupId + 0x80000000);
        }
        else if ((port.hints & kAudioPortIsCV) != 0)
        {
            last = cv; // as in DPF: not announced
            usesCv = true;
        }
        else if ((port.hints & kAudioPortIsSidechain) != 0)
        {
            if (last == sidechain)
                ++list.back().numChannels;
            else
                add (port.name, false, nextSidechainId++);
            last = sidechain;
        }
        else
        {
            if (last == audio)
                ++list.back().numChannels;
            else
                add (list.empty() ? mainName : port.name.buffer(), list.empty(), nextAudioId++);
            last = audio;
        }
    }
#endif
}

//==============================================================================
void PluginClap::setTime ([[maybe_unused]] const clap_process_t& process)
{
#if DISTRHO_PLUGIN_WANT_TIMEPOS
    auto& bbt = time.bbt;
    time.playing = false;
    time.frame = 0;
    bbt.valid = false;
    bbt.beatsPerMinute = 120.0;
    bbt.ticksPerBeat = 1920.0; // CLAP has none
    bbt.bar = bbt.beat = 1;
    bbt.tick = 0.0;
    bbt.beatsPerBar = bbt.beatType = 4.0f;

    if (const auto* t = process.transport)
    {
        time.playing = (t->flags & CLAP_TRANSPORT_IS_PLAYING) != 0 && (t->flags & CLAP_TRANSPORT_IS_WITHIN_PRE_ROLL) == 0;
        if ((t->flags & CLAP_TRANSPORT_HAS_TEMPO) != 0)
            bbt.beatsPerMinute = t->tempo;

        // DPF's own wrapper takes steady_time, which counts on when the song stops or jumps: in its other formats it is the song's position
        double frame = process.steady_time >= 0 ? (double) process.steady_time : 0.0;
        if ((t->flags & CLAP_TRANSPORT_HAS_SECONDS_TIMELINE) != 0)
            frame = (double) t->song_pos_seconds / (double) CLAP_SECTIME_FACTOR * exporter->getSampleRate();
        else if ((t->flags & CLAP_TRANSPORT_HAS_BEATS_TIMELINE) != 0 && bbt.beatsPerMinute > 0.0)
            frame = (double) t->song_pos_beats / (double) CLAP_BEATTIME_FACTOR * 60.0 / bbt.beatsPerMinute * exporter->getSampleRate();
        time.frame = frame > 0.0 ? (uint64_t) std::llround (std::min (frame, 1e15)) : 0; // unsigned: a count-in is at 0

        constexpr uint32_t both = CLAP_TRANSPORT_HAS_BEATS_TIMELINE | CLAP_TRANSPORT_HAS_TIME_SIGNATURE;
        if ((t->flags & both) == both && t->tsig_num > 0)
        {
            bbt.valid = true;
            bbt.beatsPerBar = t->tsig_num;
            bbt.beatType = t->tsig_denom;
            if (t->song_pos_beats >= 0)
            {
                const auto beats = t->song_pos_beats / CLAP_BEATTIME_FACTOR;
                bbt.bar = (int32_t) (beats / t->tsig_num) + 1;
                bbt.beat = (int32_t) (beats % t->tsig_num) + 1;
                bbt.tick = (double) (t->song_pos_beats % CLAP_BEATTIME_FACTOR) / (double) CLAP_BEATTIME_FACTOR * bbt.ticksPerBeat;
            }
        }
    }
    bbt.barStartTick = bbt.ticksPerBeat * bbt.beatsPerBar * (bbt.bar - 1);
    exporter->setTimePosition (time);
#endif
}

clap_process_status PluginClap::process (const clap_process_t& process)
{
    hasProcessed = true;
#if DISTRHO_PLUGIN_WANT_MIDI_INPUT
    numMidi = 0;
    // Not for a plugin that keeps no notes and would take these controllers for the user's: it defines WCLAP_DPF_NO_SOUND_OFF
#ifdef WCLAP_DPF_NO_SOUND_OFF
    soundOff = false;
#endif
    if (soundOff)
        for (uint8_t channel = 0; channel < 16; ++channel)
        {
            for (const uint8_t controller : { 120, 123 }) // some plugins know only one of them
            {
                const uint8_t data[] { (uint8_t) (0xb0 | channel), controller, 0 };
                addMidi (data, 3, 0);
            }
        }
    soundOff = false;
    for (juce::webclap::PageNotes::Message note; pageNotes.pop (note);)
        addMidi (note.data, 3, 0);
#endif
    setTime (process);
    if (process.in_events != nullptr)
        readEvents (*process.in_events, true);

    const auto frames = process.frames_count;
    if (frames > 0)
    {
        uint32_t numIn = 0, numOut = 0;
        for (uint32_t i = 0; i < process.audio_inputs_count; ++i)
            for (uint32_t ch = 0; ch < process.audio_inputs[i].channel_count && numIn < DISTRHO_PLUGIN_NUM_INPUTS; ++ch)
                inputs[numIn++] = process.audio_inputs[i].data32[ch];
        for (uint32_t i = 0; i < process.audio_outputs_count; ++i)
            for (uint32_t ch = 0; ch < process.audio_outputs[i].channel_count && numOut < DISTRHO_PLUGIN_NUM_OUTPUTS; ++ch)
                outputs[numOut++] = process.audio_outputs[i].data32[ch];
        if (! usesCv && (numIn != DISTRHO_PLUGIN_NUM_INPUTS || numOut != DISTRHO_PLUGIN_NUM_OUTPUTS))
            return CLAP_PROCESS_ERROR;
        while (numIn < DISTRHO_PLUGIN_NUM_INPUTS)
            inputs[numIn++] = nullptr;
        while (numOut < DISTRHO_PLUGIN_NUM_OUTPUTS)
            outputs[numOut++] = nullptr;

        outEvents = process.out_events;
#if DISTRHO_PLUGIN_WANT_MIDI_INPUT
        exporter->run (inputs, outputs, frames, midi, numMidi);
#else
        exporter->run (inputs, outputs, frames);
#endif
        outEvents = nullptr;
    }
    exchangeEvents (process.out_events, frames > 0 ? frames - 1 : 0, frames > 0);

    requestMainThread();
    return CLAP_PROCESS_CONTINUE;
}

void PluginClap::addMidi ([[maybe_unused]] const uint8_t* data, [[maybe_unused]] uint32_t size, [[maybe_unused]] uint32_t frame)
{
#if DISTRHO_PLUGIN_WANT_MIDI_INPUT
    if (numMidi == kMaxMidiEvents)
        return;
    auto& event = midi[numMidi++];
    event.frame = frame;
    event.size = size;
    std::memcpy (event.data, data, size);
#endif
}

void PluginClap::readEvents (const clap_input_events_t& events, bool withNotes)
{
    const auto count = events.size (&events);
    for (uint32_t i = 0; i < count; ++i)
    {
        const auto* header = events.get (&events, i);
        if (header == nullptr || header->space_id != CLAP_CORE_EVENT_SPACE_ID)
            continue;

        if (header->type == CLAP_EVENT_PARAM_VALUE)
        {
            const auto& event = *reinterpret_cast<const clap_event_param_value_t*> (header);
            if (event.param_id >= numParameters || exporter->isParameterOutput (event.param_id))
                continue;
            if (isNan ((float) event.value))
                continue;
            exporter->setParameterValue (event.param_id, limited (event.param_id, (float) event.value));
            parameters[event.param_id].tellPage = true;
            anyForPage = true;
        }
        else if (withNotes && header->type == CLAP_EVENT_MIDI)
        {
            addMidi (reinterpret_cast<const clap_event_midi_t*> (header)->data, 3, header->time);
        }
        else if (withNotes && (header->type == CLAP_EVENT_NOTE_ON || header->type == CLAP_EVENT_NOTE_OFF))
        {
            // Hosts send these although only MIDI is announced
            const auto& event = *reinterpret_cast<const clap_event_note_t*> (header);
            const auto isOn = header->type == CLAP_EVENT_NOTE_ON;
            const uint8_t data[] { (uint8_t) ((isOn ? 0x90 : 0x80) | (event.channel & 0x0f)),
                                   (uint8_t) std::clamp ((int) event.key, 0, 127),
                                   (uint8_t) std::clamp ((int) (event.velocity * 127 + 0.5), 0, 127) };
            addMidi (data, 3, header->time);
        }
    }
}

void PluginClap::exchangeEvents (const clap_output_events_t* events, uint32_t lastFrame, bool hasRun)
{
    const auto push = [&] (const clap_event_header_t& header)
    {
        if (events != nullptr)
            events->try_push (events, &header);
    };
    const auto pushValue = [&] (uint32_t index, double value)
    {
        clap_event_param_value_t event {};
        event.header = { sizeof (event), lastFrame, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, CLAP_EVENT_IS_LIVE };
        event.param_id = index;
        event.note_id = event.port_index = event.channel = event.key = -1;
        event.value = value;
        push (event.header);
    };

    for (PageEvent e; pageEvents.pop (e);)
    {
        if (e.type == PageEvent::value)
        {
            exporter->setParameterValue (e.index, e.newValue);
            pushValue (e.index, e.newValue);
            if (receipts.hasSentMore (e.pageState))
            {
                parameters[e.index].tellPage.sendBack();
                anyForPage = true;
            }
            continue;
        }
        clap_event_param_gesture_t event {};
        event.header = { sizeof (event), lastFrame, CLAP_CORE_EVENT_SPACE_ID,
                         (uint16_t) (e.type == PageEvent::begin ? CLAP_EVENT_PARAM_GESTURE_BEGIN : CLAP_EVENT_PARAM_GESTURE_END), CLAP_EVENT_IS_LIVE };
        event.param_id = e.index;
        push (event.header);
    }

    // Values the plugin reports, such as meters, can change with every block: the page of a slow computer would fall behind with
    // thousands of them. 30 times a second is enough
    framesSinceOutputs += hasRun ? lastFrame + 1 : 0;
    const auto outputsAreDue = ! hasRun || framesSinceOutputs >= sampleRate / 30;
    if (outputsAreDue)
        framesSinceOutputs = 0;

    const auto anyRequested = anyForHost.exchange (false);
    for (uint32_t i = 0; i < numParameters; ++i)
    {
        auto& p = parameters[i];
        if (anyRequested && p.tellHost.exchange (false))
            pushValue (i, exporter->getParameterValue (i));
        if (! exporter->isParameterOutputOrTrigger (i))
            continue;
        const auto value = exporter->getParameterValue (i);
        if ((exporter->getParameterHints (i) & kParameterIsTrigger) == kParameterIsTrigger)
        {
            // Goes back by itself once the plugin has seen it, as in DPF's VST2 and VST3
            const auto def = exporter->getParameterRanges (i).def;
            if (! hasRun || d_isEqual (value, def))
                continue;
            exporter->setParameterValue (i, def);
            p.tellPage = true;
            anyForPage = true;
            pushValue (i, def);
            continue;
        }
        if (! outputsAreDue || d_isEqual (value, p.lastOutput))
            continue;
        p.lastOutput = value;
        p.tellPage = true;
        anyForPage = true;
        pushValue (i, value);
    }
}

bool PluginClap::writeMidi (const MidiEvent& event)
{
    if (outEvents == nullptr)
        return false;
    if (event.size > 3) // as in DPF
        return true;
    clap_event_midi_t out {};
    out.header = { sizeof (out), event.frame, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI, CLAP_EVENT_IS_LIVE };
    std::memcpy (out.data, event.data, event.size);
    return outEvents->try_push (outEvents, &out.header);
}

bool PluginClap::requestParameterValue (uint32_t index, float value)
{
    if (index >= numParameters)
        return false;
    exporter->setParameterValue (index, value);
    parameters[index].tellHost = parameters[index].tellPage = true;
    anyForHost = anyForPage = true;
    return true;
}

//==============================================================================
void PluginClap::runMainThread()
{
#if DISTRHO_PLUGIN_WANT_LATENCY
    if (exporter->getLatency() != latency)
    {
        if (active)
        {
            host->request_restart (host); // activate reports it
        }
        else
        {
            latency = exporter->getLatency();
            if (hostLatency != nullptr)
                hostLatency->changed (host);
        }
    }
#endif
    if (stateDirty.exchange (false) && hostState != nullptr)
        hostState->mark_dirty (host);
    if (! pageOpen)
        return;

    if (anyForPage.exchange (false))
        for (uint32_t i = 0; i < numParameters; ++i)
            if (uint8_t flags = 0; parameters[i].tellPage.take (flags))
            {
                protocol::Writer w (protocol::param, flags);
                w.u32 (i);
                w.f64 (exporter->getParameterValue (i));
                send (w);
            }

    const auto now = std::chrono::steady_clock::now();
    if (extension != nullptr && now - lastPageUpdate >= std::chrono::milliseconds (30))
    {
        lastPageUpdate = now;
        extension->update (sender());
    }
}

std::string PluginClap::makeState()
{
    std::string out;
    const auto add = [&out] (std::string_view text) { out.append (text).push_back (0); };

#if DISTRHO_PLUGIN_WANT_PROGRAMS
    add ("__dpf_program__");
    add (std::to_string (currentProgram));
#endif
#if DISTRHO_PLUGIN_WANT_STATE
    if (! states.empty())
    {
        add ("__dpf_state_begin__");
        for (auto& [key, value] : states)
        {
#if DISTRHO_PLUGIN_WANT_FULL_STATE
            value = exporter->getStateValue (key.c_str()).buffer();
#endif
            add (key);
            add (value);
        }
        add ("__dpf_state_end__");
    }
#endif
    if (numParameters > 0)
    {
        add ("__dpf_parameters_begin__");
        for (uint32_t i = 0; i < numParameters; ++i)
        {
            if (exporter->isParameterOutputOrTrigger (i))
                continue;
            const auto value = exporter->getParameterValue (i);
            add (exporter->getParameterSymbol (i).buffer());
            add ((exporter->getParameterHints (i) & kParameterIsInteger) != 0 ? String ((int) std::round (value)).buffer()
                                                                             : String (value).buffer());
        }
        add ("__dpf_parameters_end__");
    }
    out += "\xfe";
    out.push_back (0);
    return out;
}

bool PluginClap::saveState (const clap_ostream_t& stream)
{
    const auto all = makeState();
    for (size_t done = 0; done < all.size();)
    {
        const auto written = stream.write (&stream, all.data() + done, all.size() - done);
        if (written <= 0)
            return false;
        done += (size_t) written;
    }
    return true;
}

void PluginClap::setState ([[maybe_unused]] const std::string& key, [[maybe_unused]] const char* value)
{
#if DISTRHO_PLUGIN_WANT_STATE
    if (exporter->wantStateKey (key.c_str()))
        states[key] = value;
    exporter->setState (key.c_str(), value);
#endif
}

bool PluginClap::loadState (const clap_istream_t& stream)
{
    std::string all;
    std::vector<char> chunk (65536);
    for (;;)
    {
        const auto size = stream.read (&stream, chunk.data(), chunk.size());
        if (size < 0)
            return false;
        if (size == 0)
            break;
        all.append (chunk.data(), (size_t) size);
    }

    const auto end = all.find ('\xfe');
    if (end == std::string::npos)
        return false;
    all.resize (end);

    enum { nothing, inStates, inParameters } section = nothing;
    const char* p = all.c_str();
    const auto next = [&] { const auto* text = p; p += std::strlen (p) + 1; return text; };
    const auto done = [&] { return p >= all.c_str() + all.size(); };
    while (! done())
    {
        const std::string key = next();
        if (key == "__dpf_state_begin__")
            section = inStates;
        else if (key == "__dpf_parameters_begin__")
            section = inParameters;
        else if (key == "__dpf_state_end__" || key == "__dpf_parameters_end__")
            section = nothing;
        else if (done())
            break; // damaged: DPF keeps what it has read, too, so the host and the page have to hear of it
        else if (const auto* value = next(); key == "__dpf_program__")
        {
#if DISTRHO_PLUGIN_WANT_PROGRAMS
            currentProgram = (uint32_t) std::max (0, std::atoi (value));
            exporter->loadProgram (currentProgram);
#endif
        }
        else if (section == inStates)
        {
            if (states.count (key) != 0)
                setState (key, value);
        }
        else if (section == inParameters)
        {
            for (uint32_t i = 0; i < numParameters; ++i)
                if (! exporter->isParameterOutputOrTrigger (i) && exporter->getParameterSymbol (i) == key.c_str())
                {
                    // A value far outside its range can be loud enough to do harm
                    const auto number = (float) std::atof (value);
                    exporter->setParameterValue (i, isNan (number) ? exporter->getParameterRanges (i).def : limited (i, number));
                }
        }
    }

    if (hostParams != nullptr)
        hostParams->rescan (host, CLAP_PARAM_RESCAN_VALUES | CLAP_PARAM_RESCAN_TEXT);
    if (pageOpen)
    {
        echoUntil = std::chrono::steady_clock::now() + std::chrono::seconds (1);
        sendSnapshot();
        if (extension != nullptr)
            extension->stateLoaded (sender());
    }
    return true;
}

/** key 0 value 0 ... */
void PluginClap::addStates ([[maybe_unused]] protocol::Writer& w)
{
#if DISTRHO_PLUGIN_WANT_STATE
    for (uint32_t i = 0; i < exporter->getStateCount(); ++i)
    {
        if ((exporter->getStateHints (i) & kStateIsOnlyForDSP) != 0)
            continue;
        const std::string key = exporter->getStateKey (i).buffer();
#if DISTRHO_PLUGIN_WANT_FULL_STATE
        states[key] = exporter->getStateValue (key.c_str()).buffer();
#endif
        const auto& value = states[key];
        w.put (key.c_str(), key.size() + 1);
        w.put (value.c_str(), value.size() + 1);
    }
#endif
}

void PluginClap::sendSnapshot()
{
    receipts.sending();
    protocol::Writer all (protocol::state), w (protocol::snapshot);
    addStates (all);

    w.u32 (numParameters);
    for (uint32_t i = 0; i < numParameters; ++i)
    {
        parameters[i].tellPage = false;
        w.u32 (i);
        w.f64 (exporter->getParameterValue (i));
    }
    w.u32 ((uint32_t) all.bytes.size() - 4);
    w.put (all.bytes.data() + 4, all.bytes.size() - 4);
    send (w);
}

bool PluginClap::receive (const void* data, size_t size)
{
    protocol::Reader r (data, size);
    const auto type = r.get<uint8_t>();
    r.get<uint8_t>();
    r.get<uint16_t>();
    if (! r.ok)
        return false;
    const auto rest = (size_t) (r.end - r.p);

    switch (type)
    {
        case protocol::hello:
            endPageGestures(); // of a page that is gone
            pageOpen = true;
            receipts.opened (r.get<uint32_t>());
            sendSnapshot();
            if (extension != nullptr)
                extension->opened (sender());
            return true;

        case protocol::param:
        case protocol::gesture:
        {
            const auto index = r.get<uint32_t>();
            PageEvent event { PageEvent::value, index, 0.0f };
            if (type == protocol::param)
                event.newValue = (float) r.get<double>();
            else
                event.type = r.get<uint8_t>() != 0 ? PageEvent::begin : PageEvent::end;
            if (r.ok && index < numParameters && ! isNan (event.newValue))
            {
                if (event.type == PageEvent::value)
                    event.newValue = limited (index, event.newValue);
                const auto held = std::find (heldByPage.begin(), heldByPage.end(), index);
                if (event.type == PageEvent::begin && held == heldByPage.end())
                    heldByPage.push_back (index);
                else if (event.type == PageEvent::end && held != heldByPage.end())
                    heldByPage.erase (held);
                event.pageState = receipts.stateOfPage (pageMayMissValue());
                pageEvents.push (event);
            }
            if (hostParams != nullptr)
                hostParams->request_flush (host);
            break;
        }

        case protocol::state:
        {
            const std::string text (reinterpret_cast<const char*> (r.p), rest);
            const auto end = text.find ('\0');
            if (end == std::string::npos)
                return false;
            setState (text.substr (0, end), text.c_str() + end + 1);
            if (hostState != nullptr)
                hostState->mark_dirty (host);
            break;
        }

        case protocol::read:
            receipts.read();
            break;

        case protocol::resize:
        {
            const auto w = r.get<uint32_t>(), h = r.get<uint32_t>();
            if (r.ok && w > 0 && h > 0 && (w != width || h != height))
            {
                width = w;
                height = h;
                if (hostGui != nullptr)
                    hostGui->request_resize (host, w, h);
            }
            break;
        }

        case protocol::midi:
            if (rest == 3)
                pageNotes.push (r.p, 3);
            break;

        default:
            if (type >= protocol::firstPluginType && extension != nullptr)
            {
                extension->receive (type, r.p, rest, sender());
                if (anyForHost && hostParams != nullptr)
                    hostParams->request_flush (host);
            }
            break;
    }
    requestMainThread(); // for mark_dirty, with a host that has neither timers nor audio running
    return r.ok;
}

const void* PluginClap::getExtension (const char* id) const
{
    const auto is = [id] (const char* other) { return std::strcmp (id, other) == 0; };

    if (is (CLAP_EXT_PARAMS))        return &Extensions::params;
    if (is (CLAP_EXT_STATE))         return &Extensions::state;
    if (is (CLAP_EXT_AUDIO_PORTS))   return &Extensions::audioPorts;
    if (is (CLAP_EXT_NOTE_PORTS))    return DISTRHO_PLUGIN_WANT_MIDI_INPUT || DISTRHO_PLUGIN_WANT_MIDI_OUTPUT ? &Extensions::notePorts : nullptr;
    if (is (CLAP_EXT_TIMER_SUPPORT)) return &Extensions::timer;
#if DISTRHO_PLUGIN_WANT_LATENCY
    if (is (CLAP_EXT_LATENCY))       return &Extensions::latency;
#endif
#if WCLAP_DPF_HAS_PAGE
    if (is (CLAP_EXT_WEBVIEW))       return &Extensions::webview;
    if (is (CLAP_EXT_GUI))           return &Extensions::gui;
#endif
    return nullptr;
}

//==============================================================================
const clap_plugin_descriptor_t* getDescriptor()
{
    static const char* const features[] = {
#ifdef DISTRHO_PLUGIN_CLAP_FEATURES
        DISTRHO_PLUGIN_CLAP_FEATURES,
#elif DISTRHO_PLUGIN_IS_SYNTH
        "instrument",
#else
        "audio-effect",
#endif
        nullptr
    };
#ifndef WCLAP_DPF_VERSION
 #define WCLAP_DPF_VERSION ""
#endif
#ifndef WCLAP_DPF_DESCRIPTION
 #define WCLAP_DPF_DESCRIPTION ""
#endif
#ifndef DISTRHO_PLUGIN_BRAND
 #define DISTRHO_PLUGIN_BRAND ""
#endif
#ifndef DISTRHO_PLUGIN_URI
 #define DISTRHO_PLUGIN_URI ""
#endif
    // Constants instead of DPF's dummy instance: a plugin's constructor can be slow and is only needed for an instance
    static const clap_plugin_descriptor_t descriptor { CLAP_VERSION, DISTRHO_PLUGIN_CLAP_ID, DISTRHO_PLUGIN_NAME, DISTRHO_PLUGIN_BRAND, DISTRHO_PLUGIN_URI,
                                                       "", "", WCLAP_DPF_VERSION, WCLAP_DPF_DESCRIPTION, features };
    return &descriptor;
}

const clap_plugin_factory_t factory {
    [] (const clap_plugin_factory_t*) { return 1u; },
    [] (const clap_plugin_factory_t*, uint32_t index) { return index == 0 ? getDescriptor() : nullptr; },
    [] (const clap_plugin_factory_t*, const clap_host_t* host, const char* id) -> const clap_plugin_t*
    {
        return std::strcmp (id, DISTRHO_PLUGIN_CLAP_ID) == 0 ? (new PluginClap (host))->get() : nullptr;
    }
};
} // namespace
} // namespace wclap_dpf

extern "C" const clap_plugin_entry_t clap_entry {
    CLAP_VERSION,
    [] (const char*) { return true; },
    [] {},
    [] (const char* id) -> const void* { return std::strcmp (id, CLAP_PLUGIN_FACTORY_ID) == 0 ? &wclap_dpf::factory : nullptr; }
};
