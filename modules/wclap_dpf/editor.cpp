// See editor.h. page/webclap-dpf.js loads this module and calls the exported functions.

#include "src/DistrhoUI.cpp"

#include "editor.h"
#include "src/DistrhoUIInternal.hpp"

#include "../wclap_juce/protocol.h"

#include <emscripten/emscripten.h>

#include <cstring>
#include <memory>
#include <string>

#if DISTRHO_PLUGIN_WANT_DIRECT_ACCESS
 #error "The DSP runs in another module: DISTRHO_PLUGIN_WANT_DIRECT_ACCESS must be 0"
#endif

void glColor4f(const float red, const float green, const float blue, const float alpha)
{
    GLint program = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &program);
    if (program != 0) // DGL's: NanoVG's is only bound while it draws
        glUniform4f(glGetUniformLocation(static_cast<GLuint>(program), "color"), red, green, blue, alpha);
}

START_NAMESPACE_DISTRHO

// DistrhoUtils.cpp's. Files the plugin ships are at /resources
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
__attribute__ ((weak)) void receiveFromPlugin (uint8_t, const uint8_t*, size_t) {}

namespace
{
using namespace DISTRHO_NAMESPACE;
namespace protocol = juce::webclap::protocol;

std::unique_ptr<UIExporter> ui;

protocol::SentValues sentValues;

void send (const protocol::Writer& w)
{
    sentValues.sending (w.bytes);
    EM_ASM ({ Module["toHost"] (HEAPU8.slice ($0, $0 + $1)) }, w.bytes.data(), w.bytes.size());
}

/** DGL cuts off the fraction when it scales a size: 456 at 0.8 is 364, and 364 / 0.8 is 455. */
uint32_t unscaled (uint size, double scale)
{
    const auto whole = std::ceil ((size + 1) / scale) - 1.0;
    return (uint32_t) ((uint) (whole * scale) == size ? whole : std::lround (size / scale));
}

void createUi()
{
    ui = std::make_unique<UIExporter> (
        &ui, 0, 48000.0, // never null: DPF takes such a UI for a temporary one and ignores its addIdleCallback()
        [] (void*, uint32_t index, bool started)
        {
            protocol::Writer w (protocol::gesture);
            w.u32 (index);
            w.u8 (started);
            send (w);
        },
        [] (void*, uint32_t index, float value)
        {
            protocol::Writer w (protocol::param);
            w.u32 (index);
            w.f64 (value);
            send (w);
        },
        [] (void*, const char* key, const char* value)
        {
            protocol::Writer w (protocol::state);
            w.put (key, std::strlen (key) + 1);
            w.put (value, std::strlen (value) + 1);
            send (w);
        },
        [] (void*, uint8_t channel, uint8_t note, uint8_t velocity)
        {
            protocol::Writer w (protocol::midi);
            w.u8 ((velocity != 0 ? 0x90 : 0x80) | channel);
            w.u8 (note);
            w.u8 (velocity);
            send (w);
        },
        [] (void*, uint width, uint height)
        {
            protocol::Writer w (protocol::resize);
            const auto scale = emscripten_get_device_pixel_ratio();
            w.u32 (unscaled (width, scale));
            w.u32 (unscaled (height, scale));
            send (w);
        },
        [] (void*, const char* key)
        {
            // The plugin can't open the page's files: a plugin with states that are file names needs its own frames
            EM_ASM ({ console.warn ("[webclap-dpf] no file states: " + UTF8ToString ($0)) }, key);
            return false;
        });
    ui->setWindowVisible (true);

#if ! DISTRHO_UI_USER_RESIZABLE
    protocol::Writer w (protocol::resize);
    w.u32 (unscaled (ui->getWidth(), ui->getScaleFactor()));
    w.u32 (unscaled (ui->getHeight(), ui->getScaleFactor()));
    send (w);
#endif
    EM_ASM ({ Module["uiCreated"]() });
}

void readStates ([[maybe_unused]] const char* p, [[maybe_unused]] const char* end)
{
#if DISTRHO_PLUGIN_WANT_STATE
    while (p < end)
    {
        const auto* key = p;
        const auto* value = key + strnlen (key, (size_t) (end - key)) + 1;
        if (value >= end)
            break;
        p = value + strnlen (value, (size_t) (end - value)) + 1;
        if (p > end)
            break;
        ui->stateChanged (key, value);
    }
#endif
}
} // namespace

void sendToPlugin (uint8_t type, const void* payload, size_t size)
{
    protocol::Writer w (type);
    w.put (payload, size);
    send (w);
}

extern "C"
{
EMSCRIPTEN_KEEPALIVE void wclap_dpf_start()
{
    protocol::Writer w (protocol::hello);
    w.u32 (protocol::version);
    send (w);
}

EMSCRIPTEN_KEEPALIVE void wclap_dpf_receive (const uint8_t* data, size_t size)
{
    protocol::Reader r (data, size);
    const auto type = r.get<uint8_t>(), flags = r.get<uint8_t>();
    const auto number = r.get<uint16_t>();
    if (! r.ok)
        return;

    if (type == protocol::snapshot)
    {
        if (ui == nullptr)
            createUi();
        for (auto count = r.get<uint32_t>(); count > 0 && r.ok; --count)
        {
            const auto index = r.get<uint32_t>();
            ui->parameterChanged (index, (float) r.get<double>());
        }
        const auto stateSize = r.get<uint32_t>();
        if (r.ok && r.has (stateSize))
            readStates (reinterpret_cast<const char*> (r.p), reinterpret_cast<const char*> (r.p) + stateSize);
        send (protocol::Writer (protocol::read, 0, number));
        return;
    }
    if (ui == nullptr)
        return;

    if (type == protocol::param)
    {
        const auto index = r.get<uint32_t>();
        const auto value = (float) r.get<double>();
        if (r.ok && ! sentValues.isOutdated (flags, index))
            ui->parameterChanged (index, value);
    }
    else if (type >= protocol::firstPluginType)
    {
        receiveFromPlugin (type, r.p, (size_t) (r.end - r.p));
    }
}

EMSCRIPTEN_KEEPALIVE void wclap_dpf_idle()
{
    if (ui != nullptr)
        ui->plugin_idle();
}
}
} // namespace wclap_dpf
