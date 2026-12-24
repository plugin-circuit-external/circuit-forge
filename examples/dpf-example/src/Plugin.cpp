#include "DistrhoPlugin.hpp"

#include <atomic>
#include <cmath>

START_NAMESPACE_DISTRHO

class ExamplePlugin : public Plugin
{
public:
    ExamplePlugin() : Plugin(kParameterCount, 0, 1) {}

protected:
    const char* getLabel() const override { return "DpfExample"; }
    const char* getMaker() const override { return "circuit-forge"; }
    const char* getLicense() const override { return "MIT"; }
    uint32_t getVersion() const override { return d_version(1, 0, 0); }

    void initParameter(uint32_t index, Parameter& parameter) override
    {
        parameter.hints = kParameterIsAutomatable;
        switch (index)
        {
        case kGain:
            parameter.name = "Gain";
            parameter.symbol = "gain";
            parameter.unit = "dB";
            parameter.ranges = ParameterRanges(0.f, -60.f, 12.f);
            break;
        case kDrive:
            parameter.name = "Drive";
            parameter.symbol = "drive";
            parameter.ranges = ParameterRanges(0.2f, 0.f, 1.f);
            break;
        case kPeak:
            parameter.hints = kParameterIsOutput;
            parameter.name = "Peak";
            parameter.symbol = "peak";
            parameter.ranges = ParameterRanges(0.f, 0.f, 1.f);
            break;
        }
    }

    float getParameterValue(uint32_t index) const override { return values[index]; }
    void setParameterValue(uint32_t index, float value) override { values[index] = value; }

    void initState(uint32_t, State& state) override
    {
        state.key = "clicks";
        state.defaultValue = "0";
    }
    String getState(const char*) const override { return clicks; }
    void setState(const char*, const char* value) override { clicks = value; }

    void run(const float** inputs, float** outputs, uint32_t frames) override
    {
        const float gain = std::pow(10.f, values[kGain] / 20.f), drive = 1.f + 9.f * values[kDrive];
        float peak = 0.f;
        for (int channel = 0; channel < 2; ++channel)
            for (uint32_t i = 0; i < frames; ++i)
            {
                outputs[channel][i] = gain * std::tanh(drive * inputs[channel][i]);
                peak = std::max(peak, std::abs(outputs[channel][i]));
            }
        values[kPeak] = std::min(1.f, peak);
    }

private:
    std::atomic<float> values[kParameterCount] { 0.f, 0.2f, 0.f };
    String clicks { "0" };
};

Plugin* createPlugin() { return new ExamplePlugin; }

END_NAMESPACE_DISTRHO
