/*
    A plugin made with Steinberg's SDK as a CLAP for the web, see docs/vst3.md. This half has the component and a controller for
    the parameters' names and texts. The page has another controller with the editor (editor.cpp).

    A parameter's id is the plugin's own. Continuous ones have 0..1, those with steps 0..stepCount. The state is a preset file as
    the SDK's PresetFile writes it: the component's and the controller's state.
*/

#include "common.h"
#include "../wclap_juce/page_queue.h"

#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstmidicontrollers.h"
#include "pluginterfaces/vst/ivstnoteexpression.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include "pluginterfaces/vst/ivstunits.h"

#include <clap/clap.h>
#include <clap/ext/draft/webview.h>

#include <array>
#include <atomic>
#include <memory>

#ifndef WCLAP_VST3_DESCRIPTION
 #define WCLAP_VST3_DESCRIPTION ""
#endif
#ifndef WCLAP_VST3_FEATURES
 #define WCLAP_VST3_FEATURES ""
#endif

namespace wclap_vst3
{
namespace
{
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

void copyText (char* destination, size_t size, const std::string& text)
{
    std::strncpy (destination, text.c_str(), size - 1);
    destination[size - 1] = 0;
}

struct Param
{
    ParameterInfo info {};
    std::string module;
    std::atomic<double> value { 0.0 }; // 0..1
    protocol::TellPage tellPage;
    std::atomic<bool> tellController { false };

    double toClap (double normalized) const { return info.stepCount > 0 ? std::min ((double) info.stepCount, std::floor (normalized * (info.stepCount + 1))) : normalized; }
    double fromClap (double plain) const { return std::clamp (info.stepCount > 0 ? std::round (plain) / info.stepCount : plain, 0.0, 1.0); }
};

//==============================================================================
/** Allocated once: the plugin gets and fills them on the audio thread. */
class ParameterChanges final : public U::ImplementsNonDestroyable<U::Directly<IParameterChanges>>
{
public:
    struct Queue final : public U::ImplementsNonDestroyable<U::Directly<IParamValueQueue>>
    {
        struct Point
        {
            int32 offset;
            ParamValue value;
        };

        ParamID PLUGIN_API getParameterId() override { return id; }
        int32 PLUGIN_API getPointCount() override { return count; }
        tresult PLUGIN_API getPoint (int32 i, int32& offset, ParamValue& value) override
        {
            if (i < 0 || i >= count)
                return kResultFalse;
            offset = points[(size_t) i].offset;
            value = points[(size_t) i].value;
            return kResultTrue;
        }
        tresult PLUGIN_API addPoint (int32 offset, ParamValue value, int32& i) override
        {
            for (i = count; i > 0 && points[(size_t) i - 1].offset >= offset; --i) {}
            const auto replaces = i < count && points[(size_t) i].offset == offset;
            if (! replaces && count == (int32) points.size())
            {
                if (i < count)
                    return kResultFalse;
                --i; // full: the last one counts
            }
            else if (! replaces)
            {
                std::copy_backward (points.begin() + i, points.begin() + count, points.begin() + count + 1);
                ++count;
            }
            points[(size_t) i] = { offset, value };
            return kResultTrue;
        }

        ParamID id = 0;
        int param = 0;
        int32 count = 0;
        std::array<Point, 64> points {};
    };

    /** find returns a parameter's index, or -1. */
    void prepare (size_t numParameters, std::function<int (ParamID)> find)
    {
        queues = std::make_unique<Queue[]> (numParameters);
        slots.assign (numParameters, -1);
        indexOf = std::move (find);
    }
    void clear()
    {
        for (int32 i = 0; i < used; ++i)
            slots[(size_t) queues[(size_t) i].param] = -1;
        used = 0;
    }

    int32 PLUGIN_API getParameterCount() override { return used; }
    IParamValueQueue* PLUGIN_API getParameterData (int32 i) override { return i >= 0 && i < used ? &queues[(size_t) i] : nullptr; }
    IParamValueQueue* PLUGIN_API addParameterData (const ParamID& id, int32& i) override
    {
        const auto param = indexOf (id);
        if (param < 0)
            return nullptr;
        auto& slot = slots[(size_t) param];
        if (slot < 0)
        {
            slot = used++;
            auto& queue = queues[(size_t) slot];
            queue.id = id;
            queue.param = param;
            queue.count = 0;
        }
        i = slot;
        return &queues[(size_t) slot];
    }
    void add (ParamID id, int32 offset, double value)
    {
        int32 i = 0;
        if (auto* queue = addParameterData (id, i))
            queue->addPoint (offset, value, i);
    }

    std::unique_ptr<Queue[]> queues;
    int32 used = 0;

private:
    std::vector<int32> slots;
    std::function<int (ParamID)> indexOf;
};

class EventList final : public U::ImplementsNonDestroyable<U::Directly<IEventList>>
{
public:
    int32 PLUGIN_API getEventCount() override { return count; }
    tresult PLUGIN_API getEvent (int32 i, Event& e) override
    {
        if (i < 0 || i >= count)
            return kResultFalse;
        e = events[(size_t) i];
        return kResultTrue;
    }
    tresult PLUGIN_API addEvent (Event& e) override
    {
        if (count == (int32) events.size())
            return kResultFalse;
        events[(size_t) count++] = e;
        return kResultTrue;
    }

    std::vector<Event> events = std::vector<Event> (2048);
    int32 count = 0;
};

//==============================================================================
struct Class
{
    PClassInfo2 info;
    std::string id, url;
    bool hasEditor = true;
    std::vector<std::string> featureTexts;
    std::vector<const char*> features;
    clap_plugin_descriptor_t descriptor {};
};

IPtr<IPluginFactory> pluginFactory;
std::vector<std::unique_ptr<Class>> classes;

/** Preset files, as public.sdk/source/vst/vstpresetfile.cpp writes them. */
namespace preset
{
constexpr size_t headerSize = 48;

std::string classText (const TUID id)
{
    static constexpr char digits[] = "0123456789ABCDEF";
    std::string text;
    for (int i = 0; i < 16; ++i)
    {
        text += digits[(uint8_t) id[i] >> 4];
        text += digits[(uint8_t) id[i] & 15];
    }
    return text;
}

Bytes write (const TUID classId, const Bytes& component, const Bytes& controller)
{
    Bytes all;
    const auto put = [&all] (const void* data, size_t size) { all.insert (all.end(), static_cast<const uint8_t*> (data), static_cast<const uint8_t*> (data) + size); };
    const auto put32 = [&put] (int32 v) { put (&v, 4); };
    const auto put64 = [&put] (int64 v) { put (&v, 8); };
    const auto componentAt = (int64) headerSize, controllerAt = componentAt + (int64) component.size(), listAt = controllerAt + (int64) controller.size();
    put ("VST3", 4);
    put32 (1);
    put (classText (classId).data(), 32);
    put64 (listAt);
    put (component.data(), component.size());
    put (controller.data(), controller.size());
    put ("List", 4);
    put32 (controller.empty() ? 1 : 2);
    put ("Comp", 4);
    put64 (componentAt);
    put64 ((int64) component.size());
    if (! controller.empty())
    {
        put ("Cont", 4);
        put64 (controllerAt);
        put64 ((int64) controller.size());
    }
    return all;
}

bool read (const Bytes& all, const TUID classId, Bytes& component, Bytes& controller)
{
    const auto size = (uint64_t) all.size();
    const auto at = [&all] (uint64_t offset, auto type) { std::memcpy (&type, all.data() + offset, sizeof (type)); return type; };
    const auto is = [&all] (uint64_t offset, const char* id) { return std::memcmp (all.data() + offset, id, 4) == 0; };
    if (size < headerSize || ! is (0, "VST3") || std::memcmp (all.data() + 8, classText (classId).data(), 32) != 0)
        return false;
    const auto list = at (40, uint64_t());
    if (list > size || size - list < 8 || ! is (list, "List"))
        return false;
    const auto count = at (list + 4, uint32_t());
    if (count > (size - list - 8) / 20)
        return false;
    bool found = false;
    for (uint32_t i = 0; i < count; ++i)
    {
        const auto entry = list + 8 + i * 20ull;
        const auto offset = at (entry + 4, uint64_t()), length = at (entry + 12, uint64_t());
        if (offset > size || length > size - offset)
            return false;
        const auto isComponent = is (entry, "Comp");
        if (isComponent || is (entry, "Cont"))
            (isComponent ? component : controller).assign (all.begin() + (std::ptrdiff_t) offset, all.begin() + (std::ptrdiff_t) (offset + length));
        found |= isComponent;
    }
    return found;
}
} // namespace preset

/** An input can bring anything, and one nan stays in a filter or delay line for good. Neither is louder than +40 dBFS here, and the
    output stays just below it, since hosts drop what isn't. */
float cleanInput (float x)
{
    uint32_t bits = 0;
    std::memcpy (&bits, &x, 4);
    return (bits & 0x7f800000u) == 0x7f800000u ? 0.0f : std::clamp (x, -100.0f, 100.0f);
}
float cleanOutput (float x)
{
    constexpr float most = 99.99999f;
    uint32_t bits = 0;
    std::memcpy (&bits, &x, 4);
    return (bits & 0x7f800000u) == 0x7f800000u ? 0.0f : std::clamp (x, -most, most);
}

thread_local bool isProcessing = false;

//==============================================================================
class PluginClap : private U::ImplementsNonDestroyable<U::Directly<IComponentHandler, IComponentHandler2>>
{
public:
    PluginClap (const clap_host_t* h, const Class& c);
    ~PluginClap() override;

    const clap_plugin_t* get() const { return &clap; }

private:
    struct PageEvent
    {
        enum Type { begin, value, end } type;
        int index;
        double newValue;
        uint32_t pageState = 0; // see ReadReceipts

        bool isValue() const { return type == value; }
    };

    static PluginClap& self (const clap_plugin_t* p) { return *static_cast<PluginClap*> (p->plugin_data); }

    template <typename Extension>
    void findHost (const Extension*& wanted, const char* id)
    {
        wanted = static_cast<const Extension*> (host->get_extension (host, id));
    }

    // main thread
    bool init();
    void readParameters();
    void readBuses();
    void readMidiMapping();
    bool activate (double rate, uint32_t maxFrames);
    void runMainThread();
    void checkLatency();
    const void* getExtension (const char* id) const;
    bool saveState (const clap_ostream_t& stream);
    bool loadState (const clap_istream_t& stream);
    bool applyState (const Bytes& componentState, const Bytes& controllerState);
    void takeControllerValues (bool tellHost);
    bool receive (const void* data, size_t size);
    void sendSnapshot();
    /** A page shows a state that arrives after the user's change there: it hears of its own value then. One of an older version says
        nothing when it has read a state: with that, for a second. Main thread */
    bool pageMayMissValue() const { return receipts.anyOnTheWay() || (! receipts.areGiven() && std::chrono::steady_clock::now() < echoUntil); }
    void fromComponent (Message& m);
    void deliver (Message& m);
    void userEvent (PageEvent event);
    void endPageGestures()
    {
        for (const auto index : std::exchange (heldByPage, {}))
            userEvent ({ PageEvent::end, index, 0.0 });
    }
    void send (const protocol::Writer& w)
    {
        if (hostWebview != nullptr && pageOpen)
            hostWebview->send (host, w.bytes.data(), (uint32_t) w.bytes.size());
    }
    void markDirty()
    {
        if (hostState != nullptr)
            hostState->mark_dirty (host);
    }
    int indexOf (ParamID id) const
    {
        const auto found = std::lower_bound (byId.begin(), byId.end(), std::pair<ParamID, int> (id, 0));
        return found != byId.end() && found->first == id ? found->second : -1;
    }

    // the module's own controller
    tresult PLUGIN_API beginEdit (ParamID id) override { return edit (PageEvent::begin, id, 0.0); }
    tresult PLUGIN_API performEdit (ParamID id, ParamValue value) override { return edit (PageEvent::value, id, value); }
    tresult PLUGIN_API endEdit (ParamID id) override { return edit (PageEvent::end, id, 0.0); }
    tresult PLUGIN_API restartComponent (int32 flags) override;
    tresult PLUGIN_API setDirty (TBool state) override
    {
        if (state)
            markDirty();
        return kResultTrue;
    }
    tresult PLUGIN_API requestOpenEditor (FIDString) override { return kResultFalse; }
    tresult PLUGIN_API startGroupEdit() override { return kResultTrue; }
    tresult PLUGIN_API finishGroupEdit() override { return kResultTrue; }
    tresult edit (PageEvent::Type type, ParamID id, double value)
    {
        const auto index = indexOf (id);
        if (index < 0 || ! isFinite (value))
            return kInvalidArgument;
        if (type == PageEvent::value)
            params[(size_t) index].tellPage = anyForMain = true;
        userEvent ({ type, index, std::clamp (value, 0.0, 1.0) });
        return kResultTrue;
    }

    // audio thread
    clap_process_status process (const clap_process_t& process);
    static ProcessContext emptyContext();
    void setTime (const clap_process_t& process);
    void sendNotes (const clap_output_events_t& events);

    // audio thread while active, main thread otherwise
    void readEvents (const clap_input_events_t& events, bool withNotes);
    void readMidi (const uint8_t* data, int32 offset, int32 bus);
    void takePageEvents (const clap_output_events_t* events);
    void takeOutputParameters (const clap_output_events_t* events);
    void flush (const clap_input_events_t* in, const clap_output_events_t* out);
    void setValue (int index, double normalized, int32 offset, bool forPage, bool isPagesOwn = false)
    {
        auto& p = params[(size_t) index];
        changes.add (p.info.id, offset, normalized);
        p.value = normalized;
        p.tellController = true;
        if (forPage && isPagesOwn)
            p.tellPage.sendBack();
        else if (forPage)
            p.tellPage = true;
        anyForMain = true;
    }
    /** Any thread. Also after a flush: without audio no block would bring the host's values to the page. */
    void requestMainThread()
    {
        if (timerId == CLAP_INVALID_ID && ! callbackPending.exchange (true))
            host->request_callback (host);
    }

    clap_plugin_t clap {};
    const clap_host_t* host;
    const Class& type;
    const clap_host_params_t* hostParams = nullptr;
    const clap_host_state_t* hostState = nullptr;
    const clap_host_gui_t* hostGui = nullptr;
    const clap_host_webview_t* hostWebview = nullptr;
    const clap_host_latency_t* hostLatency = nullptr;
    const clap_host_timer_support_t* hostTimer = nullptr;

    IPtr<IComponent> component;
    IPtr<IAudioProcessor> processor;
    IPtr<IEditController> controller;
    IPtr<IConnectionPoint> componentPoint, controllerPoint;
    bool isSingle = false; // one object is both
    Connection toController, toComponent;
    TUID pageClass {};

    std::unique_ptr<Param[]> params;
    int numParameters = 0;
    std::vector<std::pair<ParamID, int>> byId;
    std::vector<ParamID> midiMapping; // [channel * kCountCtrlNumber + controller]

    struct Bus
    {
        std::string name;
        uint32_t numChannels = 0;
        bool isMain = false;
        std::vector<std::vector<float>> own; // the input's clean copy, or where nobody listens
        std::vector<float*> channels;
    };
    std::vector<Bus> buses[2]; // [isInput]
    int32 numNotePorts[2] {};

    // audio thread
    std::vector<AudioBusBuffers> buffers[2];
    ParameterChanges changes, outChanges;
    EventList events, outEvents;
    ProcessContext context = emptyContext();
    TSamples position = 0;
    double sampleRate = 44100.0;

    // between the threads
    juce::webclap::PageQueue<PageEvent, 1024> pageEvents; // main -> audio
    Ring<Message*, 256> audioMessages;  // audio -> main
    std::atomic<bool> anyForMain { false }, callbackPending { false };

    // main thread
    std::chrono::steady_clock::time_point echoUntil {};
    protocol::ReadReceipts receipts;
    bool pageOpen = false, active = false, canResize = false;
    std::vector<int> heldByPage;
    std::map<std::string, Bytes> lastMessages; // for a page that opens later
    clap_id timerId = CLAP_INVALID_ID;
    uint32_t width = WCLAP_VST3_WIDTH, height = WCLAP_VST3_HEIGHT, viewWidth = width, viewHeight = height;
    uint32_t latency = 0, askedLatency = 0; // what the host knows, and what it was last asked to restart for

    friend struct Extensions;
};

//==============================================================================
struct Extensions
{
    static PluginClap& self (const clap_plugin_t* p) { return PluginClap::self (p); }
    static const Param* param (const clap_plugin_t* p, clap_id id)
    {
        const auto index = self (p).indexOf (id);
        return index < 0 ? nullptr : &self (p).params[(size_t) index];
    }

    static constexpr clap_plugin_params_t params {
        [] (const clap_plugin_t* p) { return (uint32_t) self (p).numParameters; },
        [] (const clap_plugin_t* p, uint32_t index, clap_param_info_t* info)
        {
            if (index >= (uint32_t) self (p).numParameters)
                return false;
            const auto& param = self (p).params[index];
            const auto has = [&param] (int32 flag) { return (param.info.flags & flag) != 0; };
            *info = {};
            info->id = param.info.id;
            info->flags = (has (ParameterInfo::kCanAutomate) ? CLAP_PARAM_IS_AUTOMATABLE : 0u) | (has (ParameterInfo::kIsReadOnly) ? CLAP_PARAM_IS_READONLY : 0u)
                | (has (ParameterInfo::kIsHidden) ? CLAP_PARAM_IS_HIDDEN : 0u) | (has (ParameterInfo::kIsWrapAround) ? CLAP_PARAM_IS_PERIODIC : 0u)
                | (has (ParameterInfo::kIsBypass) && param.info.stepCount == 1 ? CLAP_PARAM_IS_BYPASS : 0u)
                | (param.info.stepCount > 0 ? CLAP_PARAM_IS_STEPPED : 0u) | (has (ParameterInfo::kIsList) && param.info.stepCount > 0 ? CLAP_PARAM_IS_ENUM : 0u);
            info->max_value = param.info.stepCount > 0 ? param.info.stepCount : 1.0;
            info->default_value = param.toClap (param.info.defaultNormalizedValue);
            copyText (info->name, CLAP_NAME_SIZE, StringConvert::convert (param.info.title));
            copyText (info->module, CLAP_PATH_SIZE, param.module);
            return true;
        },
        [] (const clap_plugin_t* p, clap_id id, double* value)
        {
            const auto* found = param (p, id);
            if (found == nullptr)
                return false;
            *value = found->toClap (found->value);
            return true;
        },
        [] (const clap_plugin_t* p, clap_id id, double value, char* text, uint32_t size)
        {
            const auto* found = param (p, id);
            String128 string {};
            if (found == nullptr || size == 0 || ! isFinite (value) || self (p).controller->getParamStringByValue (id, found->fromClap (value), string) != kResultOk)
                return false;
            auto result = StringConvert::convert (string);
            const auto units = StringConvert::convert (found->info.units);
            if (! units.empty() && units != " ")
                result += " " + units;
            copyText (text, size, result);
            return true;
        },
        [] (const clap_plugin_t* p, clap_id id, const char* text, double* value)
        {
            const auto* found = param (p, id);
            String128 string {};
            ParamValue normalized = 0.0;
            if (found == nullptr || ! StringConvert::convert (text, string) || self (p).controller->getParamValueByString (id, string, normalized) != kResultOk || ! isFinite (normalized))
                return false;
            *value = found->toClap (std::clamp (normalized, 0.0, 1.0));
            return true;
        },
        [] (const clap_plugin_t* p, const clap_input_events_t* in, const clap_output_events_t* out) { self (p).flush (in, out); }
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
            const auto& others = self (p).buses[! isInput];
            *info = {};
            info->id = index;
            copyText (info->name, CLAP_NAME_SIZE, bus.name);
            info->flags = index == 0 && bus.isMain ? CLAP_AUDIO_PORT_IS_MAIN : 0u;
            info->channel_count = bus.numChannels;
            info->port_type = bus.numChannels == 1 ? CLAP_PORT_MONO : bus.numChannels == 2 ? CLAP_PORT_STEREO : nullptr;
            // The inputs are copied: in and out can be one buffer
            info->in_place_pair = index < others.size() && others[index].numChannels == bus.numChannels ? index : CLAP_INVALID_ID;
            return true;
        }
    };

    static constexpr clap_plugin_note_ports_t notePorts {
        [] (const clap_plugin_t* p, bool isInput) { return (uint32_t) self (p).numNotePorts[isInput]; },
        [] (const clap_plugin_t* p, uint32_t index, bool isInput, clap_note_port_info_t* info)
        {
            BusInfo bus {};
            if (index >= (uint32_t) self (p).numNotePorts[isInput] || self (p).component->getBusInfo (kEvent, isInput ? kInput : kOutput, (int32) index, bus) != kResultOk)
                return false;
            *info = {};
            info->id = index;
            info->supported_dialects = CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI;
            info->preferred_dialect = CLAP_NOTE_DIALECT_CLAP;
            copyText (info->name, CLAP_NAME_SIZE, StringConvert::convert (bus.name));
            return true;
        }
    };

    static constexpr clap_plugin_latency_t latency { [] (const clap_plugin_t* p) { return self (p).latency; } };
    static constexpr clap_plugin_tail_t tail {
        [] (const clap_plugin_t* p) { return self (p).processor->getTailSamples(); } // kInfiniteTail is above INT32_MAX, which is infinite in CLAP
    };
    static constexpr clap_plugin_timer_support_t timer { [] (const clap_plugin_t* p, clap_id) { self (p).runMainThread(); } };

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
        [] (const clap_plugin_t*) { return true; }, // the page draws the editor as large as it is
        [] (const clap_plugin_t* p, clap_gui_resize_hints_t* hints)
        {
            *hints = {};
            hints->can_resize_horizontally = hints->can_resize_vertically = true;
            hints->preserve_aspect_ratio = ! self (p).canResize;
            hints->aspect_ratio_width = self (p).viewWidth;
            hints->aspect_ratio_height = self (p).viewHeight;
            return true;
        },
        [] (const clap_plugin_t* p, uint32_t* width, uint32_t* height)
        {
            if (self (p).canResize)
                return true;
            const double w = self (p).viewWidth, h = self (p).viewHeight;
            const auto scale = std::max (0.5, std::min (*width / w, *height / h));
            *width = (uint32_t) std::lround (w * scale);
            *height = (uint32_t) std::lround (h * scale);
            return true;
        },
        [] (const clap_plugin_t* p, uint32_t width, uint32_t height)
        {
            self (p).width = width;
            self (p).height = height;
            return true;
        },
        [] (const clap_plugin_t*, const clap_window_t*) { return true; },
        [] (const clap_plugin_t*, const clap_window_t*) { return false; },
        [] (const clap_plugin_t*, const char*) {},
        [] (const clap_plugin_t*) { return true; },
        [] (const clap_plugin_t*) { return true; }
    };
};

//==============================================================================
/** The rate of the last activate, for plugins that keep it in a variable all instances share. */
double lastRate = 44100.0;

PluginClap::PluginClap (const clap_host_t* h, const Class& c) : host (h), type (c)
{
    clap.desc = &c.descriptor;
    clap.plugin_data = this;
    clap.init = [] (const clap_plugin_t* p) { return self (p).init(); };
    clap.destroy = [] (const clap_plugin_t* p) { delete &self (p); };
    clap.activate = [] (const clap_plugin_t* p, double rate, uint32_t, uint32_t maxFrames) { return self (p).activate (rate, maxFrames); };
    clap.deactivate = [] (const clap_plugin_t* p)
    {
        self (p).active = false;
        self (p).processor->setProcessing (false);
        self (p).component->setActive (false);
    };
    clap.start_processing = [] (const clap_plugin_t*) { return true; };
    clap.stop_processing = [] (const clap_plugin_t*) {};
    clap.reset = [] (const clap_plugin_t* p) // the SDK's way to clear buffers without allocating
    {
        self (p).processor->setProcessing (false);
        self (p).processor->setProcessing (true);
    };
    clap.process = [] (const clap_plugin_t* p, const clap_process_t* process) { return self (p).process (*process); };
    clap.get_extension = [] (const clap_plugin_t* p, const char* id) { return self (p).getExtension (id); };
    clap.on_main_thread = [] (const clap_plugin_t* p)
    {
        self (p).callbackPending = false;
        self (p).runMainThread();
    };
}

PluginClap::~PluginClap()
{
    if (timerId != CLAP_INVALID_ID)
        hostTimer->unregister_timer (host, timerId);
    if (componentPoint != nullptr && controllerPoint != nullptr)
    {
        componentPoint->disconnect (&toController);
        controllerPoint->disconnect (&toComponent);
    }
    for (Message* m = nullptr; audioMessages.pop (m);)
        m->release();
    if (controller != nullptr)
    {
        controller->setComponentHandler (nullptr);
        if (! isSingle)
            controller->terminate();
    }
    if (component != nullptr)
        component->terminate();
}

bool PluginClap::init()
{
    findHost (hostParams, CLAP_EXT_PARAMS);
    findHost (hostState, CLAP_EXT_STATE);
    findHost (hostGui, CLAP_EXT_GUI);
    findHost (hostWebview, CLAP_EXT_WEBVIEW);
    findHost (hostLatency, CLAP_EXT_LATENCY);
    findHost (hostTimer, CLAP_EXT_TIMER_SUPPORT);

    component = create<IComponent> (*pluginFactory, type.info.cid);
    if (component == nullptr || component->initialize (&hostContext()) != kResultOk)
        return false;
    processor = U::cast<IAudioProcessor> (component);
    if (processor == nullptr || processor->canProcessSampleSize (kSample32) != kResultOk)
        return false;

    controller = U::cast<IEditController> (component);
    isSingle = controller != nullptr;
    std::copy_n (type.info.cid, sizeof (TUID), pageClass);
    if (! isSingle)
    {
        if (component->getControllerClassId (pageClass) != kResultOk)
            return false;
        controller = create<IEditController> (*pluginFactory, pageClass);
        if (controller == nullptr || controller->initialize (&hostContext()) != kResultOk)
            return false;
        componentPoint = U::cast<IConnectionPoint> (component);
        controllerPoint = U::cast<IConnectionPoint> (controller);
    }
    controller->setComponentHandler (this);
    toController.receiver = [this] (Message& m) { fromComponent (m); };
    toComponent.receiver = [this] (Message& m)
    {
        if (componentPoint != nullptr)
            componentPoint->notify (&m);
    };
    if (componentPoint != nullptr)
        componentPoint->connect (&toController);
    if (controllerPoint != nullptr)
        controllerPoint->connect (&toComponent);

    if (! isSingle)
        withStream (stateOf (*component), [this] (IBStream* s) { return controller->setComponentState (s); });
    readBuses();
    readParameters();
    readMidiMapping();
    changes.prepare ((size_t) numParameters, [this] (ParamID id) { return indexOf (id); });
    outChanges.prepare ((size_t) numParameters, [this] (ParamID id) { return indexOf (id); });

    // A state can come before the first activate, and many plugins make their engine here
    ProcessSetup setup { kRealtime, kSample32, 512, lastRate };
    processor->setupProcessing (setup);

    if (hostTimer == nullptr || ! hostTimer->register_timer (host, 16, &timerId))
        timerId = CLAP_INVALID_ID; // process asks for on_main_thread instead
    return true;
}

void PluginClap::readParameters()
{
    std::map<UnitID, std::pair<UnitID, std::string>> units; // id -> parent, name
    if (const auto unitInfo = U::cast<IUnitInfo> (controller))
        for (int32 i = 0; i < unitInfo->getUnitCount(); ++i)
            if (UnitInfo info {}; unitInfo->getUnitInfo (i, info) == kResultOk)
                units[info.id] = { info.parentUnitId, StringConvert::convert (info.name) };

    numParameters = std::max<int> (0, controller->getParameterCount());
    params = std::make_unique<Param[]> ((size_t) numParameters);
    for (int i = 0; i < numParameters; ++i)
    {
        auto& p = params[(size_t) i];
        controller->getParameterInfo (i, p.info);
        p.value = controller->getParamNormalized (p.info.id);
        for (auto unit = units.find (p.info.unitId); unit != units.end() && unit->first != kRootUnitId && p.module.size() < CLAP_PATH_SIZE; unit = units.find (unit->second.first))
            p.module = unit->second.second + (p.module.empty() ? "" : "/") + p.module;
        byId.emplace_back (p.info.id, i);
    }
    std::sort (byId.begin(), byId.end());
}

void PluginClap::readBuses()
{
    // Hosts always do this, and some plugins wait for it
    std::vector<SpeakerArrangement> arrangements[2];
    for (const auto direction : { kInput, kOutput })
    {
        auto& list = arrangements[direction == kInput];
        list.resize ((size_t) std::max<int32> (0, component->getBusCount (kAudio, direction)));
        for (size_t i = 0; i < list.size(); ++i)
            processor->getBusArrangement (direction, (int32) i, list[i]);
    }
    processor->setBusArrangements (arrangements[1].data(), (int32) arrangements[1].size(), arrangements[0].data(), (int32) arrangements[0].size());

    for (const auto direction : { kInput, kOutput })
    {
        const auto isInput = direction == kInput;
        const auto num = component->getBusCount (kAudio, direction);
        for (int32 i = 0; i < num; ++i)
        {
            BusInfo info {};
            component->getBusInfo (kAudio, direction, i, info);
            Bus bus;
            bus.name = StringConvert::convert (info.name);
            bus.numChannels = (uint32_t) std::max<int32> (0, info.channelCount);
            bus.isMain = info.busType == kMain;
            bus.own.resize (bus.numChannels);
            bus.channels.resize (bus.numChannels);
            buses[isInput].push_back (std::move (bus));
        }
        buffers[isInput].resize (buses[isInput].size());
        for (size_t i = 0; i < buses[isInput].size(); ++i)
        {
            buffers[isInput][i].numChannels = (int32) buses[isInput][i].numChannels;
            buffers[isInput][i].channelBuffers32 = buses[isInput][i].channels.data();
        }
        numNotePorts[isInput] = std::max<int32> (0, component->getBusCount (kEvent, direction));
    }
}

void PluginClap::readMidiMapping()
{
    if (numNotePorts[1] == 0)
        return;
    midiMapping.assign (16 * kCountCtrlNumber, kNoParamId);
    if (const auto mapping = U::cast<IMidiMapping> (controller))
        for (int16 channel = 0; channel < 16; ++channel)
            for (int16 number = 0; number < kCountCtrlNumber; ++number)
                if (ParamID id = kNoParamId; mapping->getMidiControllerAssignment (0, channel, number, id) == kResultTrue)
                    midiMapping[(size_t) (channel * kCountCtrlNumber + number)] = id;
}

bool PluginClap::activate (double rate, uint32_t maxFrames)
{
    lastRate = sampleRate = rate;
    for (auto& list : buses)
        for (auto& bus : list)
            for (auto& channel : bus.own)
                channel.assign (maxFrames, 0.0f);
    ProcessSetup setup { kRealtime, kSample32, (int32) maxFrames, rate };
    if (processor->setupProcessing (setup) != kResultOk)
        return false;
    for (const auto media : { kAudio, kEvent })
        for (const auto direction : { kInput, kOutput })
            for (int32 i = 0; i < component->getBusCount (media, direction); ++i)
                component->activateBus (media, direction, i, true);
    component->setActive (true);
    processor->setProcessing (true);
    checkLatency();
    position = 0;
    active = true;
    return true;
}

//==============================================================================
/** Tempo and time signature aren't marked as valid, but some plugins divide by them without a look at the flags. */
ProcessContext PluginClap::emptyContext()
{
    ProcessContext c {};
    c.tempo = 120.0;
    c.timeSigNumerator = c.timeSigDenominator = 4;
    return c;
}

void PluginClap::setTime (const clap_process_t& process)
{
    context = emptyContext();
    context.sampleRate = sampleRate;
    context.projectTimeSamples = context.continousTimeSamples = position;
    context.state = ProcessContext::kContTimeValid;
    const auto* t = process.transport;
    if (t == nullptr)
        return;
    constexpr auto beat = (double) CLAP_BEATTIME_FACTOR;
    const auto has = [t] (uint32_t flag) { return (t->flags & flag) != 0; };
    const auto hasTempo = has (CLAP_TRANSPORT_HAS_TEMPO) && isFinite (t->tempo) && t->tempo > 0.0;
    if (hasTempo)
    {
        context.state |= ProcessContext::kTempoValid;
        context.tempo = t->tempo;
    }
    if (has (CLAP_TRANSPORT_HAS_SECONDS_TIMELINE))
        context.projectTimeSamples = (TSamples) std::llround (sampleRate * (double) t->song_pos_seconds / (double) CLAP_SECTIME_FACTOR);
    else if (has (CLAP_TRANSPORT_HAS_BEATS_TIMELINE) && hasTempo)
        context.projectTimeSamples = (TSamples) std::llround (sampleRate * 60.0 / t->tempo * (double) t->song_pos_beats / beat);
    if (has (CLAP_TRANSPORT_HAS_BEATS_TIMELINE))
    {
        context.state |= ProcessContext::kProjectTimeMusicValid | ProcessContext::kBarPositionValid;
        context.projectTimeMusic = (double) t->song_pos_beats / beat;
        context.barPositionMusic = (double) t->bar_start / beat;
        if (has (CLAP_TRANSPORT_IS_LOOP_ACTIVE))
        {
            context.state |= ProcessContext::kCycleValid | ProcessContext::kCycleActive;
            context.cycleStartMusic = (double) t->loop_start_beats / beat;
            context.cycleEndMusic = (double) t->loop_end_beats / beat;
        }
    }
    if (has (CLAP_TRANSPORT_HAS_TIME_SIGNATURE) && t->tsig_num > 0 && t->tsig_denom > 0)
    {
        context.state |= ProcessContext::kTimeSigValid;
        context.timeSigNumerator = t->tsig_num;
        context.timeSigDenominator = t->tsig_denom;
    }
    if (has (CLAP_TRANSPORT_IS_PLAYING))
        context.state |= ProcessContext::kPlaying;
    if (has (CLAP_TRANSPORT_IS_RECORDING))
        context.state |= ProcessContext::kRecording;
}

clap_process_status PluginClap::process (const clap_process_t& process)
{
    isProcessing = true;
    changes.clear();
    outChanges.clear();
    events.count = outEvents.count = 0;
    setTime (process);
    takePageEvents (process.out_events);
    if (process.in_events != nullptr)
        readEvents (*process.in_events, true);

    const auto frames = process.frames_count;
    const auto from = [] (const clap_audio_buffer_t* list, uint32_t count, size_t bus, size_t channel) -> float*
    {
        return bus < count && channel < list[bus].channel_count && list[bus].data32 != nullptr ? list[bus].data32[channel] : nullptr;
    };
    for (size_t i = 0; i < buses[1].size(); ++i)
        for (size_t ch = 0; ch < buses[1][i].own.size(); ++ch)
        {
            auto* copy = buses[1][i].channels[ch] = buses[1][i].own[ch].data();
            if (const auto* source = from (process.audio_inputs, process.audio_inputs_count, i, ch))
                std::transform (source, source + frames, copy, cleanInput);
            else
                std::fill_n (copy, frames, 0.0f);
        }
    for (size_t i = 0; i < buses[0].size(); ++i)
        for (size_t ch = 0; ch < buses[0][i].own.size(); ++ch)
        {
            auto* destination = from (process.audio_outputs, process.audio_outputs_count, i, ch);
            buses[0][i].channels[ch] = destination != nullptr ? destination : buses[0][i].own[ch].data();
            std::fill_n (buses[0][i].channels[ch], frames, 0.0f);
        }
    for (auto& list : buffers)
        for (auto& buffer : list)
            buffer.silenceFlags = 0;

    ProcessData data;
    data.processMode = kRealtime;
    data.symbolicSampleSize = kSample32;
    data.numSamples = (int32) frames;
    data.numInputs = (int32) buffers[1].size();
    data.numOutputs = (int32) buffers[0].size();
    data.inputs = buffers[1].data();
    data.outputs = buffers[0].data();
    data.inputParameterChanges = &changes;
    data.outputParameterChanges = &outChanges;
    data.inputEvents = &events;
    data.outputEvents = &outEvents;
    data.processContext = &context;
    processor->process (data);
    position += frames;

    for (auto& bus : buses[0])
        for (auto* channel : bus.channels)
            std::transform (channel, channel + frames, channel, cleanOutput);
    takeOutputParameters (process.out_events);
    if (process.out_events != nullptr)
        sendNotes (*process.out_events);
    isProcessing = false;
    requestMainThread();
    return CLAP_PROCESS_CONTINUE;
}

/** Without audio: a block of no samples and no buses, so that a state saved now has the new values. */
void PluginClap::flush (const clap_input_events_t* in, const clap_output_events_t* out)
{
    const auto before = std::exchange (isProcessing, true);
    changes.clear();
    outChanges.clear();
    events.count = outEvents.count = 0;
    takePageEvents (out);
    if (in != nullptr)
        readEvents (*in, false);
    if (changes.used > 0)
    {
        ProcessData data;
        data.processMode = kRealtime;
        data.symbolicSampleSize = kSample32;
        data.inputParameterChanges = &changes;
        data.outputParameterChanges = &outChanges;
        data.inputEvents = &events;
        data.outputEvents = &outEvents;
        data.processContext = &context;
        context.sampleRate = sampleRate;
        processor->process (data);
        takeOutputParameters (out);
    }
    isProcessing = before;
    requestMainThread();
}

void PluginClap::readEvents (const clap_input_events_t& list, bool withNotes)
{
    const auto count = list.size (&list);
    for (uint32_t i = 0; i < count; ++i)
    {
        const auto* header = list.get (&list, i);
        if (header == nullptr || header->space_id != CLAP_CORE_EVENT_SPACE_ID)
            continue;
        const auto offset = (int32) header->time;
        if (header->type == CLAP_EVENT_PARAM_VALUE)
        {
            const auto& event = *reinterpret_cast<const clap_event_param_value_t*> (header);
            if (const auto index = indexOf (event.param_id); index >= 0 && isFinite (event.value) && (params[(size_t) index].info.flags & ParameterInfo::kIsReadOnly) == 0)
                setValue (index, params[(size_t) index].fromClap (event.value), offset, true);
            continue;
        }
        if (! withNotes || numNotePorts[1] == 0)
            continue;

        Event e {};
        e.sampleOffset = offset;
        e.ppqPosition = context.projectTimeMusic;
        e.flags = (header->flags & CLAP_EVENT_IS_LIVE) != 0 ? Event::kIsLive : 0;
        switch (header->type)
        {
            case CLAP_EVENT_MIDI:
            {
                const auto& event = *reinterpret_cast<const clap_event_midi_t*> (header);
                readMidi (event.data, offset, event.port_index);
                break;
            }
            case CLAP_EVENT_MIDI_SYSEX:
            {
                const auto& event = *reinterpret_cast<const clap_event_midi_sysex_t*> (header);
                e.type = Event::kDataEvent;
                e.data = { event.size, DataEvent::kMidiSysEx, event.buffer };
                events.addEvent (e);
                break;
            }
            case CLAP_EVENT_NOTE_ON:
            case CLAP_EVENT_NOTE_OFF:
            case CLAP_EVENT_NOTE_CHOKE:
            {
                const auto& event = *reinterpret_cast<const clap_event_note_t*> (header);
                if (event.key < 0)
                    break;
                e.busIndex = std::max<int32> (0, event.port_index);
                const auto channel = std::max<int16> (0, event.channel);
                if (header->type == CLAP_EVENT_NOTE_ON)
                {
                    e.type = Event::kNoteOnEvent;
                    e.noteOn = { channel, event.key, 0.0f, (float) event.velocity, 0, event.note_id };
                }
                else
                {
                    e.type = Event::kNoteOffEvent;
                    e.noteOff = { channel, event.key, (float) event.velocity, event.note_id, 0.0f };
                }
                events.addEvent (e);
                break;
            }
            case CLAP_EVENT_NOTE_EXPRESSION:
            {
                const auto& event = *reinterpret_cast<const clap_event_note_expression_t*> (header);
                e.busIndex = std::max<int32> (0, event.port_index);
                if (event.expression_id == CLAP_NOTE_EXPRESSION_PRESSURE)
                {
                    e.type = Event::kPolyPressureEvent;
                    e.polyPressure = { std::max<int16> (0, event.channel), event.key, (float) event.value, event.note_id };
                }
                else if (event.expression_id >= CLAP_NOTE_EXPRESSION_VOLUME && event.expression_id <= CLAP_NOTE_EXPRESSION_BRIGHTNESS)
                {
                    // The same six in the same order. Volume is 0..4, tuning -120..120 semitones there, here all have 0..1
                    const auto value = event.expression_id == CLAP_NOTE_EXPRESSION_VOLUME ? event.value / 4.0
                                     : event.expression_id == CLAP_NOTE_EXPRESSION_TUNING ? event.value / 240.0 + 0.5 : event.value;
                    e.type = Event::kNoteExpressionValueEvent;
                    e.noteExpressionValue = { (NoteExpressionTypeID) event.expression_id, event.note_id, std::clamp (value, 0.0, 1.0) };
                }
                else
                    break;
                events.addEvent (e);
                break;
            }
            default:
                break;
        }
    }
}

void PluginClap::readMidi (const uint8_t* data, int32 offset, int32 bus)
{
    Event e {};
    e.busIndex = std::max<int32> (0, bus);
    e.sampleOffset = offset;
    e.ppqPosition = context.projectTimeMusic;
    e.flags = Event::kIsLive;
    const auto channel = (int16) (data[0] & 15);
    const auto controllerValue = [&] (int number, double value)
    {
        if (const auto index = indexOf (midiMapping[(size_t) (channel * kCountCtrlNumber + number)]); index >= 0)
            setValue (index, value, offset, true);
    };
    switch (data[0] & 0xf0)
    {
        case 0x90:
            if (data[2] > 0)
            {
                e.type = Event::kNoteOnEvent;
                e.noteOn = { channel, (int16) (data[1] & 127), 0.0f, (float) (data[2] & 127) / 127.0f, 0, -1 };
                events.addEvent (e);
                break;
            }
            [[fallthrough]];
        case 0x80:
            e.type = Event::kNoteOffEvent;
            e.noteOff = { channel, (int16) (data[1] & 127), (float) (data[2] & 127) / 127.0f, -1, 0.0f };
            events.addEvent (e);
            break;
        case 0xa0:
            e.type = Event::kPolyPressureEvent;
            e.polyPressure = { channel, (int16) (data[1] & 127), (float) (data[2] & 127) / 127.0f, -1 };
            events.addEvent (e);
            break;
        case 0xb0: controllerValue (data[1] & 127, (data[2] & 127) / 127.0); break;
        case 0xd0: controllerValue (kAfterTouch, (data[1] & 127) / 127.0); break;
        case 0xe0: controllerValue (kPitchBend, ((data[1] & 127) | (data[2] & 127) << 7) / 16383.0); break;
        default: break;
    }
}

void PluginClap::sendNotes (const clap_output_events_t& list)
{
    for (int32 i = 0; i < outEvents.count; ++i)
    {
        const auto& e = outEvents.events[(size_t) i];
        const auto note = [&] (uint16_t eventType, int16 channel, int16 key, int32 id, double velocity)
        {
            clap_event_note_t event {};
            event.header = { sizeof (event), (uint32_t) std::max<int32> (0, e.sampleOffset), CLAP_CORE_EVENT_SPACE_ID, eventType, 0 };
            event.note_id = id;
            event.port_index = (int16_t) e.busIndex;
            event.channel = channel;
            event.key = key;
            event.velocity = velocity;
            list.try_push (&list, &event.header);
        };
        if (e.type == Event::kNoteOnEvent)
            note (CLAP_EVENT_NOTE_ON, e.noteOn.channel, e.noteOn.pitch, e.noteOn.noteId, e.noteOn.velocity);
        else if (e.type == Event::kNoteOffEvent)
            note (CLAP_EVENT_NOTE_OFF, e.noteOff.channel, e.noteOff.pitch, e.noteOff.noteId, e.noteOff.velocity);
        else if (e.type == Event::kLegacyMIDICCOutEvent)
        {
            const auto& cc = e.midiCCOut;
            clap_event_midi_t event {};
            event.header = { sizeof (event), (uint32_t) std::max<int32> (0, e.sampleOffset), CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI, 0 };
            event.port_index = (uint16_t) e.busIndex;
            const auto set = [&] (int status, int first, int second)
            {
                event.data[0] = (uint8_t) (status | (cc.channel & 15));
                event.data[1] = (uint8_t) (first & 127);
                event.data[2] = (uint8_t) (second & 127);
            };
            if (cc.controlNumber < 128)                        set (0xb0, cc.controlNumber, cc.value);
            else if (cc.controlNumber == kAfterTouch)          set (0xd0, cc.value, 0);
            else if (cc.controlNumber == kPitchBend)           set (0xe0, cc.value, cc.value2);
            else if (cc.controlNumber == kCtrlProgramChange)   set (0xc0, cc.value, 0);
            else if (cc.controlNumber == kCtrlPolyPressure)    set (0xa0, cc.value, cc.value2);
            else continue;
            list.try_push (&list, &event.header);
        }
    }
}

void PluginClap::takePageEvents (const clap_output_events_t* list)
{
    const auto push = [list] (const clap_event_header_t& header)
    {
        if (list != nullptr)
            list->try_push (list, &header);
    };
    for (PageEvent e; pageEvents.pop (e);)
    {
        auto& p = params[(size_t) e.index];
        if (e.type == PageEvent::value)
        {
            setValue (e.index, e.newValue, 0, receipts.hasSentMore (e.pageState), true);
            clap_event_param_value_t event {};
            event.header = { sizeof (event), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, CLAP_EVENT_IS_LIVE };
            event.param_id = p.info.id;
            event.note_id = event.port_index = event.channel = event.key = -1;
            event.value = p.toClap (e.newValue);
            push (event.header);
            continue;
        }
        clap_event_param_gesture_t event {};
        event.header = { sizeof (event), 0, CLAP_CORE_EVENT_SPACE_ID,
                         (uint16_t) (e.type == PageEvent::begin ? CLAP_EVENT_PARAM_GESTURE_BEGIN : CLAP_EVENT_PARAM_GESTURE_END), CLAP_EVENT_IS_LIVE };
        event.param_id = p.info.id;
        push (event.header);
    }
}

/** Meters, and what the plugin has changed by itself. */
void PluginClap::takeOutputParameters (const clap_output_events_t* list)
{
    for (int32 i = 0; i < outChanges.used; ++i)
    {
        const auto& queue = outChanges.queues[(size_t) i];
        if (queue.count == 0)
            continue;
        const auto last = queue.points[(size_t) queue.count - 1];
        auto& p = params[(size_t) queue.param];
        if (! isFinite (last.value) || p.value == last.value)
            continue;
        p.value = std::clamp (last.value, 0.0, 1.0);
        p.tellController = p.tellPage = anyForMain = true;
        clap_event_param_value_t event {};
        event.header = { sizeof (event), (uint32_t) std::max<int32> (0, last.offset), CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0 };
        event.param_id = p.info.id;
        event.note_id = event.port_index = event.channel = event.key = -1;
        event.value = p.toClap (p.value);
        if (list != nullptr)
            list->try_push (list, &event.header);
    }
}

//==============================================================================
void PluginClap::runMainThread()
{
    if (pageEvents.pushWaiting() && hostParams != nullptr)
        hostParams->request_flush (host);
    TickTimer::tick();
    for (Message* m = nullptr; audioMessages.pop (m);)
    {
        deliver (*m);
        m->release();
    }
    if (! anyForMain.exchange (false))
        return;
    for (int i = 0; i < numParameters; ++i)
    {
        auto& p = params[(size_t) i];
        if (p.tellController.exchange (false))
            controller->setParamNormalized (p.info.id, p.value);
        if (uint8_t flags = 0; p.tellPage.take (flags) && pageOpen)
        {
            protocol::Writer w (protocol::param, flags);
            w.u32 (p.info.id);
            w.f64 (p.value);
            send (w);
        }
    }
}

void PluginClap::checkLatency()
{
    const auto now = processor->getLatencySamples();
    if (now == latency)
    {
        askedLatency = now; // it went back before the host restarted: the next change asks again
        return;
    }
    if (active)
    {
        if (now != askedLatency) // once: the host may take its time
            host->request_restart (host); // activate reports it
        askedLatency = now;
        return;
    }
    latency = askedLatency = now;
    if (hostLatency != nullptr)
        hostLatency->changed (host);
}

tresult PLUGIN_API PluginClap::restartComponent (int32 flags)
{
    if (params == nullptr) // still in init()
        return kResultTrue;
    if ((flags & kLatencyChanged) != 0)
        checkLatency();
    if ((flags & kParamTitlesChanged) != 0)
    {
        for (int i = 0; i < std::min<int> (numParameters, controller->getParameterCount()); ++i)
            if (ParameterInfo info {}; controller->getParameterInfo (i, info) == kResultOk && info.id == params[(size_t) i].info.id && info.stepCount == params[(size_t) i].info.stepCount)
                params[(size_t) i].info = info;
        if (hostParams != nullptr)
            hostParams->rescan (host, CLAP_PARAM_RESCAN_INFO | CLAP_PARAM_RESCAN_TEXT);
    }
    if ((flags & kParamValuesChanged) != 0)
        takeControllerValues (true);
    if ((flags & (kReloadComponent | kIoChanged)) != 0)
        host->request_restart (host);
    return kResultTrue;
}

void PluginClap::takeControllerValues (bool tellHost)
{
    for (int i = 0; i < numParameters; ++i)
    {
        auto& p = params[(size_t) i];
        p.tellController = false;
        const auto value = controller->getParamNormalized (p.info.id);
        if (value != p.value && isFinite (value))
        {
            p.value = value;
            p.tellPage = anyForMain = true;
        }
    }
    if (tellHost && hostParams != nullptr)
        hostParams->rescan (host, CLAP_PARAM_RESCAN_VALUES | CLAP_PARAM_RESCAN_TEXT);
}

/** Any thread: the SDK wants messages on the main thread only, but not every plugin knows. */
void PluginClap::fromComponent (Message& m)
{
    if (! isProcessing)
        return deliver (m);
    m.addRef();
    if (! audioMessages.push (&m))
        m.release();
}

void PluginClap::deliver (Message& m)
{
    if (controllerPoint != nullptr)
        controllerPoint->notify (&m);
    if (isSingle)
        return;
    protocol::Writer w (message);
    m.write (w);
    send (w);
    if (w.bytes.size() < 1 << 20 && (lastMessages.size() < 64 || lastMessages.count (m.id) != 0))
        lastMessages[m.id] = std::move (w.bytes);
}

//==============================================================================
bool PluginClap::saveState (const clap_ostream_t& stream)
{
    const auto all = preset::write (type.info.cid, stateOf (*component), stateOf (*controller));
    for (size_t done = 0; done < all.size();)
    {
        const auto written = stream.write (&stream, all.data() + done, all.size() - done);
        if (written <= 0)
            return false;
        done += (size_t) written;
    }
    return true;
}

bool PluginClap::applyState (const Bytes& componentState, const Bytes& newControllerState)
{
    const auto result = withStream (componentState, [this] (IBStream* s) { return component->setState (s); });
    if (result != kResultOk && ! (result == kNotImplemented && componentState.empty())) // a component without a state has saved none
        return false;
    if (! isSingle)
        withStream (componentState, [this] (IBStream* s) { return controller->setComponentState (s); });
    if (! newControllerState.empty())
        withStream (newControllerState, [this] (IBStream* s) { return controller->setState (s); });
    for (int i = 0; i < numParameters; ++i)
        if (! isFinite (controller->getParamNormalized (params[(size_t) i].info.id)))
            return false;
    return true;
}

bool PluginClap::loadState (const clap_istream_t& stream)
{
    Bytes all, block (65536);
    for (;;)
    {
        const auto size = stream.read (&stream, block.data(), block.size());
        if (size < 0)
            return false;
        if (size == 0)
            break;
        all.insert (all.end(), block.begin(), block.begin() + (std::ptrdiff_t) size);
    }
    Bytes newComponent, newController;
    if (! preset::read (all, type.info.cid, newComponent, newController))
        return false;

    const auto oldComponent = stateOf (*component), oldController = stateOf (*controller);
    bool ok = false;
    try
    {
        ok = applyState (newComponent, newController);
    }
    catch (const std::exception& e) // a damaged state
    {
        std::fprintf (stderr, "state: %s\n", e.what());
    }
    if (! ok) // some plugins have taken half of it
        applyState (oldComponent, oldController);
    takeControllerValues (true);
    if (pageOpen)
    {
        echoUntil = std::chrono::steady_clock::now() + std::chrono::seconds (1);
        sendSnapshot();
    }
    return ok;
}

void PluginClap::sendSnapshot()
{
    const auto number = receipts.sending();
    protocol::Writer w (protocol::snapshot, 0, number);
    w.put (pageClass, sizeof (TUID));
    w.u32 ((uint32_t) numParameters);
    for (int i = 0; i < numParameters; ++i)
    {
        params[(size_t) i].tellPage = false;
        w.u32 (params[(size_t) i].info.id);
        w.f64 (params[(size_t) i].value);
    }
    for (const auto& bytes : { stateOf (*component), stateOf (*controller) })
    {
        w.u32 ((uint32_t) bytes.size());
        w.put (bytes.data(), bytes.size());
    }
    send (w);
}

/** From the editor, or from the module's own controller. */
void PluginClap::userEvent (PageEvent event)
{
    event.pageState = receipts.stateOfPage (pageMayMissValue());
    pageEvents.push (event);
    if (hostParams != nullptr)
        hostParams->request_flush (host);
}

bool PluginClap::receive (const void* data, size_t size)
{
    protocol::Reader r (data, size);
    const auto frame = r.get<uint8_t>();
    r.get<uint8_t>();
    const auto number = r.get<uint16_t>();
    if (! r.ok)
        return false;

    switch (frame)
    {
        case protocol::hello:
            endPageGestures(); // of a page that is gone
            pageOpen = true;
            receipts.opened (r.get<uint32_t>());
            sendSnapshot();
            for (const auto& [id, bytes] : lastMessages)
                hostWebview->send (host, bytes.data(), (uint32_t) bytes.size());
            return true;

        case protocol::param:
        case protocol::gesture:
        {
            const auto index = indexOf (r.get<uint32_t>());
            PageEvent event { PageEvent::value, index, 0.0 };
            if (frame == protocol::param)
                event.newValue = r.get<double>();
            else
                event.type = r.get<uint8_t>() != 0 ? PageEvent::begin : PageEvent::end;
            if (! r.ok || index < 0 || ! isFinite (event.newValue))
                break;
            event.newValue = std::clamp (event.newValue, 0.0, 1.0);
            const auto held = std::find (heldByPage.begin(), heldByPage.end(), index);
            if (event.type == PageEvent::begin && held == heldByPage.end())
                heldByPage.push_back (index);
            else if (event.type == PageEvent::end && held != heldByPage.end())
                heldByPage.erase (held);
            userEvent (event);
            break;
        }

        case protocol::read:
            receipts.read (number);
            break;

        case message:
            if (const auto m = owned (new Message); m->read (r) && componentPoint != nullptr)
                componentPoint->notify (m);
            break;

        case controllerState:
            withStream (Bytes (r.p, r.end), [this] (IBStream* s) { return controller->setState (s); });
            markDirty();
            break;

        case restart:
            if (const auto flags = r.get<int32_t>(); r.ok)
                restartComponent (flags & ~kParamValuesChanged); // the page has sent those that changed
            break;

        case view:
        {
            const auto vw = r.get<uint32_t>(), vh = r.get<uint32_t>(), w = r.get<uint32_t>(), h = r.get<uint32_t>();
            const auto resizable = r.get<uint8_t>() != 0;
            if (! r.ok || vw == 0 || vh == 0 || w == 0 || h == 0)
                break;
            const auto hintsChanged = resizable != canResize || (uint64_t) vw * viewHeight != (uint64_t) vh * viewWidth;
            viewWidth = vw;
            viewHeight = vh;
            canResize = resizable;
            if (hostGui == nullptr)
                break;
            if (hintsChanged)
                hostGui->resize_hints_changed (host);
            if (w != width || h != height)
            {
                width = w;
                height = h;
                hostGui->request_resize (host, w, h);
            }
            break;
        }

        default:
            break;
    }
    return r.ok;
}

const void* PluginClap::getExtension (const char* id) const
{
    const auto is = [id] (const char* other) { return std::strcmp (id, other) == 0; };

    if (is (CLAP_EXT_PARAMS))        return &Extensions::params;
    if (is (CLAP_EXT_STATE))         return &Extensions::state;
    if (is (CLAP_EXT_AUDIO_PORTS))   return &Extensions::audioPorts;
    if (is (CLAP_EXT_NOTE_PORTS))    return numNotePorts[0] + numNotePorts[1] > 0 ? &Extensions::notePorts : nullptr;
    if (is (CLAP_EXT_TIMER_SUPPORT)) return &Extensions::timer;
    if (is (CLAP_EXT_LATENCY))       return &Extensions::latency;
    if (is (CLAP_EXT_TAIL))          return &Extensions::tail;
    if (! type.hasEditor)            return nullptr; // wclap_page adds them
    if (is (CLAP_EXT_WEBVIEW))       return &Extensions::webview;
    if (is (CLAP_EXT_GUI))           return &Extensions::gui;
    return nullptr;
}

//==============================================================================
/** "Fx|Reverb" and the like, and the features the port has added ("reverb;stereo"). */
void setFeatures (Class& c)
{
    static const std::map<std::string, const char*> known {
        { "Fx", CLAP_PLUGIN_FEATURE_AUDIO_EFFECT }, { "Instrument", CLAP_PLUGIN_FEATURE_INSTRUMENT }, { "Synth", CLAP_PLUGIN_FEATURE_SYNTHESIZER },
        { "Sampler", CLAP_PLUGIN_FEATURE_SAMPLER }, { "Drum", CLAP_PLUGIN_FEATURE_DRUM }, { "Analyzer", CLAP_PLUGIN_FEATURE_ANALYZER },
        { "Delay", CLAP_PLUGIN_FEATURE_DELAY }, { "Distortion", CLAP_PLUGIN_FEATURE_DISTORTION }, { "EQ", CLAP_PLUGIN_FEATURE_EQUALIZER },
        { "Filter", CLAP_PLUGIN_FEATURE_FILTER }, { "Mastering", CLAP_PLUGIN_FEATURE_MASTERING }, { "Pitch Shift", CLAP_PLUGIN_FEATURE_PITCH_SHIFTER },
        { "Restoration", CLAP_PLUGIN_FEATURE_RESTORATION }, { "Reverb", CLAP_PLUGIN_FEATURE_REVERB }, { "Mono", CLAP_PLUGIN_FEATURE_MONO },
        { "Stereo", CLAP_PLUGIN_FEATURE_STEREO }, { "Surround", CLAP_PLUGIN_FEATURE_SURROUND } };
    const auto split = [] (const std::string& text, char separator, auto&& use)
    {
        for (size_t start = 0; start < text.size();)
        {
            const auto end = std::min (text.find (separator, start), text.size());
            use (text.substr (start, end - start));
            start = end + 1;
        }
    };
    const auto add = [&c] (const std::string& feature)
    {
        if (! feature.empty() && std::find (c.featureTexts.begin(), c.featureTexts.end(), feature) == c.featureTexts.end())
            c.featureTexts.push_back (feature);
    };
    split (c.info.subCategories, '|', [&] (const std::string& category)
    {
        if (const auto found = known.find (category); found != known.end())
            add (found->second);
    });
    split (WCLAP_VST3_FEATURES, ',', add);
    if (c.featureTexts.empty())
        add (CLAP_PLUGIN_FEATURE_AUDIO_EFFECT);
    for (const auto& text : c.featureTexts)
        c.features.push_back (text.c_str());
    c.features.push_back (nullptr);
}

bool initModule()
{
    TickTimer::install();
    if (! ModuleEntry (&classes)) // it only has to be something
        return false;
    if (! classes.empty())
        return true;
    pluginFactory = owned (GetPluginFactory());
    const auto factory2 = U::cast<IPluginFactory2> (pluginFactory);
    if (factory2 == nullptr)
        return false;
    if (const auto factory3 = U::cast<IPluginFactory3> (pluginFactory))
        factory3->setHostContext (&hostContext());
    PFactoryInfo factoryInfo;
    pluginFactory->getFactoryInfo (&factoryInfo);
    for (int32 i = 0; i < pluginFactory->countClasses(); ++i)
    {
        PClassInfo2 info;
        if (factory2->getClassInfo2 (i, &info) != kResultOk || std::strcmp (info.category, kVstAudioEffectClass) != 0)
            continue;
        auto c = std::make_unique<Class>();
        c->info = info;
        for (auto* end : { &c->info.category[PClassInfo::kCategorySize - 1], &c->info.name[PClassInfo::kNameSize - 1],
                           &c->info.subCategories[PClassInfo2::kSubCategoriesSize - 1], &c->info.vendor[PClassInfo2::kVendorSize - 1],
                           &c->info.version[PClassInfo2::kVersionSize - 1], &c->info.sdkVersion[PClassInfo2::kVersionSize - 1] })
            *end = 0; // the SDK cuts long texts without one
        if (c->info.vendor[0] == 0)
            copyText (c->info.vendor, sizeof (c->info.vendor), factoryInfo.vendor);
        c->url = factoryInfo.url;
        for (const char* name : { WCLAP_VST3_NO_EDITOR "" }) // names, each with a comma behind it
            c->hasEditor &= std::strcmp (name, c->info.name) != 0;
        setFeatures (*c);
        classes.push_back (std::move (c));
    }
    for (auto& c : classes)
    {
        c->id = classes.size() == 1 ? WCLAP_VST3_ID : std::string (WCLAP_VST3_ID) + "." + preset::classText (c->info.cid);
        c->descriptor = { CLAP_VERSION, c->id.c_str(), c->info.name, c->info.vendor, c->url.c_str(), "", "", c->info.version, WCLAP_VST3_DESCRIPTION, c->features.data() };
    }
    return ! classes.empty();
}

const clap_plugin_factory_t factory {
    [] (const clap_plugin_factory_t*) { return (uint32_t) classes.size(); },
    [] (const clap_plugin_factory_t*, uint32_t index) -> const clap_plugin_descriptor_t* { return index < classes.size() ? &classes[index]->descriptor : nullptr; },
    [] (const clap_plugin_factory_t*, const clap_host_t* host, const char* id) -> const clap_plugin_t*
    {
        for (const auto& c : classes)
            if (c->id == id)
                return (new PluginClap (host, *c))->get();
        return nullptr;
    }
};
} // namespace
} // namespace wclap_vst3

extern "C" const clap_plugin_entry_t clap_entry {
    CLAP_VERSION,
    [] (const char*) { return wclap_vst3::initModule(); },
    [] { ModuleExit(); },
    [] (const char* id) -> const void* { return std::strcmp (id, CLAP_PLUGIN_FACTORY_ID) == 0 ? &wclap_vst3::factory : nullptr; }
};
