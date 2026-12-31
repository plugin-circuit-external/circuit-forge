#include <wclap_juce/plugin.h>

#include <clap/plugin-features.h>

#include "knob.h"

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Knob(); }

std::unique_ptr<wclap_juce::PageExtension> wclap_juce::createPageExtension() { return nullptr; }

const wclap_juce::PluginInfo& wclap_juce::getPluginInfo()
{
    static const char* const features[] = { CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, nullptr };
    static const PluginInfo info { "circuit-forge.juce-knob", "Knob", "circuit-forge", "", "1.0.0", "Test of the kit", features, "/ui/index.html", 200, 200 };
    return info;
}
