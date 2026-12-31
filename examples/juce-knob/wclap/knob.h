// The processor, for both sides: a gain
#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

struct Knob final : juce::AudioProcessor
{
    Knob() : AudioProcessor (BusesProperties().withInput ("Input", juce::AudioChannelSet::stereo()).withOutput ("Output", juce::AudioChannelSet::stereo()))
    {
        addParameter (gain = new juce::AudioParameterFloat ({ "gain", 1 }, "Gain", 0.0f, 1.0f, 0.5f));
    }

    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override { buffer.applyGain (*gain); }
    const juce::String getName() const override { return "Knob"; }
    void prepareToPlay (double, int) override {}
    void releaseResources() override {}
    double getTailLengthSeconds() const override { return 0; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool hasEditor() const override { return true; }
    juce::AudioProcessorEditor* createEditor() override { return nullptr; } // editor.cpp has it
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& state) override
    {
        const auto value = gain->get();
        state.append (&value, sizeof (value));
    }

    void setStateInformation (const void* data, int size) override
    {
        if (float value = 0.0f; size == sizeof (value))
        {
            std::memcpy (&value, data, sizeof (value));
            gain->setValueNotifyingHost (value);
        }
    }

    juce::AudioParameterFloat* gain;
};
