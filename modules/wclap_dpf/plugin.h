// DPF plugins as WCLAPs. plugin.cpp is the module's side: it takes the place of DistrhoPluginMain.cpp and does what
// DPF's own CLAP wrapper does (same parameter ids, ranges, texts, ports and state format, so sessions are exchangeable),
// with the editor in a web page (editor.cpp) instead of in the same process. cmake/circuit-forge-dpf.cmake builds both.
//
// DISTRHO_PLUGIN_WANT_DIRECT_ACCESS can't be 1: a plugin whose UI reads the DSP's memory needs messages for that, which
// is what PageExtension (here) and EditorExtension (editor.h) are for.
#pragma once

#include "DistrhoPlugin.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>

namespace wclap_dpf
{
/** What the page and the plugin exchange beyond parameters and states. Main thread only. */
class PageExtension
{
public:
    using Send = std::function<void (uint8_t type, const void* payload, size_t size)>;

    virtual ~PageExtension() = default;

    /** The page has loaded: parameters and states were just sent. */
    virtual void opened (const Send&) {}

    /** A frame of the plugin's own type (protocol.h: firstPluginType and up). If it changes what a session holds, call the plugin's
        updateStateValue (any key, ""): the host hears that there is something to save. The value is read when it saves. */
    virtual void receive (uint8_t /*type*/, const uint8_t* /*payload*/, size_t /*size*/, const Send&) {}

    /** The host loaded a session or a preset. The states sent to an open page come first. */
    virtual void stateLoaded (const Send&) {}

    /** About 30 times a second while a page is open. */
    virtual void update (const Send&) {}
};

/** Define it to have one. */
std::unique_ptr<PageExtension> createPageExtension (DISTRHO_NAMESPACE::Plugin& plugin);
} // namespace wclap_dpf
