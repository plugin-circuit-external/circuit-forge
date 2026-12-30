/*
    The editor of a plugin made with Gin as ui.wasm, for circuit_forge_gin_editor(). GIN_PROCESSOR is the plugin's processor.

    The original editor runs on the original's processor, which never processes audio here. The kit's bridge carries the
    parameters and states, sync.h the oscilloscope's samples and the user's presets.

    The exports at the end are called from webclap-ui.js.
*/

#include <emscripten.h>

#include <bitset>

#include <wclap_juce/editor.h>
#include <wclap_juce/editor_bridge.h>

#include "WebFonts.h"
#include "sync.h"

EM_JS (void, wclap_js_send, (const void* data, int size), {
    const host = Module["webclapHost"];
    if (host && host.send) host.send (HEAPU8.slice (data, data + size));
});

namespace
{
void sendToHost (const void* data, size_t size) { wclap_js_send (data, (int) size); }

struct App : private juce::MidiKeyboardState::Listener
{
    App()
    {
        files.setShipped();
        bridge.onPluginFrame = [this] (juce::uint8 type, const juce::uint8* payload, size_t size) { receiveFrame (type, payload, size); };
        bridge.onRemoteState = [this] { knownProgram = getProgramName(); };
        for (auto* keyboard : gin_sync::getKeyboards (processor))
            keyboard->addListener (this);
        bridge.sendHello();
    }

    void createEditor()
    {
        if (auto instance = processor.state.getChildWithName ("instance"); instance.hasProperty ("editorScale"))
            if (! gin_sync::isScale ((float) instance["editorScale"]))
                instance.removeProperty ("editorScale", nullptr);

        editor.reset (processor.createEditorIfNeeded());
        editor->setTopLeftPosition (0, 0);
        lastWidth = editor->getWidth();
        lastHeight = editor->getHeight();
        juce::webclap::setDesktop (lastWidth, lastHeight, pixelRatio);

        editor->addToDesktop (0);
        editor->setVisible (true);
        bridge.sendResize (lastWidth, lastHeight);
    }

    void tick (double timeMs)
    {
        if (startTime < 0)
            startTime = timeMs;

        // Without an answer from the module after a second, it shows the defaults
        if (editor == nullptr && (bridge.getSnapshotsReceived() > 0 || timeMs - startTime > 1000.0))
            createEditor();

        // From the menu or the corner, or for a dialog that needs more room
        if (editor != nullptr && (editor->getWidth() != lastWidth || editor->getHeight() != lastHeight))
        {
            lastWidth = editor->getWidth();
            lastHeight = editor->getHeight();
            bridge.sendResize (lastWidth, lastHeight);

            if (auto* scaled = dynamic_cast<gin::ScaledPluginEditor*> (editor.get()))
            {
                const auto scale = (float) lastWidth / (float) scaled->editor->getWidth();
                gin_sync::setEditorScale (processor, scale);
                bridge.sendPluginFrame (gin_sync::kScale, reinterpret_cast<const juce::uint8*> (&scale), sizeof (scale));
            }
        }

        // The name of the chosen preset is in the state, but not a parameter
        if (const auto name = getProgramName(); name != knownProgram)
        {
            knownProgram = name;
            processor.updateHostDisplay (juce::AudioProcessorListener::ChangeDetails().withNonParameterStateChanged (true));
        }

        bridge.flush();

        if (hasUserFiles && timeMs - lastFiles > 100.0)
        {
            lastFiles = timeMs;
            files.sendChanges ([this] (const std::vector<uint8_t>& payload) { bridge.sendPluginFrame (gin_sync::kFile, payload.data(), payload.size()); }, 4 << 20);
        }
    }

    juce::ScopedJuceInitialiser_GUI juce;
    GIN_PROCESSOR processor;
    juce::webclap::ProcessorBridge bridge { processor, sendToHost };
    std::unique_ptr<juce::AudioProcessorEditor> editor;
    double pixelRatio = 1.0;

private:
    juce::String getProgramName() { return processor.getProgramName (processor.getCurrentProgram()); }

    void handleNoteOn (juce::MidiKeyboardState*, int channel, int key, float velocity) override  { sendKey (channel, key, juce::jlimit (0.01f, 1.0f, velocity)); }
    void handleNoteOff (juce::MidiKeyboardState*, int channel, int key, float) override          { sendKey (channel, key, 0.0f); }

    static size_t pressedIndex (int channel, int key) { return (size_t) ((channel - 1) * 128 + key); }

    void sendKey (int channel, int key, float velocity)
    {
        if (showing)
            return;
        pressed[pressedIndex (channel, key)] = velocity > 0.0f;
        juce::uint8 frame[gin_sync::keyFrameSize] = { (juce::uint8) channel, (juce::uint8) key };
        std::memcpy (frame + 2, &velocity, sizeof (velocity));
        bridge.sendPluginFrame (gin_sync::kKey, frame, sizeof (frame));
    }

    gin::ProcessorEditor* getGinEditor()
    {
        if (auto* scaled = dynamic_cast<gin::ScaledPluginEditor*> (editor.get()))
            return dynamic_cast<gin::ProcessorEditor*> (scaled->editor.get());
        return dynamic_cast<gin::ProcessorEditor*> (editor.get());
    }

    void receiveFrame (juce::uint8 type, const juce::uint8* payload, size_t size)
    {
        switch (type)
        {
            case gin_sync::kScope:
                scope.resize (size / sizeof (float));
                std::memcpy (scope.data(), payload, scope.size() * sizeof (float));
                gin_sync::writeScope (processor, scope);
                break;

            case gin_sync::kHeld:
            {
                const juce::ScopedValueSetter<bool> guard (showing, true);
                size_t at = 0;
                for (auto* keyboard : gin_sync::getKeyboards (processor))
                    for (int key = 0; key < 128 && at + 2 <= size; ++key, at += 2)
                    {
                        uint16_t channels;
                        std::memcpy (&channels, payload + at, 2);
                        for (int channel = 1; channel <= 16; ++channel)
                            if (const bool down = (channels >> (channel - 1)) & 1; ! pressed[pressedIndex (channel, key)] && down != keyboard->isNoteOn (channel, key))
                                down ? keyboard->noteOn (channel, key, 1.0f) : keyboard->noteOff (channel, key, 0.0f);
                    }
                break;
            }

            case gin_sync::kFile: files.receive (payload, size); break;

            case gin_sync::kFilesDone:
                hasUserFiles = true;
                processor.forgetSettings();
                processor.loadAllPrograms();
                if (auto* e = getGinEditor())
                    e->refreshProgramsList();
                break;

            default: break;
        }
    }

    wclap_juce::FileSync files { processor.getProgramDirectory().getParentDirectory() };
    juce::String knownProgram { getProgramName() };
    std::vector<float> scope;
    std::bitset<16 * 128> pressed; // here, so that a late frame of the module doesn't lift them
    int lastWidth = 0, lastHeight = 0;
    double startTime = -1.0, lastFiles = 0.0;
    bool hasUserFiles = false, showing = false;
};

App* app = nullptr;
} // namespace

extern "C"
{
EMSCRIPTEN_KEEPALIVE void wclap_ui_set_screen (int width, int height)
{
    juce::webclap::setScreenSize (width, height);
}

EMSCRIPTEN_KEEPALIVE int wclap_ui_init (double pixelRatio)
{
    if (app != nullptr)
        return 1;

    juce::webclap::registerFont (WebFonts::DejaVuSans_ttf, (size_t) WebFonts::DejaVuSans_ttfSize, true);
    juce::webclap::setDesktop (16, 16, pixelRatio);
    app = new App();
    app->pixelRatio = pixelRatio;
    return 1;
}

/** Returns the number of dirty rectangles to copy to the canvas. */
EMSCRIPTEN_KEEPALIVE int wclap_ui_frame (double timeMs)
{
    if (app == nullptr)
        return 0;

    const auto changed = juce::webclap::tick (timeMs);
    app->tick (timeMs);

    return changed ? (int) juce::webclap::getDirtyRects().size() : 0;
}

EMSCRIPTEN_KEEPALIVE void wclap_ui_set_desktop (int width, int height, double pixelRatio)
{
    if (app != nullptr)
        app->pixelRatio = pixelRatio;

    juce::webclap::setDesktop (width, height, pixelRatio);
}

EMSCRIPTEN_KEEPALIVE const uint8_t* wclap_ui_framebuffer() { return juce::webclap::getFramebuffer(); }
EMSCRIPTEN_KEEPALIVE int wclap_ui_framebuffer_width()      { return juce::webclap::getFramebufferWidth(); }
EMSCRIPTEN_KEEPALIVE int wclap_ui_framebuffer_height()     { return juce::webclap::getFramebufferHeight(); }

/** x, y, width, height per rectangle, physical pixels. */
EMSCRIPTEN_KEEPALIVE const int* wclap_ui_dirty_rects()
{
    return reinterpret_cast<const int*> (juce::webclap::getDirtyRects().data());
}

EMSCRIPTEN_KEEPALIVE void wclap_ui_mouse (int type, float x, float y, int buttons, int modifiers)
{
    juce::webclap::mouse ((juce::webclap::MouseEventType) type, x, y, buttons, modifiers);
}

EMSCRIPTEN_KEEPALIVE int wclap_ui_wheel (float x, float y, float deltaX, float deltaY, int isSmooth, int modifiers)
{
    return juce::webclap::wheel (x, y, deltaX, deltaY, isSmooth != 0, modifiers) ? 1 : 0;
}

EMSCRIPTEN_KEEPALIVE int wclap_ui_key (int isDown, int keyCode, int textCharacter, int modifiers)
{
    return juce::webclap::key (isDown != 0, keyCode, (juce::juce_wchar) textCharacter, modifiers) ? 1 : 0;
}

EMSCRIPTEN_KEEPALIVE void wclap_ui_focus (int hasFocus) { juce::webclap::focus (hasFocus != 0); }

EMSCRIPTEN_KEEPALIVE void wclap_ui_clipboard (const char* utf8)
{
    juce::webclap::setClipboardText (juce::String::fromUTF8 (utf8));
}

/** A protocol frame from the DSP side (relayed by the host). */
EMSCRIPTEN_KEEPALIVE void wclap_ui_receive (const uint8_t* data, int size)
{
    if (app != nullptr)
        app->bridge.receive (data, (size_t) size);
}

/** Parameter list as JSON, for test hosts that have no DSP module to ask. Not part of the protocol. */
EMSCRIPTEN_KEEPALIVE const char* wclap_ui_describe()
{
    static std::string json;

    if (app == nullptr)
        return "[]";

    juce::Array<juce::var> list;

    for (auto* parameter : app->processor.getParameters())
    {
        auto* object = new juce::DynamicObject();
        object->setProperty ("id", (juce::int64) juce::webclap::ProcessorBridge::clapIdFor (*parameter));
        object->setProperty ("name", parameter->getName (64));
        object->setProperty ("value", parameter->getValue());
        object->setProperty ("text", parameter->getCurrentValueAsText());
        list.add (juce::var (object));
    }

    json = juce::JSON::toString (juce::var (list), true).toStdString();
    return json.c_str();
}

/** Display text for a normalised value, for the same test hosts. */
EMSCRIPTEN_KEEPALIVE const char* wclap_ui_value_text (uint32_t clapId, double value)
{
    static std::string text;

    if (app == nullptr)
        return "";

    if (auto* parameter = app->bridge.findParameter (clapId))
        text = parameter->getText ((float) value, 32).toStdString();
    else
        text.clear();

    return text.c_str();
}
}
