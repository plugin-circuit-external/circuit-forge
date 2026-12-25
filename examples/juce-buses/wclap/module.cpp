#include <wclap_juce/plugin.h>

#include <clap/plugin-features.h>
#include <juce_audio_processors/juce_audio_processors.h>

namespace
{
/** Main output: half of the input. Second output: the sidechain, 1 added while the host plays at 120 bpm. Every note comes out
    again, an octave higher and at the same time. */
struct Buses final : juce::AudioProcessor
{
    Buses() : AudioProcessor (BusesProperties().withInput ("Input", juce::AudioChannelSet::stereo())
                                               .withInput ("Sidechain", juce::AudioChannelSet::mono(), false)
                                               .withOutput ("Output", juce::AudioChannelSet::stereo())
                                               .withOutput ("Second", juce::AudioChannelSet::mono())) {}

    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override
    {
        const auto position = getPlayHead()->getPosition();
        const auto offset = position && position->getIsPlaying() && position->getBpm() == 120.0 ? 1.0f : 0.0f;
        // Both third channels: the sidechain comes in where the second output goes out
        const auto sidechain = getBusBuffer (buffer, true, 1);
        auto second = getBusBuffer (buffer, false, 1);
        second.copyFrom (0, 0, sidechain, 0, 0, buffer.getNumSamples());
        juce::FloatVectorOperations::add (second.getWritePointer (0), offset, buffer.getNumSamples());
        getBusBuffer (buffer, false, 0).applyGain (0.5f);

        for (const auto event : midi) // in place, it allocates nothing
            const_cast<uint8_t*> (event.data)[1] += 12;
    }

    const juce::String getName() const override { return "Buses"; }
    void prepareToPlay (double, int) override {}
    void releaseResources() override {}
    double getTailLengthSeconds() const override { return 0; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return true; }
    bool hasEditor() const override { return false; }
    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override {}
    void setStateInformation (const void*, int) override {}
};
} // namespace

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Buses(); }

std::unique_ptr<wclap_juce::PageExtension> wclap_juce::createPageExtension() { return nullptr; }

const wclap_juce::PluginInfo& wclap_juce::getPluginInfo()
{
    static const char* const features[] = { CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, nullptr };
    static const PluginInfo info { "circuit-forge.juce-buses", "Buses", "circuit-forge", "", "1.0.0", "Test of the kit", features, nullptr, 0, 0, true };
    return info;
}
