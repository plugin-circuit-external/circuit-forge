/*
    An iPlug2 plugin as a CLAP for the web, see docs/iplug2.md. Parameter ids, ranges and the plugin's id are those of iPlug2's
    own CLAP wrapper: the index is the id, a kTypeDouble parameter has 0..1, all others their plain values. The state is the
    plugin's own, followed by the files it refers to (IPlugWebClap::ListSessionFiles).

    The page has a plugin of its own for the editor (editor.cpp). Its values come in through a queue, its messages reach
    OnMessage() on the main thread.
*/

#include "IPlug_include_in_plug_hdr.h"

#include "IPlugTimer.h"
#include "../wclap_core/memfs.h"
#include "../wclap_juce/page_notes.h"
#include "../wclap_juce/protocol.h"
#include "frames.h"

#include <clap/clap.h>
#include <clap/ext/draft/webview.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <sys/stat.h>
#include <unistd.h>

// The host's timer calls OnIdle()
iplug::Timer* iplug::Timer::Create (ITimerFunction, uint32_t) { return nullptr; }

namespace wclap_iplug
{
namespace
{
using namespace iplug;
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

private:
    std::array<T, capacity> items {};
    std::atomic<size_t> writeIndex { 0 }, readIndex { 0 };
};

void copyText (char* destination, size_t size, const char* text)
{
    std::strncpy (destination, text, size - 1);
    destination[size - 1] = 0;
}

/** Also right with -ffast-math. */
bool isFinite (double value)
{
    uint64_t bits = 0;
    std::memcpy (&bits, &value, sizeof (bits));
    return (bits & 0x7ff0000000000000ull) != 0x7ff0000000000000ull;
}

bool isNormalized (const IParam& p) { return p.Type() == IParam::kTypeDouble; }
double toClap (const IParam& p) { return isNormalized (p) ? p.GetNormalized() : p.Value(); }

//==============================================================================
/** The files that came from the page or a session. Several instances share the module's file system, and two of them can have
    different files of one name: before a plugin reads its files, its own are put there. */
class Files
{
public:
    ~Files()
    {
        for (const auto& [path, contents] : files)
            if (const auto owner = owners().find (path); owner != owners().end() && owner->second == this)
            {
                unlink (path.c_str());
                owners().erase (owner);
            }
    }

    static bool isAllowed (const std::string& path)
    {
        const std::string root = IPlugWebClap::kFileFolder;
        return path.size() > root.size() && path.compare (0, root.size(), root) == 0 && path.back() != '/' && path.size() < 1024
            && (path + "/").find ("/../") == std::string::npos && (path + "/").find ("/./") == std::string::npos && path.find ('\0') == std::string::npos;
    }

    void set (const std::string& path, const uint8_t* data, size_t size)
    {
        files[path].assign (data, data + size);
        owners().erase (path);
    }

    using Map = std::map<std::string, std::vector<uint8_t>>;

    /** These instead of all others, which are returned. */
    Map replace (Map wanted)
    {
        for (const auto& [path, contents] : files)
        {
            const auto same = wanted.find (path);
            if (same != wanted.end() && same->second == contents)
                continue;
            if (const auto owner = owners().find (path); owner != owners().end() && owner->second == this)
            {
                unlink (path.c_str());
                owners().erase (owner);
            }
        }
        for (const auto& [path, contents] : wanted)
            if (const auto before = files.find (path); before == files.end() || before->second != contents)
                owners().erase (path);
        return std::exchange (files, std::move (wanted));
    }

    void mount()
    {
        for (const auto& [path, contents] : files)
        {
            auto& owner = owners()[path];
            if (owner == this)
                continue;
            for (auto slash = path.find ('/', 1); slash != std::string::npos; slash = path.find ('/', slash + 1))
                mkdir (path.substr (0, slash).c_str(), 0777);
            if (auto* f = std::fopen (path.c_str(), "wb"))
            {
                std::fwrite (contents.data(), 1, contents.size(), f);
                std::fclose (f);
                owner = this;
            }
        }
    }

    Map files;

private:
    static std::map<std::string, const Files*>& owners()
    {
        static std::map<std::string, const Files*> map;
        return map;
    }
};

constexpr char stateMark[] = "WCLAPFIL";

//==============================================================================
class PluginClap : private WebClapLink
{
public:
    explicit PluginClap (const clap_host_t* h);

    ~PluginClap() override
    {
        if (timerId != CLAP_INVALID_ID)
            hostTimer->unregister_timer (host, timerId);
    }

    const clap_plugin_t* get() const { return &clap; }

private:
    struct PageEvent
    {
        enum Type { begin, value, end } type;
        int index;
        double newValue;
        uint32_t pageState = 0; // see ReadReceipts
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
    bool saveState (const clap_ostream_t& stream);
    bool loadState (const clap_istream_t& stream);
    bool receive (const void* data, size_t size);
    void sendSnapshot (bool withFiles);
    /** A page shows a state that arrives after the user's change there: it hears of its own value then. One of an older version says
        nothing when it has read a state: with that, for a second. Main thread */
    bool pageMayMissValue() const { return receipts.anyOnTheWay() || (! receipts.areGiven() && std::chrono::steady_clock::now() < echoUntil); }
    void updateBuses();
    void endPageGestures()
    {
        pageNotes.releaseAll();
        if (heldByPage.empty())
            return;
        for (const auto index : heldByPage)
            pageEvents.push ({ PageEvent::end, index, 0.0 });
        heldByPage.clear();
        if (hostParams != nullptr)
            hostParams->request_flush (host);
    }
    void send (const protocol::Writer& w)
    {
        if (hostWebview != nullptr && pageOpen)
            hostWebview->send (host, w.bytes.data(), (uint32_t) w.bytes.size());
    }
    void setDirty()
    {
        if (hostState != nullptr)
            hostState->mark_dirty (host);
    }

    // the plugin's messages for its controls. While it loads a state or answers the page nothing goes out: the page's own
    // plugin does the same at that moment
    void controlValue (int ctrlTag, double value) override
    {
        protocol::Writer w (frames::controlValue);
        w.put (&ctrlTag, 4);
        w.f64 (value);
        sendUnlessMuted (w);
    }
    void controlMessage (int ctrlTag, int msgTag, int size, const void* data) override
    {
        protocol::Writer w (frames::controlMessage);
        w.put (&ctrlTag, 4);
        w.put (&msgTag, 4);
        w.put (data, (size_t) size);
        sendUnlessMuted (w);
    }
    void message (int msgTag, int size, const void* data) override
    {
        protocol::Writer w (frames::message);
        w.put (&msgTag, 4);
        w.put (data, (size_t) size);
        sendUnlessMuted (w);
    }
    void sendUnlessMuted (const protocol::Writer& w)
    {
        if (! muted)
            send (w);
    }

    // audio thread
    clap_process_status process (const clap_process_t& process);
    void setTime (const clap_process_t& process);
    bool midiToHost (const IMidiMsg& msg) override
    {
        if (outEvents == nullptr)
            return false;
        clap_event_midi_t out {};
        out.header = { sizeof (out), (uint32_t) std::max (0, msg.mOffset), CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI, CLAP_EVENT_IS_LIVE };
        out.data[0] = msg.mStatus;
        out.data[1] = msg.mData1;
        out.data[2] = msg.mData2;
        return outEvents->try_push (outEvents, &out.header);
    }

    // audio thread while active, main thread otherwise
    void readEvents (const clap_input_events_t& events, bool withNotes);
    void exchangeEvents (const clap_output_events_t* events, uint32_t lastFrame);
    /** Any thread. Also after a flush: without audio no block would bring the host's values to the page. */
    void requestMainThread()
    {
        if (timerId == CLAP_INVALID_ID && ! callbackPending.exchange (true))
            host->request_callback (host);
    }

    clap_plugin_t clap {};
    const clap_host_t* host;
    const clap_host_params_t* hostParams = nullptr;
    const clap_host_state_t* hostState = nullptr;
    const clap_host_gui_t* hostGui = nullptr;
    const clap_host_webview_t* hostWebview = nullptr;
    const clap_host_latency_t* hostLatency = nullptr;
    const clap_host_tail_t* hostTail = nullptr;
    const clap_host_timer_support_t* hostTimer = nullptr;

    Files files;
    std::unique_ptr<IPlugWebClap> plugin;
    std::unique_ptr<protocol::TellPage[]> tellPage;
    int numParameters = 0;
    struct Bus
    {
        char name[CLAP_NAME_SIZE] {};
        uint32_t numChannels = 0;
    };
    std::vector<Bus> buses[2]; // [isInput]
    std::vector<float*> channels[2]; // audio thread

    // audio thread
    const clap_output_events_t* outEvents = nullptr;
    int lastTail = 0;

    // between the threads
    Ring<PageEvent, 1024> pageEvents; // main -> audio
    juce::webclap::PageNotes pageNotes; // main -> audio
    std::atomic<bool> anyForPage { false }, callbackPending { false };
    protocol::ReadReceipts receipts;
    std::chrono::steady_clock::time_point echoUntil {}; // main thread
    std::atomic<bool> pageOpen { false }; // written on the main thread

    // main thread
    std::vector<int> heldByPage;
    clap_id timerId = CLAP_INVALID_ID;
    uint32_t width = PLUG_WIDTH, height = PLUG_HEIGHT;
    int latency = 0, askedLatency = 0; // what the host knows, and what it was last asked to restart for
    bool active = false, muted = false;

    friend struct Extensions;
};

//==============================================================================
struct Extensions
{
    static PluginClap& self (const clap_plugin_t* p) { return PluginClap::self (p); }
    static const IParam* param (const clap_plugin_t* p, clap_id id) { return id < (clap_id) self (p).numParameters ? self (p).plugin->GetParam ((int) id) : nullptr; }

    static constexpr clap_plugin_params_t params {
        [] (const clap_plugin_t* p) { return (uint32_t) self (p).numParameters; },
        [] (const clap_plugin_t* p, uint32_t index, clap_param_info_t* info)
        {
            const auto* pParam = param (p, index);
            if (pParam == nullptr)
                return false;
            *info = {};
            info->id = index;
            info->flags = (pParam->GetCanAutomate() ? CLAP_PARAM_IS_AUTOMATABLE : 0u) | (isNormalized (*pParam) ? 0u : CLAP_PARAM_IS_STEPPED);
            info->min_value = isNormalized (*pParam) ? 0.0 : pParam->GetMin();
            info->max_value = isNormalized (*pParam) ? 1.0 : pParam->GetMax();
            info->default_value = pParam->GetDefault (isNormalized (*pParam));
            copyText (info->name, CLAP_NAME_SIZE, pParam->GetName());
            copyText (info->module, CLAP_PATH_SIZE, pParam->GetGroup());
            return true;
        },
        [] (const clap_plugin_t* p, clap_id id, double* value)
        {
            const auto* pParam = param (p, id);
            if (pParam == nullptr)
                return false;
            *value = toClap (*pParam);
            return true;
        },
        [] (const clap_plugin_t* p, clap_id id, double value, char* text, uint32_t size)
        {
            const auto* pParam = param (p, id);
            if (pParam == nullptr || size == 0)
                return false;
            const auto plain = isNormalized (*pParam) ? pParam->FromNormalized (value) : pParam->Constrain (value);
            WDL_String str;
            pParam->GetDisplay (plain, false, str);
            if (CStringHasContents (pParam->GetLabel()) && ! CStringHasContents (pParam->GetDisplayText (plain)))
            {
                str.Append (" ");
                str.Append (pParam->GetLabel());
            }
            copyText (text, size, str.Get());
            return true;
        },
        [] (const clap_plugin_t* p, clap_id id, const char* text, double* value)
        {
            const auto* pParam = param (p, id);
            if (pParam == nullptr)
                return false;
            const auto plain = pParam->StringToValue (text);
            *value = isNormalized (*pParam) ? pParam->ToNormalized (plain) : plain;
            return isFinite (*value);
        },
        [] (const clap_plugin_t* p, const clap_input_events_t* in, const clap_output_events_t* out)
        {
            if (in != nullptr)
                self (p).readEvents (*in, false);
            self (p).exchangeEvents (out, 0);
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
            const auto& others = self (p).buses[! isInput];
            *info = {};
            info->id = index;
            copyText (info->name, CLAP_NAME_SIZE, bus.name);
            info->flags = index == 0 ? CLAP_AUDIO_PORT_IS_MAIN : 0u;
            info->channel_count = bus.numChannels;
            info->port_type = bus.numChannels == 1 ? CLAP_PORT_MONO : bus.numChannels == 2 ? CLAP_PORT_STEREO : nullptr;
            // iPlug2 copies its inputs before the plugin writes: in and out can be one buffer
            info->in_place_pair = index < others.size() && others[index].numChannels == bus.numChannels ? index : CLAP_INVALID_ID;
            return true;
        }
    };

    static constexpr clap_plugin_note_ports_t notePorts {
        [] (const clap_plugin_t*, bool isInput) { return (uint32_t) (isInput ? PLUG_DOES_MIDI_IN : PLUG_DOES_MIDI_OUT); },
        [] (const clap_plugin_t*, uint32_t index, bool isInput, clap_note_port_info_t* info)
        {
            if (index != 0 || ! (isInput ? PLUG_DOES_MIDI_IN : PLUG_DOES_MIDI_OUT))
                return false;
            *info = {};
            info->supported_dialects = info->preferred_dialect = CLAP_NOTE_DIALECT_MIDI;
            copyText (info->name, CLAP_NAME_SIZE, isInput ? "MIDI Input" : "MIDI Output");
            return true;
        }
    };

    static constexpr clap_plugin_latency_t latency { [] (const clap_plugin_t* p) { return (uint32_t) std::max (0, self (p).plugin->GetLatency()); } };
    static constexpr clap_plugin_tail_t tail {
        [] (const clap_plugin_t* p) { return (uint32_t) std::max (0, self (p).plugin->GetTailSize()); } // iPlug2: INT_MAX is infinite, as in CLAP
    };
    static constexpr clap_plugin_timer_support_t timer { [] (const clap_plugin_t* p, clap_id) { self (p).runMainThread(); } };

#if PLUG_HAS_UI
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
        [] (const clap_plugin_t*, clap_gui_resize_hints_t* hints)
        {
            *hints = {};
            hints->can_resize_horizontally = hints->can_resize_vertically = true;
#if ! PLUG_HOST_RESIZE
            hints->preserve_aspect_ratio = true;
            hints->aspect_ratio_width = PLUG_WIDTH;
            hints->aspect_ratio_height = PLUG_HEIGHT;
#endif
            return true;
        },
        [] (const clap_plugin_t*, uint32_t* width, uint32_t* height)
        {
#if PLUG_HOST_RESIZE
            *width = std::clamp<uint32_t> (*width, PLUG_MIN_WIDTH, PLUG_MAX_WIDTH);
            *height = std::clamp<uint32_t> (*height, PLUG_MIN_HEIGHT, PLUG_MAX_HEIGHT);
#else
            const auto scale = std::max (0.5, std::min ((double) *width / PLUG_WIDTH, (double) *height / PLUG_HEIGHT));
            *width = (uint32_t) std::lround (PLUG_WIDTH * scale);
            *height = (uint32_t) std::lround (PLUG_HEIGHT * scale);
#endif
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
#endif
};

//==============================================================================
PluginClap::PluginClap (const clap_host_t* h) : host (h)
{
    clap.desc = getDescriptor();
    clap.plugin_data = this;
    clap.init = [] (const clap_plugin_t* p) { return self (p).init(); };
    clap.destroy = [] (const clap_plugin_t* p) { delete &self (p); };
    clap.activate = [] (const clap_plugin_t* p, double rate, uint32_t, uint32_t maxFrames)
    {
        auto& s = self (p);
        WebClapAccess { *s.plugin }.prepare (rate, (int) maxFrames);
        s.plugin->OnActivate (true);
        s.plugin->OnParamReset (kReset);
        s.plugin->OnReset();
        if (s.plugin->GetLatency() != s.latency && s.hostLatency != nullptr)
            s.hostLatency->changed (s.host);
        s.latency = s.askedLatency = s.plugin->GetLatency();
        s.lastTail = s.plugin->GetTailSize();
        s.active = true;
        return true;
    };
    clap.deactivate = [] (const clap_plugin_t* p)
    {
        self (p).active = false;
        self (p).plugin->OnActivate (false);
    };
    clap.start_processing = [] (const clap_plugin_t*) { return true; };
    clap.stop_processing = [] (const clap_plugin_t*) {};
    clap.reset = [] (const clap_plugin_t* p) { self (p).plugin->OnHostReset(); };
    clap.process = [] (const clap_plugin_t* p, const clap_process_t* process) { return self (p).process (*process); };
    clap.get_extension = [] (const clap_plugin_t* p, const char* id) { return self (p).getExtension (id); };
    clap.on_main_thread = [] (const clap_plugin_t* p)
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
    findHost (hostTail, CLAP_EXT_TAIL);
    findHost (hostTimer, CLAP_EXT_TIMER_SUPPORT);

    plugin.reset (MakePlug (InstanceInfo { this }));
    plugin->SetHost (host->name != nullptr ? host->name : "", 0);
    numParameters = plugin->NParams();
    tellPage = std::make_unique<protocol::TellPage[]> ((size_t) numParameters);
    updateBuses();

    if (hostTimer == nullptr || ! hostTimer->register_timer (host, 16, &timerId))
        timerId = CLAP_INVALID_ID; // process asks for on_main_thread instead
    return true;
}

/** The plugin's arrangement with the most channels. */
void PluginClap::updateBuses()
{
    const IOConfig* best = nullptr;
    const auto count = [] (const IOConfig& c) { return c.GetTotalNChannels (ERoute::kInput) + c.GetTotalNChannels (ERoute::kOutput); };
    for (int i = 0; i < plugin->NIOConfigs(); ++i)
        if (const auto* c = plugin->GetIOConfig (i); best == nullptr || count (*c) > count (*best))
            best = c;
    for (const auto direction : { ERoute::kInput, ERoute::kOutput })
    {
        auto& list = buses[direction == ERoute::kInput];
        const auto num = best == nullptr ? 0 : best->NBuses (direction);
        for (int i = 0; i < num; ++i)
        {
            Bus bus;
            WDL_String name;
            plugin->GetBusName (direction, i, num, name);
            copyText (bus.name, CLAP_NAME_SIZE, name.Get());
            bus.numChannels = (uint32_t) std::abs (best->NChansOnBusSAFE (direction, i));
            list.push_back (bus);
        }
        channels[direction == ERoute::kInput].resize ((size_t) plugin->MaxNChannels (direction));
    }
}

//==============================================================================
void PluginClap::setTime (const clap_process_t& process)
{
    ITimeInfo info;
    if (const auto* t = process.transport)
    {
        constexpr auto beat = (double) CLAP_BEATTIME_FACTOR;
        if ((t->flags & CLAP_TRANSPORT_HAS_TEMPO) != 0)
            info.mTempo = t->tempo;
        if ((t->flags & CLAP_TRANSPORT_HAS_SECONDS_TIMELINE) != 0)
            info.mSamplePos = plugin->GetSampleRate() * (double) t->song_pos_seconds / (double) CLAP_SECTIME_FACTOR;
        if ((t->flags & CLAP_TRANSPORT_HAS_BEATS_TIMELINE) != 0)
        {
            info.mPPQPos = (double) t->song_pos_beats / beat;
            info.mLastBar = (double) t->bar_start / beat;
            info.mCycleStart = (double) t->loop_start_beats / beat;
            info.mCycleEnd = (double) t->loop_end_beats / beat;
        }
        if ((t->flags & CLAP_TRANSPORT_HAS_TIME_SIGNATURE) != 0)
        {
            info.mNumerator = t->tsig_num;
            info.mDenominator = t->tsig_denom;
        }
        info.mTransportIsRunning = (t->flags & CLAP_TRANSPORT_IS_PLAYING) != 0;
        info.mTransportLoopEnabled = (t->flags & CLAP_TRANSPORT_IS_LOOP_ACTIVE) != 0;
    }
    WebClapAccess { *plugin }.setTime (info);
}

clap_process_status PluginClap::process (const clap_process_t& process)
{
    outEvents = process.out_events;
    setTime (process);
    for (juce::webclap::PageNotes::Message note; pageNotes.pop (note);)
        plugin->ProcessMidiMsg (IMidiMsg (0, note.data[0], note.data[1], note.data[2]));
    if (process.in_events != nullptr)
        readEvents (*process.in_events, true);

    const auto frames = process.frames_count;
    if (frames > 0)
    {
        const auto collect = [] (const clap_audio_buffer_t* buffers, uint32_t count, std::vector<float*>& list)
        {
            size_t num = 0;
            for (uint32_t i = 0; i < count; ++i)
                for (uint32_t ch = 0; ch < buffers[i].channel_count && num < list.size(); ++ch)
                    list[num++] = buffers[i].data32[ch];
            return (int) num;
        };
        const auto numIn = collect (process.audio_inputs, process.audio_inputs_count, channels[1]);
        const auto numOut = collect (process.audio_outputs, process.audio_outputs_count, channels[0]);
        WebClapAccess { *plugin }.process (channels[1].data(), numIn, channels[0].data(), numOut, (int) frames);
    }
    exchangeEvents (process.out_events, frames > 0 ? frames - 1 : 0);
    outEvents = nullptr;

    if (const auto tail = plugin->GetTailSize(); tail != lastTail)
    {
        lastTail = tail;
        if (hostTail != nullptr)
            hostTail->changed (host);
    }
    requestMainThread();
    return CLAP_PROCESS_CONTINUE;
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
            if (event.param_id >= (clap_id) numParameters || ! isFinite (event.value))
                continue;
            const auto index = (int) event.param_id;
            auto& p = *plugin->GetParam (index);
            isNormalized (p) ? p.SetNormalized (std::clamp (event.value, 0.0, 1.0)) : p.Set (event.value);
            plugin->OnParamChange (index, kHost, (int) header->time);
            tellPage[(size_t) index] = true;
            anyForPage = true;
        }
        else if (withNotes && header->type == CLAP_EVENT_MIDI)
        {
            const auto* data = reinterpret_cast<const clap_event_midi_t*> (header)->data;
            plugin->ProcessMidiMsg (IMidiMsg ((int) header->time, data[0], data[1], data[2]));
        }
        else if (withNotes && (header->type == CLAP_EVENT_NOTE_ON || header->type == CLAP_EVENT_NOTE_OFF))
        {
            // Hosts send these although only MIDI is announced
            const auto& event = *reinterpret_cast<const clap_event_note_t*> (header);
            const auto isOn = header->type == CLAP_EVENT_NOTE_ON;
            plugin->ProcessMidiMsg (IMidiMsg ((int) header->time, (uint8_t) ((isOn ? 0x90 : 0x80) | (event.channel & 0x0f)),
                                              (uint8_t) std::clamp ((int) event.key, 0, 127), (uint8_t) std::clamp ((int) (event.velocity * 127 + 0.5), 0, 127)));
        }
    }
}

void PluginClap::exchangeEvents (const clap_output_events_t* events, uint32_t lastFrame)
{
    const auto push = [&] (const clap_event_header_t& header)
    {
        if (events != nullptr)
            events->try_push (events, &header);
    };

    for (PageEvent e; pageEvents.pop (e);)
    {
        if (e.type == PageEvent::value)
        {
            auto& p = *plugin->GetParam (e.index);
            p.SetNormalized (e.newValue);
            plugin->OnParamChange (e.index, kUI);
            clap_event_param_value_t event {};
            event.header = { sizeof (event), lastFrame, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, CLAP_EVENT_IS_LIVE };
            event.param_id = (clap_id) e.index;
            event.note_id = event.port_index = event.channel = event.key = -1;
            event.value = toClap (p);
            push (event.header);
            if (receipts.hasSentMore (e.pageState))
            {
                tellPage[(size_t) e.index].sendBack();
                anyForPage = true;
            }
            continue;
        }
        clap_event_param_gesture_t event {};
        event.header = { sizeof (event), lastFrame, CLAP_CORE_EVENT_SPACE_ID,
                         (uint16_t) (e.type == PageEvent::begin ? CLAP_EVENT_PARAM_GESTURE_BEGIN : CLAP_EVENT_PARAM_GESTURE_END), CLAP_EVENT_IS_LIVE };
        event.param_id = (clap_id) e.index;
        push (event.header);
    }
}

//==============================================================================
void PluginClap::runMainThread()
{
    if (plugin->GetLatency() != latency)
    {
        if (active)
        {
            if (plugin->GetLatency() != askedLatency) // once: the host may take its time
                host->request_restart (host); // activate reports it
            askedLatency = plugin->GetLatency();
        }
        else
        {
            latency = askedLatency = plugin->GetLatency();
            if (hostLatency != nullptr)
                hostLatency->changed (host);
        }
    }

    WebClapAccess { *plugin }.idle();
    if (! pageOpen)
        return;

    if (anyForPage.exchange (false))
        for (int i = 0; i < numParameters; ++i)
            if (uint8_t flags = 0; tellPage[(size_t) i].take (flags))
            {
                protocol::Writer w (protocol::param, flags);
                w.u32 ((uint32_t) i);
                w.f64 (plugin->GetParam (i)->GetNormalized());
                send (w);
            }
}

bool PluginClap::saveState (const clap_ostream_t& stream)
{
    IByteChunk chunk;
    if (! plugin->SerializeState (chunk))
        return false;
    protocol::Writer w (0);
    w.bytes.assign (chunk.GetData(), chunk.GetData() + chunk.Size());

    std::vector<std::string> wanted;
    plugin->ListSessionFiles (wanted);
    std::sort (wanted.begin(), wanted.end());
    wanted.erase (std::unique (wanted.begin(), wanted.end()), wanted.end());
    uint32_t count = 0;
    for (const auto& path : wanted)
        if (const auto file = files.files.find (path); file != files.files.end())
        {
            ++count;
            w.u32 ((uint32_t) path.size());
            w.put (path.data(), path.size());
            w.u32 ((uint32_t) file->second.size());
            w.put (file->second.data(), file->second.size());
        }
    if (count > 0) // otherwise it is exactly the plugin's own
    {
        w.u32 (count);
        w.u32 ((uint32_t) chunk.Size());
        w.put (stateMark, 8);
    }

    for (size_t done = 0; done < w.bytes.size();)
    {
        const auto written = stream.write (&stream, w.bytes.data() + done, w.bytes.size() - done);
        if (written <= 0)
            return false;
        done += (size_t) written;
    }
    return true;
}

bool PluginClap::loadState (const clap_istream_t& stream)
{
    std::vector<uint8_t> all, block (65536);
    for (;;)
    {
        const auto size = stream.read (&stream, block.data(), block.size());
        if (size < 0)
            return false;
        if (size == 0)
            break;
        all.insert (all.end(), block.begin(), block.begin() + (std::ptrdiff_t) size);
    }

    Files::Map found;
    auto own = all.size();
    if (all.size() >= 16 && std::memcmp (all.data() + all.size() - 8, stateMark, 8) == 0)
    {
        protocol::Reader end (all.data() + all.size() - 16, 8);
        auto count = end.get<uint32_t>();
        own = end.get<uint32_t>();
        if (own > all.size() - 16)
            return false;
        protocol::Reader r (all.data() + own, all.size() - 16 - own);
        for (; count > 0; --count)
        {
            const auto length = r.get<uint32_t>();
            if (! r.ok || ! r.has (length))
                return false;
            const std::string path (reinterpret_cast<const char*> (r.p), length);
            r.p += length;
            const auto size = r.get<uint32_t>();
            if (! r.ok || ! r.has (size) || ! Files::isAllowed (path))
                return false;
            found[path].assign (r.p, r.p + size);
            r.p += size;
        }
    }

    // What the session doesn't name is forgotten, here and in the page: otherwise every file ever chosen would stay in memory
    auto previous = files.replace (std::move (found));
    files.mount();
    IByteChunk chunk;
    chunk.PutBytes (all.data(), (int) own);
    muted = true;
    bool ok = false;
    try
    {
        ok = plugin->UnserializeState (chunk, 0) >= 0;
        if (ok)
            plugin->OnRestoreState();
    }
    catch (const std::exception& e) // a damaged state
    {
        std::fprintf (stderr, "state: %s\n", e.what());
    }
    muted = false;
    if (! ok) // the plugin still has its old files
    {
        files.replace (std::move (previous));
        files.mount();
    }
    for (int i = 0; i < numParameters; ++i)
        if (auto& p = *plugin->GetParam (i); ! isFinite (p.Value()))
        {
            p.SetToDefault();
            plugin->OnParamChange (i, kPresetRecall);
        }

    if (hostParams != nullptr)
        hostParams->rescan (host, CLAP_PARAM_RESCAN_VALUES | CLAP_PARAM_RESCAN_TEXT);
    if (pageOpen)
    {
        echoUntil = std::chrono::steady_clock::now() + std::chrono::seconds (1);
        sendSnapshot (true);
    }
    return ok;
}

void PluginClap::sendSnapshot (bool withFiles)
{
    receipts.sending();
    if (withFiles)
        for (const auto& [path, contents] : files.files)
            send (frames::makeFile (path, contents.data(), contents.size()));

    IByteChunk chunk;
    plugin->SerializeState (chunk);
    protocol::Writer w (protocol::snapshot);
    w.u32 ((uint32_t) numParameters);
    for (int i = 0; i < numParameters; ++i)
    {
        tellPage[(size_t) i] = false;
        w.u32 ((uint32_t) i);
        w.f64 (plugin->GetParam (i)->GetNormalized());
    }
    w.u32 ((uint32_t) chunk.Size());
    w.put (chunk.GetData(), (size_t) chunk.Size());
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

    switch (type)
    {
        case protocol::hello:
            endPageGestures(); // of a page that is gone
            pageOpen = true;
            receipts.opened (r.get<uint32_t>());
            sendSnapshot (true);
            return true;

        case protocol::param:
        case protocol::gesture:
        {
            const auto index = (int) r.get<uint32_t>();
            PageEvent event { PageEvent::value, index, 0.0 };
            if (type == protocol::param)
                event.newValue = r.get<double>();
            else
                event.type = r.get<uint8_t>() != 0 ? PageEvent::begin : PageEvent::end;
            if (r.ok && index >= 0 && index < numParameters && isFinite (event.newValue))
            {
                event.newValue = std::clamp (event.newValue, 0.0, 1.0);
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

        case frames::message:
        {
            const auto msgTag = r.get<int32_t>(), ctrlTag = r.get<int32_t>();
            if (! r.ok)
                return false;
            files.mount();
            std::vector<uint8_t> copy (r.p, r.end); // aligned
            copy.push_back (0); // plugins send texts without their end
            muted = true;
            plugin->OnMessage (msgTag, ctrlTag, (int) copy.size() - 1, copy.data());
            muted = false;
            setDirty();
            break;
        }

        case frames::file:
            if (std::string path; frames::readFile (r, path) && Files::isAllowed (path))
                files.set (path, r.p, (size_t) (r.end - r.p));
            break;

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
            if (r.has (3))
                pageNotes.push (r.p, 3);
            break;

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
    if (is (CLAP_EXT_NOTE_PORTS))    return PLUG_DOES_MIDI_IN || PLUG_DOES_MIDI_OUT ? &Extensions::notePorts : nullptr;
    if (is (CLAP_EXT_TIMER_SUPPORT)) return &Extensions::timer;
    if (is (CLAP_EXT_LATENCY))       return &Extensions::latency;
    if (is (CLAP_EXT_TAIL))          return &Extensions::tail;
#if PLUG_HAS_UI
    if (is (CLAP_EXT_WEBVIEW))       return &Extensions::webview;
    if (is (CLAP_EXT_GUI))           return &Extensions::gui;
#endif
    return nullptr;
}

//==============================================================================
#ifndef CLAP_FEATURES
 #if PLUG_TYPE == 0
  #define CLAP_FEATURES CLAP_PLUGIN_FEATURE_AUDIO_EFFECT
 #elif PLUG_TYPE == 1
  #define CLAP_FEATURES CLAP_PLUGIN_FEATURE_INSTRUMENT
 #else
  #define CLAP_FEATURES CLAP_PLUGIN_FEATURE_NOTE_EFFECT
 #endif
#endif
#ifndef CLAP_MANUAL_URL
 #define CLAP_MANUAL_URL ""
#endif
#ifndef CLAP_SUPPORT_URL
 #define CLAP_SUPPORT_URL ""
#endif
#ifndef CLAP_DESCRIPTION
 #define CLAP_DESCRIPTION ""
#endif
constexpr char pluginId[] = BUNDLE_DOMAIN "." BUNDLE_MFR "." BUNDLE_NAME;

const clap_plugin_descriptor_t* getDescriptor()
{
    static const char* const features[] = { CLAP_FEATURES, nullptr };
    static const clap_plugin_descriptor_t descriptor { CLAP_VERSION, pluginId, PLUG_NAME, PLUG_MFR, PLUG_URL_STR,
                                                       CLAP_MANUAL_URL, CLAP_SUPPORT_URL, PLUG_VERSION_STR, CLAP_DESCRIPTION, features };
    return &descriptor;
}

const clap_plugin_factory_t factory {
    [] (const clap_plugin_factory_t*) { return 1u; },
    [] (const clap_plugin_factory_t*, uint32_t index) { return index == 0 ? getDescriptor() : nullptr; },
    [] (const clap_plugin_factory_t*, const clap_host_t* host, const char* id) -> const clap_plugin_t*
    {
        return std::strcmp (id, pluginId) == 0 ? (new PluginClap (host))->get() : nullptr;
    }
};
} // namespace
} // namespace wclap_iplug

extern "C" const clap_plugin_entry_t clap_entry {
    CLAP_VERSION,
    [] (const char*) { return true; },
    [] {},
    [] (const char* id) -> const void* { return std::strcmp (id, CLAP_PLUGIN_FACTORY_ID) == 0 ? &wclap_iplug::factory : nullptr; }
};
