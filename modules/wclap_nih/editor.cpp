// The editor of a NIH-plug plugin in a web page: a small CLAP host around the whole plugin, which runs here without audio
// and draws its real editor into the page's canvas. Its parameters follow the module's (plugin.cpp) and the other way
// round. page/webclap-nih.js loads this program, passes the browser's events on and calls wclap_nih_idle() for every picture.
//
// With WCLAP_RUST=1 it does the same for a Rust plugin that brings its own CLAP (circuit-forge-rust.cmake, docs/rust-clap.md).
//
// rust/wclap_page/src/page.rs has what the plugin's code can use. The window is patches/rust/baseview.patch.

#include "../wclap_juce/protocol.h"

#include <clap/clap.h>
#include <emscripten/emscripten.h>
#include <emscripten/html5.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

extern "C"
{
#if WCLAP_RUST
const clap_plugin_entry_t* wclap_rust_clap_entry(); // export_plugin!() in the port
#else
const clap_plugin_entry_t* nih_plug_clap_entry();
void wclap_nih_page_state (const uint8_t* state, size_t size, int tell); // rust/wclap_nih/src/page.rs
#endif

// rust/wclap_page/src/page.rs
void wclap_nih_receive (uint8_t type, const uint8_t* payload, size_t size);
void wclap_nih_page_frame();
void wclap_nih_page_send_files();

// patches/rust/baseview.patch
void baseview_web_idle();
void baseview_web_frame();
}

// What the Rust code asks the page for: Module.page is in webclap-nih.js
EM_JS (void, wclap_nih_js_bytes, (const void* data, size_t size), { Module["page"].send (HEAPU8.slice (data, data + size)) });
EM_JS (void, wclap_nih_js_created, (), { Module["page"].created() });
extern "C"
{
EM_JS (void, wclap_nih_js_open_link, (const char* link), { Module["page"].openLink (UTF8ToString (link)) });
EM_JS (void, wclap_nih_js_download, (const char* name, const uint8_t* data, size_t size),
       { Module["page"].download (UTF8ToString (name), HEAPU8.slice (data, data + size)) });
EM_JS (void, wclap_nih_js_ask_name, (const char* title, const char* initial, const char* button),
       { Module["page"].askName (UTF8ToString (title), UTF8ToString (initial), UTF8ToString (button)) });
EM_JS (void, wclap_nih_js_pick_files, (const char* types, int several), { Module["page"].pickFiles (UTF8ToString (types), !!several) });
EM_JS (void, baseview_web_set_cursor, (const char* name), { Module["canvas"].style.cursor = UTF8ToString (name) });
EM_JS (void, baseview_web_copy, (const char* text), { Module["page"].copy (UTF8ToString (text)) });
EM_JS (void, vizia_web_copy, (const char* text), { Module["page"].copy (UTF8ToString (text)) });
EM_JS (double, baseview_web_pixel_ratio, (), { return window.devicePixelRatio });
}

namespace
{
namespace protocol = juce::webclap::protocol;

protocol::SentValues sentValues;

void send (const protocol::Writer& w)
{
    sentValues.sending (w.bytes);
    wclap_nih_js_bytes (w.bytes.data(), w.bytes.size());
}
} // namespace

extern "C" void wclap_nih_js_send (uint8_t type, const uint8_t* payload, size_t size)
{
    protocol::Writer w (type);
    w.put (payload, size);
    send (w);
}

namespace
{

const clap_plugin_t* plugin = nullptr;
const clap_plugin_params_t* params = nullptr;
const clap_plugin_state_t* state = nullptr;
const clap_plugin_gui_t* gui = nullptr;
std::string pluginId; // empty: the first one

bool flushRequested = false, callbackRequested = false, sizeRequested = false;
double requestedWidth = 0.0, requestedHeight = 0.0; // by the framework, which may tell the plugin only after the resize
double settledAt = 0.0, nextLook = 0.0;
int inputWaiting = 0; // pictures until the editor has surely handled the user's last input

std::unordered_map<clap_id, double> known; // what the module has
std::unordered_set<clap_id> held;          // by the user
std::vector<clap_event_param_value_t> forPlugin;

#if WCLAP_RUST
// Any CLAP can change its values without an event: the program, a value while the user drags something. NIH-plug has other ways
std::unordered_set<clap_id> toldQuietly; // the module has the value, the host has not
bool stateChanged = false;               // more than values
bool wasIgnored = false;                 // such a change while a state settled
#endif

void setInPlugin (clap_id id, double value)
{
    clap_event_param_value_t event {};
    event.header = { sizeof (event), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0 };
    event.param_id = id;
    event.note_id = event.port_index = event.channel = event.key = -1;
    event.value = value;
    forPlugin.push_back (event);
}

//==============================================================================
const clap_host_params_t hostParams {
    [] (const clap_host_t*, [[maybe_unused]] clap_param_rescan_flags flags)
    {
        flushRequested = true;
#if WCLAP_RUST
        stateChanged |= (flags & (CLAP_PARAM_RESCAN_VALUES | CLAP_PARAM_RESCAN_ALL)) != 0;
#endif
    },
    [] (const clap_host_t*, clap_id, clap_param_clear_flags) {},
    [] (const clap_host_t*) { flushRequested = true; }
};
#if WCLAP_RUST
const clap_host_state_t hostState { [] (const clap_host_t*) { stateChanged = true; } };
#endif
const clap_host_latency_t hostLatency { [] (const clap_host_t*) {} };
const clap_host_thread_check_t hostThreadCheck { [] (const clap_host_t*) { return true; }, [] (const clap_host_t*) { return false; } };
const clap_host_gui_t hostGui {
    [] (const clap_host_t*) {},
    [] (const clap_host_t*, uint32_t, uint32_t) { return sizeRequested = true; },
    [] (const clap_host_t*) { return false; },
    [] (const clap_host_t*) { return false; },
    [] (const clap_host_t*, bool) {}
};

const clap_host_t host {
    CLAP_VERSION, nullptr, "circuit-forge", "", "", "",
    [] (const clap_host_t*, const char* id) -> const void*
    {
        if (std::strcmp (id, CLAP_EXT_PARAMS) == 0)       return &hostParams;
        if (std::strcmp (id, CLAP_EXT_GUI) == 0)          return &hostGui;
        if (std::strcmp (id, CLAP_EXT_LATENCY) == 0)      return &hostLatency;
        if (std::strcmp (id, CLAP_EXT_THREAD_CHECK) == 0) return &hostThreadCheck;
#if WCLAP_RUST
        if (std::strcmp (id, CLAP_EXT_STATE) == 0)        return &hostState;
#endif
        return nullptr;
    },
    [] (const clap_host_t*) {},
    [] (const clap_host_t*) { flushRequested = true; }, // a process call would take the events along
    [] (const clap_host_t*) { callbackRequested = true; }
};

//==============================================================================
/** A change of the plugin's own right after a state (within 300 ms, before the user does anything) is a part of loading it:
    the module has the state itself. What the user is dragging still goes out. */
bool isSettling()
{
    if (settledAt != 0.0 && emscripten_get_now() >= settledAt)
        settledAt = 0.0;
    return settledAt != 0.0;
}

void tellModule (const clap_event_header_t& header)
{
    if (header.space_id != CLAP_CORE_EVENT_SPACE_ID)
        return;
    if (header.type == CLAP_EVENT_PARAM_VALUE)
    {
        const auto& event = reinterpret_cast<const clap_event_param_value_t&> (header);
        const auto before = known.find (event.param_id);
        auto isKnown = before != known.end() && (float) before->second == (float) event.value;
#if WCLAP_RUST
        if (toldQuietly.erase (event.param_id) != 0)
            isKnown = false;
#endif
        if (isKnown)
            return;
        if (isSettling() && held.count (event.param_id) == 0)
        {
            if (before != known.end())
                setInPlugin (event.param_id, before->second);
            return;
        }
        known[event.param_id] = event.value;
        protocol::Writer w (protocol::param);
        w.u32 (event.param_id);
        w.f64 (event.value);
        send (w);
    }
    else if (header.type == CLAP_EVENT_PARAM_GESTURE_BEGIN || header.type == CLAP_EVENT_PARAM_GESTURE_END)
    {
        const auto id = reinterpret_cast<const clap_event_param_gesture_t&> (header).param_id;
        const auto isBegin = header.type == CLAP_EVENT_PARAM_GESTURE_BEGIN;
        if (isBegin && isSettling())
            return; // the plugin, not the user. Its end has nothing to end
        if (isBegin ? ! held.insert (id).second : held.erase (id) == 0)
            return;
        protocol::Writer w (protocol::gesture);
        w.u32 (id);
        w.u8 (isBegin);
        send (w);
    }
}

/** Takes the module's values into the plugin and the plugin's to the module. */
void exchangeValues()
{
    for (int round = 0; round < 4 && (flushRequested || ! forPlugin.empty()); ++round)
    {
        flushRequested = false;
        const auto values = std::exchange (forPlugin, {});
        const clap_input_events_t in { (void*) &values,
            [] (const clap_input_events_t* list) { return (uint32_t) static_cast<const std::vector<clap_event_param_value_t>*> (list->ctx)->size(); },
            [] (const clap_input_events_t* list, uint32_t index)
            {
                return &(*static_cast<const std::vector<clap_event_param_value_t>*> (list->ctx))[index].header;
            } };
        const clap_output_events_t out { nullptr, [] (const clap_output_events_t*, const clap_event_header_t* event)
        {
            tellModule (*event);
            return true;
        } };
        params->flush (plugin, &in, &out);
#if WCLAP_RUST
        for (const auto& value : values) // what the plugin made of it isn't news
            params->get_value (plugin, value.param_id, &known[value.param_id]);
#endif
    }
}

std::vector<uint8_t> saveState()
{
    std::vector<uint8_t> all;
    const clap_ostream_t stream { &all, [] (const clap_ostream_t* s, const void* data, uint64_t size)
    {
        auto& bytes = *static_cast<std::vector<uint8_t>*> (s->ctx);
        const auto* p = static_cast<const uint8_t*> (data);
        bytes.insert (bytes.end(), p, p + size);
        return (int64_t) size;
    } };
    state->save (plugin, &stream);
    return all;
}

void lookAtValues()
{
    for (uint32_t i = 0; i < params->count (plugin); ++i)
    {
        clap_param_info_t info {};
        double value = 0.0;
        if (params->get_info (plugin, i, &info) && params->get_value (plugin, info.id, &value))
            known[info.id] = value; // no modulation here, so it is the value itself
    }
}

#if WCLAP_RUST
/** Sends what the plugin has changed without an event. A plugin's own reaction to a state isn't news. */
void tellChanges()
{
    const auto isSame = [] (const auto& entry)
    {
        double now = 0.0;
        return ! params->get_value (plugin, entry.first, &now) || (float) now == (float) entry.second;
    };
    // If the ignored one did change something, only the whole state is right: single values could end up in another program
    if (wasIgnored && ! isSettling())
    {
        wasIgnored = false;
        stateChanged |= ! std::all_of (known.begin(), known.end(), isSame);
    }
    const auto isChanged = std::exchange (stateChanged, false);
    if (isChanged && isSettling())
        wasIgnored = true;
    else if (isChanged)
    {
        protocol::Writer w (protocol::state);
        const auto all = saveState();
        w.put (all.data(), all.size());
        send (w);
        toldQuietly.clear();
        lookAtValues();
        return;
    }
    if (isSettling())
        return;
    for (auto& [id, value] : known)
    {
        double now = 0.0;
        if (! params->get_value (plugin, id, &now) || (float) now == (float) value)
            continue;
        value = now;
        toldQuietly.insert (id);
        protocol::Writer w (protocol::param, protocol::flagQuiet);
        w.u32 (id);
        w.f64 (now);
        send (w);
    }
}
#else
/** Fields of the state that aren't parameters, such as the editor's zoom, live in the page until they are told. */
void lookAtFields (bool tell)
{
    const auto all = saveState();
    if (all.size() > 8) // NIH-plug: u64 length, JSON
        wclap_nih_page_state (all.data() + 8, all.size() - 8, tell);
}
#endif

void loadState (const uint8_t* data, size_t size)
{
    struct Source
    {
        const uint8_t* p;
        size_t left;
    } source { data, size };
    const clap_istream_t stream { &source, [] (const clap_istream_t* s, void* to, uint64_t wanted)
    {
        auto& from = *static_cast<Source*> (s->ctx);
        const auto count = wanted < from.left ? (size_t) wanted : from.left;
        std::memcpy (to, from.p, count);
        from.p += count;
        from.left -= count;
        return (int64_t) count;
    } };
    state->load (plugin, &stream);

    lookAtValues();
#if WCLAP_RUST
    toldQuietly.clear();
    stateChanged = wasIgnored = false;
#else
    lookAtFields (false);
#endif
    // A click the editor hasn't handled yet changes this state: it is the user's doing, not a part of loading
    settledAt = inputWaiting > 0 ? 0.0 : emscripten_get_now() + 300.0;
}

void reportSize()
{
    uint32_t width = (uint32_t) std::lround (std::exchange (requestedWidth, 0.0));
    uint32_t height = (uint32_t) std::lround (std::exchange (requestedHeight, 0.0));
    if ((width > 0 && height > 0) || gui->get_size (plugin, &width, &height))
    {
        protocol::Writer w (protocol::resize);
        w.u32 (width); // logical pixels: the plugin never hears of the host's scale, see patches/rust/nih_plug_vizia.patch
        w.u32 (height);
        send (w);
    }
}

bool createPlugin()
{
#if WCLAP_RUST
    const auto* entry = wclap_rust_clap_entry();
#else
    const auto* entry = nih_plug_clap_entry();
#endif
    entry->init ("/");
    const auto* factory = static_cast<const clap_plugin_factory_t*> (entry->get_factory (CLAP_PLUGIN_FACTORY_ID));
    if (pluginId.empty())
        pluginId = factory->get_plugin_descriptor (factory, 0)->id;
    plugin = factory->create_plugin (factory, &host, pluginId.c_str());
    if (plugin == nullptr || ! plugin->init (plugin))
        return false;
    params = static_cast<const clap_plugin_params_t*> (plugin->get_extension (plugin, CLAP_EXT_PARAMS));
    state = static_cast<const clap_plugin_state_t*> (plugin->get_extension (plugin, CLAP_EXT_STATE));
    gui = static_cast<const clap_plugin_gui_t*> (plugin->get_extension (plugin, CLAP_EXT_GUI));
    return params != nullptr && state != nullptr && gui != nullptr;
}

void createEditor()
{
    clap_window_t window {};
    window.api = CLAP_WINDOW_API_X11; // what a plugin expects of a Unix. The number means nothing
    window.x11 = 1;
#if WCLAP_RUST
    if (! gui->create (plugin, window.api, false) || ! gui->set_parent (plugin, &window))
    {
        EM_ASM ({ throw new Error ("The editor can't be created") });
        return;
    }
    gui->show (plugin); // some open their window only now, and not all say how it went
#else
    gui->set_parent (plugin, &window);
#endif
    reportSize();
    wclap_nih_js_created();
}
} // namespace

//==============================================================================
extern "C"
{
/** False: this browser has no WebGL 2. */
EMSCRIPTEN_KEEPALIVE bool wclap_nih_start()
{
    EmscriptenWebGLContextAttributes attributes;
    emscripten_webgl_init_context_attributes (&attributes);
    attributes.majorVersion = 2;
    attributes.alpha = false; // an editor is opaque
    attributes.stencil = true;
    attributes.antialias = false;
    const auto context = emscripten_webgl_create_context ("#canvas", &attributes);
    if (context <= 0 || emscripten_webgl_make_context_current (context) != EMSCRIPTEN_RESULT_SUCCESS)
        return false;

    protocol::Writer w (protocol::hello);
    w.u32 (protocol::version);
    send (w);
    return true;
}

EMSCRIPTEN_KEEPALIVE void wclap_nih_from_module (const uint8_t* data, size_t size)
{
    protocol::Reader r (data, size);
    const auto type = r.get<uint8_t>(), flags = r.get<uint8_t>();
    const auto number = r.get<uint16_t>();
    if (! r.ok)
        return;

    if (type == protocol::pluginId && plugin == nullptr)
    {
        pluginId.assign (reinterpret_cast<const char*> (r.p), (size_t) (r.end - r.p));
    }
    else if (type == protocol::snapshot)
    {
        const auto isFirst = plugin == nullptr;
        if (isFirst && ! createPlugin())
        {
            EM_ASM ({ throw new Error ("The plugin can't be created") });
            return;
        }
        exchangeValues(); // what the user did before the state came
        for (auto count = r.get<uint32_t>(); count > 0 && r.ok; --count)
        {
            const auto id = r.get<uint32_t>();
            setInPlugin (id, known[id] = r.get<double>());
        }
        const auto stateSize = r.get<uint32_t>();
        if (r.ok && r.has (stateSize) && stateSize > 0)
            loadState (r.p, stateSize);
        // The state may give the editor another size
        if (isFirst)
            createEditor();
        send (protocol::Writer (protocol::read, 0, number));
    }
    else if (type == protocol::param)
    {
        const auto id = r.get<uint32_t>();
        const auto value = r.get<double>();
        const auto isReturned = (flags & protocol::flagReturned) != 0;
        if (isReturned && plugin != nullptr)
            exchangeValues(); // what the user has done meanwhile goes out first
        // What the user is dragging is newer, unless a state has replaced it on the page
        if (r.ok && plugin != nullptr && (isReturned ? ! sentValues.isOutdated (flags, id) : held.count (id) == 0))
        {
            known[id] = value;
            setInPlugin (id, value);
        }
    }
    else if (type >= protocol::fields) // the kit's own ones and the port's
    {
        wclap_nih_receive (type, r.p, (size_t) (r.end - r.p));
    }
}

/** Before a click, a wheel movement or a key gets to the editor: what changes from here on is the user's doing. */
EMSCRIPTEN_KEEPALIVE void wclap_nih_user_input()
{
    settledAt = 0.0;
    inputWaiting = 3; // it is taken with the next picture, and iced's commands can need another one
}

/** For every picture, and now and then while the page is hidden. */
EMSCRIPTEN_KEEPALIVE void wclap_nih_idle()
{
    if (plugin == nullptr)
        return;
    exchangeValues();
    if (std::exchange (callbackRequested, false))
        plugin->on_main_thread (plugin);
    wclap_nih_page_frame();
    baseview_web_idle();
    baseview_web_frame();
    exchangeValues();
#if WCLAP_RUST
    // It may say only now that it has changed, and a whole state goes out before single values
    if (std::exchange (callbackRequested, false))
        plugin->on_main_thread (plugin);
    tellChanges();
#endif
    inputWaiting = std::max (0, inputWaiting - 1);
    if (std::exchange (sizeRequested, false))
        reportSize();

    if (const auto now = emscripten_get_now(); now >= nextLook)
    {
        nextLook = now + 250.0;
#if ! WCLAP_RUST
        lookAtFields (true);
#endif
        wclap_nih_page_send_files();
    }
}

/** The `instant` crate knows it by its name of the asm.js days. */
double _emscripten_get_now() { return emscripten_get_now(); }

EMSCRIPTEN_KEEPALIVE void baseview_web_request_size (double width, double height)
{
    requestedWidth = width;
    requestedHeight = height;
    sizeRequested = true;
}
}
