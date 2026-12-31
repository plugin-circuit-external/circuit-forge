// A NIH-plug plugin as a WCLAP with its editor in a web page. NIH-plug's own CLAP wrapper stays as it is and does
// everything a host asks for: parameters, state, ports, latency. This file stands between the two:
//
//   - clap.webview/3 and clap.gui show the page (editor.cpp: the same plugin with its real editor, without audio),
//   - the page's parameter changes reach NIH-plug as events of the host, and the host as events of the plugin,
//   - what the host changes goes to the page,
//   - values that aren't numbers, damaged states and missing audio ports don't get to the plugin.
//
// With WCLAP_RUST=1 it does the same for a Rust plugin that brings its own CLAP (circuit-forge-rust.cmake, docs/rust-clap.md).
//
// The Rust side of the page is rust/wclap_page/src/module.rs. Threads: parameter changes go through a queue to the audio
// thread, everything else happens on the main thread. Nothing here allocates, locks or waits on the audio thread.

#include "../wclap_juce/protocol.h"

#include <clap/clap.h>
#include <clap/ext/draft/webview.h>
#include <pthread.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

extern "C"
{
#if WCLAP_RUST
struct WclapRustPage;
const clap_plugin_entry_t* wclap_rust_clap_entry(); // export_plugin!() in the port
WclapRustPage* wclap_rust_page_new (const clap_plugin_t* plugin); // null: no editor
void wclap_rust_page_size (const WclapRustPage* page, uint32_t* width, uint32_t* height);
void wclap_rust_page_open (const WclapRustPage* page, struct WclapNihLink* link);
void wclap_rust_page_close (void* session);
void wclap_rust_page_free (WclapRustPage* page);
#else
const clap_plugin_entry_t* nih_plug_clap_entry(); // nih_export_clap!(), renamed by patches/rust/nih_plug.patch
#endif

// rust/wclap_page/src/module.rs
struct WclapNihLink
{
    void* context;
    void (*send) (void* context, uint8_t type, const uint8_t* payload, size_t size);
    void (*markDirty) (void* context);
    void* session;
};
void wclap_nih_page_send_files (const void* session);
void wclap_nih_page_opened (const void* session);
void wclap_nih_page_state_loaded (const void* session);
void wclap_nih_page_update (const void* session);
void wclap_nih_page_receive (const void* session, uint8_t type, const uint8_t* payload, size_t size);
}

namespace wclap_nih
{
namespace
{
const clap_plugin_entry_t& innerEntry()
{
#if WCLAP_RUST
    return *wclap_rust_clap_entry();
#else
    return *nih_plug_clap_entry();
#endif
}

namespace protocol = juce::webclap::protocol;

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

    /** For discardOld(): the items pushed so far, and the ones taken out, both also after an overflow of size_t */
    size_t numPushed() const { return writeIndex.load (std::memory_order_acquire); }
    size_t numPopped() const { return readIndex.load (std::memory_order_relaxed); }

private:
    std::array<T, capacity> items {};
    std::atomic<size_t> writeIndex { 0 }, readIndex { 0 };
};

/** Also right with -ffast-math, where the compiler may take std::isnan() for always false. */
bool isNan (double value)
{
    uint64_t bits = 0;
    std::memcpy (&bits, &value, sizeof (bits));
    return (bits & 0x7fffffffffffffffull) > 0x7ff0000000000000ull;
}

void copyText (char* destination, size_t size, const char* text)
{
    std::strncpy (destination, text, size - 1);
    destination[size - 1] = 0;
}

constexpr uint32_t maxPorts = 32;
constexpr size_t maxPageEvents = 1024; // a preset of several hundred parameters at once

class Wrapper
{
public:
    Wrapper (const clap_plugin_factory_t& factory, const clap_host_t* h, const char* id) : host (h), mainThread (pthread_self())
    {
        innerHost = *h;
        innerHost.host_data = this;
        innerHost.get_extension = [] (const clap_host_t* p, const char* name) { return fromHost (p).getHostExtension (name); };
        innerHost.request_restart = [] (const clap_host_t* p) { fromHost (p).host->request_restart (fromHost (p).host); };
        innerHost.request_process = [] (const clap_host_t* p) { fromHost (p).host->request_process (fromHost (p).host); };
        innerHost.request_callback = [] (const clap_host_t* p)
        {
            fromHost (p).innerCallback = true;
            fromHost (p).requestCallback();
        };

        inner = factory.create_plugin (&factory, &innerHost, id);
        if (inner == nullptr)
            return;

        plugin.desc = inner->desc;
        plugin.plugin_data = this;
        plugin.init = [] (const clap_plugin_t* p) { return self (p).init(); };
        plugin.destroy = [] (const clap_plugin_t* p) { delete &self (p); };
        plugin.activate = [] (const clap_plugin_t* p, double rate, uint32_t minFrames, uint32_t maxFrames)
        {
            return self (p).inner->activate (self (p).inner, rate, minFrames, maxFrames);
        };
        plugin.deactivate = [] (const clap_plugin_t* p) { self (p).inner->deactivate (self (p).inner); };
        plugin.start_processing = [] (const clap_plugin_t* p) { return self (p).inner->start_processing (self (p).inner); };
        plugin.stop_processing = [] (const clap_plugin_t* p) { self (p).inner->stop_processing (self (p).inner); };
        plugin.reset = [] (const clap_plugin_t* p) { self (p).inner->reset (self (p).inner); };
        plugin.process = [] (const clap_plugin_t* p, const clap_process_t* process) { return self (p).process (*process); };
        plugin.get_extension = [] (const clap_plugin_t* p, const char* name) { return self (p).getExtension (name); };
        plugin.on_main_thread = [] (const clap_plugin_t* p) { self (p).onMainThread(); };
    }

    ~Wrapper()
    {
        if (inner == nullptr)
            return;
        heldByPage.clear(); // nobody is left to tell
        closePage();
        if (timerId != CLAP_INVALID_ID)
            hostTimer->unregister_timer (host, timerId);
        inner->destroy (inner);
#if WCLAP_RUST
        if (page != nullptr)
            wclap_rust_page_free (page);
#endif
    }

    const clap_plugin_t* get() const { return inner != nullptr ? &plugin : nullptr; }

private:
    struct PageEvent
    {
        enum Type { begin, value, quietValue, end } type; // quiet: the host isn't told
        uint32_t index;
        double newValue;
        uint32_t pageState = 0; // see ReadReceipts
    };

    struct Parameter
    {
        clap_id id = 0;
        double min = 0.0, max = 1.0;
        std::atomic<double> hostValue { 0.0 }; // the last one, for the page. NIH-plug's own value has the modulation in it
        protocol::TellPage tellPage;
    };

    static Wrapper& self (const clap_plugin_t* p) { return *static_cast<Wrapper*> (p->plugin_data); }
    static Wrapper& fromHost (const clap_host_t* p) { return *static_cast<Wrapper*> (p->host_data); }

    template <typename Extension>
    void findHost (const Extension*& wanted, const char* id) { wanted = static_cast<const Extension*> (host->get_extension (host, id)); }
    template <typename Extension>
    void findInner (const Extension*& wanted, const char* id) { wanted = static_cast<const Extension*> (inner->get_extension (inner, id)); }

    // main thread
    bool init();
    const void* getExtension (const char* id) const;
    const void* getHostExtension (const char* id) const;
    void onMainThread();
    void runMainThread();
    bool receive (const void* data, size_t size);
    bool loadState (const clap_istream_t& stream);
    bool loadState (const std::vector<uint8_t>& all, bool isFromPage);
    bool hasEditor() const
    {
#if WCLAP_RUST
        return page != nullptr;
#else
        return gui != nullptr;
#endif
    }
    void openPage();
    void closePage();
    void sendSnapshot();
    /** A page shows a state that arrives after the user's change there: it hears of its own value then. One of an older version says
        nothing when it has read a state: with that, for a second. Main thread */
    bool pageMayMissValue() const { return receipts.anyOnTheWay() || (! receipts.areGiven() && std::chrono::steady_clock::now() < echoUntil); }
    /** A bundle can have several plugins and one page for all of them. */
    void sendPluginId()
    {
        protocol::Writer w (protocol::pluginId);
        w.put (inner->desc->id, std::strlen (inner->desc->id));
        send (w);
    }
    void endPageGestures();
    void send (const protocol::Writer& w)
    {
        if (hostWebview != nullptr)
            hostWebview->send (host, w.bytes.data(), (uint32_t) w.bytes.size());
    }

    // audio thread while active, main thread otherwise
    clap_process_status process (const clap_process_t& process);
    void prepareEvents (const clap_input_events_t* events);
    void reportPageEvents (const clap_output_events_t* events, uint32_t frame);
    const clap_event_header_t* checked (const clap_event_header_t* header);

    // any thread
    Parameter* findParameter (clap_id id) const
    {
        const auto found = std::lower_bound (byId.begin(), byId.end(), id, [] (const Parameter* p, clap_id wanted) { return p->id < wanted; });
        return found != byId.end() && (*found)->id == id ? *found : nullptr;
    }
    void requestCallback()
    {
        if (! callbackPending.exchange (true))
            host->request_callback (host);
    }
    /** Without a timer. Also after a flush: without audio no block would bring the host's values to the page. */
    void requestPageUpdate()
    {
        if (timerId == CLAP_INVALID_ID && pageOpen)
            requestCallback();
    }

    clap_plugin_t plugin {};
    const clap_plugin_t* inner = nullptr;
    const clap_host_t* host;
    clap_host_t innerHost {};
    const pthread_t mainThread;
    const clap_host_params_t* hostParams = nullptr;
    const clap_host_state_t* hostState = nullptr;
    const clap_host_gui_t* hostGui = nullptr;
    const clap_host_webview_t* hostWebview = nullptr;
    const clap_host_timer_support_t* hostTimer = nullptr;
    const clap_plugin_params_t* params = nullptr;
    const clap_plugin_state_t* state = nullptr;
#if WCLAP_RUST
    WclapRustPage* page = nullptr;
    bool isLoading = false;
#else
    const clap_plugin_gui_t* gui = nullptr;
#endif

    std::unique_ptr<Parameter[]> parameters;
    uint32_t numParameters = 0;
    std::vector<Parameter*> byId; // sorted
    uint32_t numInputs = 0;

    // audio thread while active, main thread otherwise
    std::array<PageEvent, maxPageEvents> taken; // out of the queue for this block
    std::array<clap_event_param_value_t, maxPageEvents> takenValues;
    uint32_t numTaken = 0, numTakenValues = 0;
    const clap_input_events_t* hostEvents = nullptr;
    clap_input_events_t allEvents {};
    clap_audio_buffer_t inputs[maxPorts] {};

    // between the threads
    Ring<PageEvent, maxPageEvents> pageEvents; // main -> audio
    std::atomic<bool> anyForPage { false }, callbackPending { false }, innerCallback { false };
    std::atomic<bool> pageOpen { false }; // written on the main thread
    std::atomic<size_t> outdated { 0 };         // values of the page before this one are older than the state it sent
    std::atomic<bool> snapshotWanted { false }; // the plugin itself changed its values

    // main thread
    std::vector<uint32_t> heldByPage; // clap ids
    WclapNihLink link {};
    clap_id timerId = CLAP_INVALID_ID;
    uint32_t width = 0, height = 0;
    std::chrono::steady_clock::time_point lastPageUpdate, echoUntil;
    protocol::ReadReceipts receipts;

    friend struct Extensions;
};

//==============================================================================
struct Extensions
{
    static Wrapper& self (const clap_plugin_t* p) { return Wrapper::self (p); }
    static Wrapper& fromHost (const clap_host_t* p) { return Wrapper::fromHost (p); }

    template <typename Extension>
    static const Extension* find (const clap_plugin_t* p, const char* id)
    {
        return static_cast<const Extension*> (self (p).inner->get_extension (self (p).inner, id));
    }

    template <typename Extension>
    static const Extension* findHost (const clap_host_t* p, const char* id)
    {
        return static_cast<const Extension*> (fromHost (p).host->get_extension (fromHost (p).host, id));
    }

    // What the host gets. NIH-plug finds itself through the plugin's data, so its own tables can't be passed on
    static constexpr clap_plugin_params_t params {
        [] (const clap_plugin_t* p) { return self (p).numParameters; },
        [] (const clap_plugin_t* p, uint32_t index, clap_param_info_t* info)
        {
            return index < self (p).numParameters && self (p).params->get_info (self (p).inner, index, info);
        },
        [] (const clap_plugin_t* p, clap_id id, double* value) { return self (p).params->get_value (self (p).inner, id, value); },
        [] (const clap_plugin_t* p, clap_id id, double value, char* text, uint32_t size)
        {
            return size > 0 && ! isNan (value) && self (p).params->value_to_text (self (p).inner, id, value, text, size);
        },
        [] (const clap_plugin_t* p, clap_id id, const char* text, double* value)
        {
            return self (p).params->text_to_value (self (p).inner, id, text, value) && ! isNan (*value);
        },
        [] (const clap_plugin_t* p, const clap_input_events_t* in, const clap_output_events_t* out)
        {
            self (p).prepareEvents (in);
            self (p).params->flush (self (p).inner, &self (p).allEvents, out);
            self (p).reportPageEvents (out, 0);
            self (p).requestPageUpdate();
        }
    };

    static constexpr clap_plugin_state_t state {
        [] (const clap_plugin_t* p, const clap_ostream_t* stream) { return self (p).state->save (self (p).inner, stream); },
        [] (const clap_plugin_t* p, const clap_istream_t* stream) { return self (p).loadState (*stream); }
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
        [] (const clap_plugin_t* p) { self (p).closePage(); },
        [] (const clap_plugin_t*, double) { return false; },
        [] (const clap_plugin_t* p, uint32_t* width, uint32_t* height)
        {
            *width = self (p).width;
            *height = self (p).height;
            return true;
        },
        [] (const clap_plugin_t*) { return false; }, // as in NIH-plug
        [] (const clap_plugin_t*, clap_gui_resize_hints_t* hints)
        {
            *hints = {};
            return false;
        },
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

    static constexpr clap_plugin_audio_ports_t audioPorts {
        [] (const clap_plugin_t* p, bool isInput) { return find<clap_plugin_audio_ports_t> (p, CLAP_EXT_AUDIO_PORTS)->count (self (p).inner, isInput); },
        [] (const clap_plugin_t* p, uint32_t index, bool isInput, clap_audio_port_info_t* info)
        {
            return find<clap_plugin_audio_ports_t> (p, CLAP_EXT_AUDIO_PORTS)->get (self (p).inner, index, isInput, info);
        }
    };

    static constexpr clap_plugin_audio_ports_config_t audioPortsConfig {
        [] (const clap_plugin_t* p) { return find<clap_plugin_audio_ports_config_t> (p, CLAP_EXT_AUDIO_PORTS_CONFIG)->count (self (p).inner); },
        [] (const clap_plugin_t* p, uint32_t index, clap_audio_ports_config_t* config)
        {
            return find<clap_plugin_audio_ports_config_t> (p, CLAP_EXT_AUDIO_PORTS_CONFIG)->get (self (p).inner, index, config);
        },
        [] (const clap_plugin_t* p, clap_id id)
        {
            const auto selected = find<clap_plugin_audio_ports_config_t> (p, CLAP_EXT_AUDIO_PORTS_CONFIG)->select (self (p).inner, id);
            self (p).numInputs = std::min (maxPorts, audioPorts.count (p, true));
            return selected;
        }
    };

    static constexpr clap_plugin_note_ports_t notePorts {
        [] (const clap_plugin_t* p, bool isInput) { return find<clap_plugin_note_ports_t> (p, CLAP_EXT_NOTE_PORTS)->count (self (p).inner, isInput); },
        [] (const clap_plugin_t* p, uint32_t index, bool isInput, clap_note_port_info_t* info)
        {
            return find<clap_plugin_note_ports_t> (p, CLAP_EXT_NOTE_PORTS)->get (self (p).inner, index, isInput, info);
        }
    };

    static constexpr clap_plugin_latency_t latency {
        [] (const clap_plugin_t* p) { return find<clap_plugin_latency_t> (p, CLAP_EXT_LATENCY)->get (self (p).inner); }
    };

    static constexpr clap_plugin_tail_t tail {
        [] (const clap_plugin_t* p) { return find<clap_plugin_tail_t> (p, CLAP_EXT_TAIL)->get (self (p).inner); }
    };

    static constexpr clap_plugin_render_t render {
        [] (const clap_plugin_t* p) { return find<clap_plugin_render_t> (p, CLAP_EXT_RENDER)->has_hard_realtime_requirement (self (p).inner); },
        [] (const clap_plugin_t* p, clap_plugin_render_mode mode) { return find<clap_plugin_render_t> (p, CLAP_EXT_RENDER)->set (self (p).inner, mode); }
    };

    static constexpr clap_plugin_voice_info_t voiceInfo {
        [] (const clap_plugin_t* p, clap_voice_info_t* info) { return find<clap_plugin_voice_info_t> (p, CLAP_EXT_VOICE_INFO)->get (self (p).inner, info); }
    };

    static constexpr clap_plugin_remote_controls_t remoteControls {
        [] (const clap_plugin_t* p) { return find<clap_plugin_remote_controls_t> (p, CLAP_EXT_REMOTE_CONTROLS)->count (self (p).inner); },
        [] (const clap_plugin_t* p, uint32_t index, clap_remote_controls_page_t* page)
        {
            const auto& pages = *find<clap_plugin_remote_controls_t> (p, CLAP_EXT_REMOTE_CONTROLS);
            return index < pages.count (self (p).inner) && pages.get (self (p).inner, index, page);
        }
    };

    // What the plugin gets
    static constexpr clap_host_thread_check_t threadCheck {
        [] (const clap_host_t* p) { return pthread_equal (pthread_self(), fromHost (p).mainThread) != 0; },
        [] (const clap_host_t* p) { return pthread_equal (pthread_self(), fromHost (p).mainThread) == 0; }
    };

    static constexpr clap_host_thread_check_t hostThreadCheck {
        [] (const clap_host_t* p) { return findHost<clap_host_thread_check_t> (p, CLAP_EXT_THREAD_CHECK)->is_main_thread (fromHost (p).host); },
        [] (const clap_host_t* p) { return findHost<clap_host_thread_check_t> (p, CLAP_EXT_THREAD_CHECK)->is_audio_thread (fromHost (p).host); }
    };

    static constexpr clap_host_params_t hostParams {
        [] (const clap_host_t* p, clap_param_rescan_flags flags)
        {
            auto& s = fromHost (p);
#if WCLAP_RUST
            if ((flags & (CLAP_PARAM_RESCAN_VALUES | CLAP_PARAM_RESCAN_ALL)) != 0 && ! s.isLoading)
            {
                s.snapshotWanted = true;
                s.requestPageUpdate();
            }
#endif
            if (s.hostParams != nullptr)
                s.hostParams->rescan (s.host, flags);
        },
        [] (const clap_host_t* p, clap_id id, clap_param_clear_flags flags)
        {
            if (const auto* params = fromHost (p).hostParams)
                params->clear (fromHost (p).host, id, flags);
        },
        [] (const clap_host_t* p)
        {
            if (const auto* params = fromHost (p).hostParams)
                params->request_flush (fromHost (p).host);
        }
    };

    static constexpr clap_host_latency_t hostLatency {
        [] (const clap_host_t* p)
        {
            if (const auto* latency = findHost<clap_host_latency_t> (p, CLAP_EXT_LATENCY))
                latency->changed (fromHost (p).host);
        }
    };

    static constexpr clap_host_state_t hostState {
        [] (const clap_host_t* p)
        {
            if (const auto* state = fromHost (p).hostState)
                state->mark_dirty (fromHost (p).host);
        }
    };

    static constexpr clap_host_voice_info_t hostVoiceInfo {
        [] (const clap_host_t* p)
        {
            if (const auto* info = findHost<clap_host_voice_info_t> (p, CLAP_EXT_VOICE_INFO))
                info->changed (fromHost (p).host);
        }
    };
};

//==============================================================================
bool Wrapper::init()
{
    findHost (hostParams, CLAP_EXT_PARAMS);
    findHost (hostState, CLAP_EXT_STATE);
    findHost (hostGui, CLAP_EXT_GUI);
    findHost (hostWebview, CLAP_EXT_WEBVIEW);
    findHost (hostTimer, CLAP_EXT_TIMER_SUPPORT);
    if (! inner->init (inner))
        return false;

    findInner (params, CLAP_EXT_PARAMS);
    findInner (state, CLAP_EXT_STATE);
#if WCLAP_RUST
    if (params == nullptr || state == nullptr)
        return false;
    page = wclap_rust_page_new (inner);
#else
    findInner (gui, CLAP_EXT_GUI);
#endif

    numParameters = params->count (inner);
    parameters = std::make_unique<Parameter[]> (numParameters);
    for (uint32_t i = 0; i < numParameters; ++i)
    {
        clap_param_info_t info {};
        params->get_info (inner, i, &info);
        parameters[i].id = info.id;
        parameters[i].min = info.min_value;
        parameters[i].max = info.max_value;
        byId.push_back (&parameters[i]);
    }
    std::sort (byId.begin(), byId.end(), [] (const Parameter* a, const Parameter* b) { return a->id < b->id; });
    if (Extensions::find<clap_plugin_audio_ports_t> (&plugin, CLAP_EXT_AUDIO_PORTS) != nullptr)
        numInputs = std::min (maxPorts, Extensions::audioPorts.count (&plugin, true));

    if (hasEditor())
    {
#if WCLAP_RUST
        wclap_rust_page_size (page, &width, &height);
#else
        gui->get_size (inner, &width, &height);
#endif
        if (hostTimer == nullptr || ! hostTimer->register_timer (host, 16, &timerId))
            timerId = CLAP_INVALID_ID; // process asks for on_main_thread instead
    }
    return true;
}

const void* Wrapper::getExtension (const char* id) const
{
    const auto is = [id] (const char* other) { return std::strcmp (id, other) == 0; };

    if (is (CLAP_EXT_WEBVIEW))       return hasEditor() ? &Extensions::webview : nullptr;
    if (is (CLAP_EXT_TIMER_SUPPORT)) return hasEditor() ? &Extensions::timer : nullptr;
    if (is (CLAP_EXT_GUI))           return hasEditor() ? &Extensions::gui : nullptr;
    if (inner->get_extension (inner, id) == nullptr)
        return nullptr;
    if (is (CLAP_EXT_PARAMS))             return &Extensions::params;
    if (is (CLAP_EXT_STATE))              return &Extensions::state;
    if (is (CLAP_EXT_AUDIO_PORTS))        return &Extensions::audioPorts;
    if (is (CLAP_EXT_AUDIO_PORTS_CONFIG)) return &Extensions::audioPortsConfig;
    if (is (CLAP_EXT_NOTE_PORTS))         return &Extensions::notePorts;
    if (is (CLAP_EXT_LATENCY))            return &Extensions::latency;
    if (is (CLAP_EXT_TAIL))               return &Extensions::tail;
    if (is (CLAP_EXT_RENDER))             return &Extensions::render;
    if (is (CLAP_EXT_VOICE_INFO))         return &Extensions::voiceInfo;
    if (is (CLAP_EXT_REMOTE_CONTROLS))    return &Extensions::remoteControls;
    return nullptr;
}

const void* Wrapper::getHostExtension (const char* id) const
{
    const auto is = [id] (const char* other) { return std::strcmp (id, other) == 0; };

    if (is (CLAP_EXT_THREAD_CHECK)) return host->get_extension (host, id) != nullptr ? &Extensions::hostThreadCheck : &Extensions::threadCheck;
    if (is (CLAP_EXT_PARAMS))       return &Extensions::hostParams;
    if (is (CLAP_EXT_LATENCY))      return &Extensions::hostLatency;
    if (is (CLAP_EXT_VOICE_INFO))   return &Extensions::hostVoiceInfo;
#if WCLAP_RUST
    if (is (CLAP_EXT_STATE))        return hostState != nullptr ? &Extensions::hostState : nullptr;
#endif
    return nullptr; // clap.gui: sizes are the page's business
}

//==============================================================================
const clap_event_header_t* Wrapper::checked (const clap_event_header_t* header)
{
    // Of no known kind: NIH-plug leaves it out
    static constexpr clap_event_header_t nothing { sizeof (nothing), 0, 0xfffe, 0, 0 };
    if (header == nullptr)
        return &nothing;
    if (header->space_id != CLAP_CORE_EVENT_SPACE_ID)
        return header;

    if (header->type == CLAP_EVENT_PARAM_VALUE)
    {
        const auto& event = *reinterpret_cast<const clap_event_param_value_t*> (header);
        if (isNan (event.value))
            return &nothing;
        if (auto* parameter = findParameter (event.param_id))
        {
            parameter->hostValue = std::clamp (event.value, parameter->min, parameter->max);
            parameter->tellPage = true;
            anyForPage = true;
        }
    }
    else if (header->type == CLAP_EVENT_PARAM_MOD && isNan (reinterpret_cast<const clap_event_param_mod_t*> (header)->amount))
    {
        return &nothing;
    }
    else if (header->type == CLAP_EVENT_NOTE_EXPRESSION && isNan (reinterpret_cast<const clap_event_note_expression_t*> (header)->value))
    {
        return &nothing;
    }
    else if ((header->type == CLAP_EVENT_NOTE_ON || header->type == CLAP_EVENT_NOTE_OFF)
             && isNan (reinterpret_cast<const clap_event_note_t*> (header)->velocity))
    {
        return &nothing;
    }
    return header;
}

/** The page's values come first, at the start of the block, then the host's events. */
void Wrapper::prepareEvents (const clap_input_events_t* events)
{
    numTaken = numTakenValues = 0;
    const auto numOutdated = outdated.load (std::memory_order_acquire);
    while (numTaken < maxPageEvents && pageEvents.pop (taken[numTaken]))
    {
        const auto& event = taken[numTaken];
        const auto isValue = event.type == PageEvent::value || event.type == PageEvent::quietValue;
        if (isValue && (ptrdiff_t) (numOutdated - pageEvents.numPopped()) >= 0)
            continue;
        ++numTaken;
        if (! isValue)
            continue;
        auto& value = takenValues[numTakenValues++];
        value = {};
        value.header = { sizeof (value), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, CLAP_EVENT_IS_LIVE };
        value.param_id = event.index;
        value.note_id = value.port_index = value.channel = value.key = -1;
        value.value = event.newValue;
    }

    hostEvents = events;
    allEvents.ctx = this;
    allEvents.size = [] (const clap_input_events_t* list)
    {
        const auto& s = *static_cast<const Wrapper*> (list->ctx);
        return s.numTakenValues + (s.hostEvents != nullptr ? s.hostEvents->size (s.hostEvents) : 0);
    };
    allEvents.get = [] (const clap_input_events_t* list, uint32_t index) -> const clap_event_header_t*
    {
        auto& s = *static_cast<Wrapper*> (list->ctx);
        if (index < s.numTakenValues)
            return &s.takenValues[index].header;
        return s.checked (s.hostEvents->get (s.hostEvents, index - s.numTakenValues));
    };
}

void Wrapper::reportPageEvents (const clap_output_events_t* events, uint32_t frame)
{
    for (uint32_t i = 0; i < numTaken; ++i)
        if ((taken[i].type == PageEvent::value || taken[i].type == PageEvent::quietValue) && receipts.hasSentMore (taken[i].pageState))
            if (auto* parameter = findParameter (taken[i].index))
            {
                parameter->hostValue = taken[i].newValue;
                parameter->tellPage.sendBack();
                anyForPage = true;
            }
    if (events == nullptr)
        return;
    for (uint32_t i = 0; i < numTaken; ++i)
    {
        const auto& e = taken[i];
        if (e.type == PageEvent::quietValue)
            continue;
        if (e.type == PageEvent::value)
        {
            clap_event_param_value_t event {};
            event.header = { sizeof (event), frame, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, CLAP_EVENT_IS_LIVE };
            event.param_id = e.index;
            event.note_id = event.port_index = event.channel = event.key = -1;
            event.value = e.newValue;
            events->try_push (events, &event.header);
            continue;
        }
        clap_event_param_gesture_t event {};
        event.header = { sizeof (event), frame, CLAP_CORE_EVENT_SPACE_ID,
                         (uint16_t) (e.type == PageEvent::begin ? CLAP_EVENT_PARAM_GESTURE_BEGIN : CLAP_EVENT_PARAM_GESTURE_END), CLAP_EVENT_IS_LIVE };
        event.param_id = e.index;
        events->try_push (events, &event.header);
    }
}

clap_process_status Wrapper::process (const clap_process_t& process)
{
    prepareEvents (process.in_events);
    auto all = process;
    all.in_events = &allEvents;

    // A host may leave a sidechain out that nothing is connected to. NIH-plug reads one port too many then
    if (process.audio_inputs_count < numInputs && numInputs <= maxPorts)
    {
        for (uint32_t i = 0; i < numInputs; ++i)
            inputs[i] = i < process.audio_inputs_count ? process.audio_inputs[i] : clap_audio_buffer_t {};
        all.audio_inputs = inputs;
        all.audio_inputs_count = numInputs;
    }

    const auto status = inner->process (inner, &all);
    reportPageEvents (process.out_events, process.frames_count > 0 ? process.frames_count - 1 : 0);
    requestPageUpdate();
    return status;
}

//==============================================================================
void Wrapper::onMainThread()
{
    callbackPending = false;
    if (innerCallback.exchange (false))
        inner->on_main_thread (inner);
    runMainThread();
}

void Wrapper::runMainThread()
{
    if (link.session == nullptr)
        return;

    if (snapshotWanted.exchange (false))
        sendSnapshot();
    if (anyForPage.exchange (false))
        for (uint32_t i = 0; i < numParameters; ++i)
            if (uint8_t flags = 0; parameters[i].tellPage.take (flags))
            {
                protocol::Writer w (protocol::param, flags);
                w.u32 (parameters[i].id);
                w.f64 (parameters[i].hostValue);
                send (w);
            }

    const auto now = std::chrono::steady_clock::now();
    if (now - lastPageUpdate >= std::chrono::milliseconds (30))
    {
        lastPageUpdate = now;
        wclap_nih_page_update (link.session);
    }
}

void Wrapper::openPage()
{
    closePage(); // one that is gone
    link.context = this;
    link.send = [] (void* context, uint8_t type, const uint8_t* payload, size_t size)
    {
        protocol::Writer w (type);
        w.put (payload, size);
        static_cast<Wrapper*> (context)->send (w);
    };
    link.markDirty = [] (void* context)
    {
        auto& s = *static_cast<Wrapper*> (context);
        if (s.hostState != nullptr)
            s.hostState->mark_dirty (s.host);
    };
    snapshotWanted = false;
#if WCLAP_RUST
    wclap_rust_page_open (page, &link);
#else
    clap_window_t window {};
    window.api = CLAP_WINDOW_API_X11; // NIH-plug knows no other that fits: module.rs takes the number for a pointer
    window.x11 = (clap_xwnd) reinterpret_cast<uintptr_t> (&link);
    gui->set_parent (inner, &window);
#endif
    pageOpen = link.session != nullptr;
}

void Wrapper::closePage()
{
    pageOpen = false;
    receipts.closed();
    endPageGestures();
    if (link.session != nullptr)
#if WCLAP_RUST
        wclap_rust_page_close (link.session);
#else
        gui->destroy (inner);
#endif
    link.session = nullptr;
}

/** The editor can close while the user holds a knob. */
void Wrapper::endPageGestures()
{
    if (heldByPage.empty())
        return;
    for (const auto id : heldByPage)
        pageEvents.push ({ PageEvent::end, id, 0.0 });
    heldByPage.clear();
    if (hostParams != nullptr)
        hostParams->request_flush (host);
}

/** The whole state: it has every parameter without the host's modulation. */
void Wrapper::sendSnapshot()
{
    receipts.sending();
    anyForPage = false;
    for (uint32_t i = 0; i < numParameters; ++i)
        parameters[i].tellPage = false;

    protocol::Writer all (protocol::state);
    clap_ostream_t stream { &all, [] (const clap_ostream_t* s, const void* data, uint64_t size)
    {
        static_cast<protocol::Writer*> (s->ctx)->put (data, (size_t) size);
        return (int64_t) size;
    } };
    state->save (inner, &stream);

    protocol::Writer w (protocol::snapshot);
    w.u32 (0);
    w.u32 ((uint32_t) all.bytes.size() - 4);
    w.put (all.bytes.data() + 4, all.bytes.size() - 4);
    send (w);
}

bool Wrapper::loadState (const clap_istream_t& stream)
{
    std::vector<uint8_t> all;
    std::vector<uint8_t> chunk (65536);
    for (;;)
    {
        const auto size = stream.read (&stream, chunk.data(), chunk.size());
        if (size < 0)
            return false;
        if (size == 0)
            break;
        all.insert (all.end(), chunk.begin(), chunk.begin() + (ptrdiff_t) size);
    }
    return loadState (all, false);
}

/** From the page: something the user changed there that isn't a parameter, such as the program. */
bool Wrapper::loadState (const std::vector<uint8_t>& all, bool isFromPage)
{
#if WCLAP_RUST
    if (isFromPage)
        outdated.store (pageEvents.numPushed(), std::memory_order_release);
    isLoading = true;
#else
    // NIH-plug believes the length at the start and ends the module when there is no memory for it
    uint64_t length = 0;
    if (all.size() < sizeof (length))
        return false;
    std::memcpy (&length, all.data(), sizeof (length));
    if (length > all.size() - sizeof (length))
        return false;
#endif

    struct Source
    {
        const uint8_t* p;
        size_t left;
    } source { all.data(), all.size() };
    const clap_istream_t checkedStream { &source, [] (const clap_istream_t* s, void* data, uint64_t size)
    {
        auto& from = *static_cast<Source*> (s->ctx);
        const auto count = (size_t) std::min<uint64_t> (size, from.left);
        std::memcpy (data, from.p, count);
        from.p += count;
        from.left -= count;
        return (int64_t) count;
    } };
    const auto loaded = state->load (inner, &checkedStream);
#if WCLAP_RUST
    isLoading = false;
#endif

    // Also after a failure: some of it may be there
    if (hostParams != nullptr)
        hostParams->rescan (host, CLAP_PARAM_RESCAN_VALUES | CLAP_PARAM_RESCAN_TEXT);
    if (isFromPage)
    {
        // The page sent it before it got the host's last one, and would show that now
        if (pageMayMissValue() && link.session != nullptr)
            sendSnapshot();
        if (hostState != nullptr)
            hostState->mark_dirty (host);
    }
    else if (link.session != nullptr)
    {
        echoUntil = std::chrono::steady_clock::now() + std::chrono::seconds (1);
        sendSnapshot();
        wclap_nih_page_state_loaded (link.session);
    }
    return loaded;
}

bool Wrapper::receive (const void* data, size_t size)
{
    protocol::Reader r (data, size);
    const auto type = r.get<uint8_t>();
    const auto flags = r.get<uint8_t>();
    r.get<uint16_t>();
    if (! r.ok)
        return false;

    switch (type)
    {
        case protocol::hello:
            openPage();
            if (link.session == nullptr)
                return false;
            receipts.opened (r.get<uint32_t>());
            sendPluginId();
            wclap_nih_page_send_files (link.session);
            sendSnapshot();
            wclap_nih_page_opened (link.session);
            return true;

        case protocol::param:
        case protocol::gesture:
        {
            const auto id = r.get<uint32_t>();
            PageEvent event { (flags & protocol::flagQuiet) != 0 ? PageEvent::quietValue : PageEvent::value, id, 0.0 };
            if (type == protocol::param)
                event.newValue = r.get<double>();
            else
                event.type = r.get<uint8_t>() != 0 ? PageEvent::begin : PageEvent::end;
            if (const auto* parameter = findParameter (id); r.ok && parameter != nullptr && ! isNan (event.newValue))
            {
                if (type == protocol::param)
                    event.newValue = std::clamp (event.newValue, parameter->min, parameter->max);
                const auto held = std::find (heldByPage.begin(), heldByPage.end(), id);
                if (link.session == nullptr)
                {
                    // The last of a page that has closed. Its gestures have ended, so the value gets one of its own
                    if (event.type == PageEvent::value)
                    {
                        pageEvents.push ({ PageEvent::begin, id, 0.0 });
                        pageEvents.push (event);
                        pageEvents.push ({ PageEvent::end, id, 0.0 });
                    }
                    else if (event.type == PageEvent::quietValue)
                        pageEvents.push (event);
                    if (hostParams != nullptr)
                        hostParams->request_flush (host);
                    break;
                }
                if (event.type == PageEvent::begin && held == heldByPage.end())
                    heldByPage.push_back (id);
                else if (event.type == PageEvent::end && held != heldByPage.end())
                    heldByPage.erase (held);
                event.pageState = receipts.stateOfPage (pageMayMissValue());
                pageEvents.push (event);
            }
            if (hostParams != nullptr)
                hostParams->request_flush (host);
            break;
        }

#if WCLAP_RUST
        case protocol::state:
            return loadState (std::vector<uint8_t> (r.p, r.end), true);
#endif

        case protocol::read:
            receipts.read();
            break;

        case protocol::resize:
        {
            const auto w = r.get<uint32_t>(), h = r.get<uint32_t>();
            if (r.ok && w > 0 && h > 0 && w <= 16384 && h <= 16384 && (w != width || h != height))
            {
                width = w;
                height = h;
                if (hostGui != nullptr)
                    hostGui->request_resize (host, w, h);
            }
            break;
        }

        default:
            if (link.session != nullptr)
                wclap_nih_page_receive (link.session, type, r.p, (size_t) (r.end - r.p));
            break;
    }
    return r.ok;
}

//==============================================================================
const clap_plugin_factory_t* getInnerFactory()
{
    return static_cast<const clap_plugin_factory_t*> (innerEntry().get_factory (CLAP_PLUGIN_FACTORY_ID));
}

const clap_plugin_factory_t factory {
    [] (const clap_plugin_factory_t*) { return getInnerFactory()->get_plugin_count (getInnerFactory()); },
    [] (const clap_plugin_factory_t*, uint32_t index) { return getInnerFactory()->get_plugin_descriptor (getInnerFactory(), index); },
    [] (const clap_plugin_factory_t*, const clap_host_t* host, const char* id) -> const clap_plugin_t*
    {
        auto wrapper = std::make_unique<Wrapper> (*getInnerFactory(), host, id);
        return wrapper->get() != nullptr ? wrapper.release()->get() : nullptr;
    }
};
} // namespace
} // namespace wclap_nih

extern "C" const clap_plugin_entry_t clap_entry {
    CLAP_VERSION,
    [] (const char* path) { return wclap_nih::innerEntry().init (path); },
    [] { wclap_nih::innerEntry().deinit(); },
    [] (const char* id) -> const void* { return std::strcmp (id, CLAP_PLUGIN_FACTORY_ID) == 0 ? &wclap_nih::factory : nullptr; }
};
