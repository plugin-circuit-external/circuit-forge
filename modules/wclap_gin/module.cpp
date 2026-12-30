// A plugin made with Gin as module.wasm, for circuit_forge_gin_module(): the original's processor without its editor (GIN_HEADLESS),
// wrapped by wclap_juce/plugin.cpp. SynthPage is the module's end of sync.h. The GIN_... values come from circuit-forge-gin.cmake.

#include <wclap_juce/plugin.h>

#include <clap/plugin-features.h>

#include <bitset>

#include "sync.h"

namespace
{
struct SynthPage final : wclap_juce::PageExtension
{
    void opened() override
    {
        justOpened = true;
        if (files)
            files->forget();
        sendingFiles = true;
        held.clear();
    }

    void releaseHeld (juce::AudioProcessor& processor) override
    {
        for (size_t i = 0; keys.any() && i < keys.size(); ++i)
            if (keys[i])
                gin_sync::playKey (static_cast<GIN_PROCESSOR&> (processor), 1 + (int) (i / 128), (int) (i % 128), 0.0f);
        keys.reset();
    }

    void receive (juce::AudioProcessor& processor, uint8_t type, const void* payload, size_t size) override
    {
        if (type == gin_sync::kFile)
            getFiles (processor).receive (payload, size);

        if (float scale; type == gin_sync::kScale && size == sizeof (scale))
        {
            std::memcpy (&scale, payload, sizeof (scale));
            gin_sync::setEditorScale (static_cast<GIN_PROCESSOR&> (processor), scale);
            pageEditedState = true;
        }

        if (type == gin_sync::kKey && size == gin_sync::keyFrameSize)
        {
            const auto* bytes = static_cast<const uint8_t*> (payload);
            const int channel = bytes[0], key = bytes[1];
            float velocity;
            std::memcpy (&velocity, bytes + 2, sizeof (velocity));
            if (channel < 1 || channel > 16 || key > 127 || ! (velocity >= 0.0f && velocity <= 1.0f))
                return;
            keys[(size_t) ((channel - 1) * 128 + key)] = velocity > 0.0f;
            gin_sync::playKey (static_cast<GIN_PROCESSOR&> (processor), channel, key, velocity);
        }
    }

    void update (juce::AudioProcessor& processor, const Sender& send) override
    {
        if (sendingFiles && getFiles (processor).sendChanges ([&] (const std::vector<uint8_t>& payload) { send (gin_sync::kFile, payload.data(), payload.size()); }, 1 << 20))
        {
            sendingFiles = false;
            send (gin_sync::kFilesDone, nullptr, 0);
        }

        auto& plugin = static_cast<GIN_PROCESSOR&> (processor);
        if (std::exchange (justOpened, false))
            gin_sync::clearScope (plugin); // from before the page was there

        gin_sync::readScope (plugin, scope);
        if (! scope.empty())
            send (gin_sync::kScope, scope.data(), scope.size() * sizeof (float));

        if (auto now = gin_sync::getHeld (plugin); now != held)
        {
            held = std::move (now);
            send (gin_sync::kHeld, held.data(), held.size() * sizeof (uint16_t));
        }
    }

private:
    /** The folder of the user's presets and settings. */
    wclap_juce::FileSync& getFiles (juce::AudioProcessor& processor)
    {
        if (! files)
            files.emplace (static_cast<GIN_PROCESSOR&> (processor).getProgramDirectory().getParentDirectory());
        return *files;
    }

    bool justOpened = false, sendingFiles = false;
    std::vector<float> scope;
    std::vector<uint16_t> held;
    std::bitset<16 * 128> keys; // the page holds: channel * 128 + key
    std::optional<wclap_juce::FileSync> files;
};
} // namespace

std::unique_ptr<wclap_juce::PageExtension> wclap_juce::createPageExtension() { return std::make_unique<SynthPage>(); }

const wclap_juce::PluginInfo& wclap_juce::getPluginInfo()
{
    static const char* const features[] = { CLAP_PLUGIN_FEATURE_INSTRUMENT, CLAP_PLUGIN_FEATURE_SYNTHESIZER, GIN_FEATURE, nullptr };

    static const PluginInfo info {
        GIN_ID,
        JucePlugin_Name,
        JucePlugin_Manufacturer,
        JucePlugin_ManufacturerWebsite,
        JucePlugin_VersionString,
        GIN_DESCRIPTION,
        features,
        "/ui/index.html",
        GIN_WIDTH,
        GIN_HEIGHT
    };

    return info;
}
