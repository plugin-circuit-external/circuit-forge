/*
    wclap_juce: a juce::AudioProcessor as a WCLAP plugin (module.wasm), for both builds.

    The port compiles plugin.cpp and defines getPluginInfo() plus JUCE's createPluginFilter(). The editor runs as
    ui.wasm in the webview and talks to this side with the frames of protocol.h.

    Threads: `process` may run at the same time as any main-thread call. The audio thread takes no lock, allocates
    nothing and never dispatches JUCE messages or timers. The single-threaded build runs the same code.

    JUCE_WEBCLAP_PROGRAMS=1, defined by the port for plugin.cpp, offers the processor's programs (getNumPrograms() > 1) as JUCE's
    VST3 wrapper does: a stepped parameter "Program" after all others, whose texts are their names. The page gets a menu above
    the editor. The main thread changes the program, as many plugins allocate there, and the values it sets go to the host and the page.
    What the host set after it asked for the program, also in the same block, is set again after it: the host's order holds.
    The state gets the number at its end, behind what the plugin wrote: loading chooses the program first and then applies the
    plugin's state, so what the user had changed in it stays. States without a number load as before.
*/

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>

namespace juce
{
class AudioProcessor;
}

namespace wclap_juce
{

struct PluginInfo
{
    const char* id;
    const char* name;
    const char* vendor;
    const char* url;
    const char* version;
    const char* description;
    const char* const* features; // null-terminated
    const char* editorPage = "/ui/index.html"; // in the bundle, nullptr for no editor
    std::uint32_t editorWidth = 800;           // until the page reports the editor's own size
    std::uint32_t editorHeight = 600;
    /** Offers every input and output bus, also those the plugin leaves off by default. Hosts connect silence to a sidechain
        nobody uses: only for plugins that take it in use with a setting of their own, not as soon as the bus is on. */
    bool enableAllBuses = false;
};

/** Defined by the port. */
const PluginInfo& getPluginInfo();

/** What an editor exchanges beside parameters, state and keyboard notes, in frames of the port's own types
    (protocol::firstPluginType and up), and what the plugin has to do on the main thread. Every call but
    needsMainThread arrives on the main thread, while `process` may be running. */
struct PageExtension
{
    using Sender = std::function<void (std::uint8_t type, const void* payload, std::size_t size)>;

    virtual ~PageExtension() = default;
    virtual void receive (juce::AudioProcessor&, std::uint8_t /*type*/, const void* /*payload*/, std::size_t /*size*/) {}
    /** About 30 times a second while a page is open. */
    virtual void update (juce::AudioProcessor&, const Sender&) {}
    /** A page said hello: the next update sends everything. */
    virtual void opened() {}
    /** The page is gone, or says hello again: whatever the user held there has to be let go. */
    virtual void releaseHeld (juce::AudioProcessor&) {}
    /** Every time the main thread gets to run, with or without a page: work the audio thread leaves to it. */
    virtual void runMainThread (juce::AudioProcessor&) {}
    /** Audio thread, after every block: true if runMainThread has something to do. */
    virtual bool needsMainThread (juce::AudioProcessor&) const noexcept { return false; }

    /** Set in receive() when the page's message has changed the state beside parameters. The host hears that there is
        something to save. ChangeDetails::nonParameterStateChanged also sends the state to the page, which would undo what
        the user has edited there in the meantime. */
    bool pageEditedState = false;
};

/** A port that needs one defines this. The default returns nullptr. */
std::unique_ptr<PageExtension> createPageExtension();

} // namespace wclap_juce
