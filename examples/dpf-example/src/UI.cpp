#include "DistrhoUI.hpp"
#include "ImageWidgets.hpp"

#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

START_NAMESPACE_DISTRHO

namespace
{
constexpr uint kKnob = 80;

/** A knob as image, as plugins with artwork have it. */
const char* knobPixels()
{
    static const auto pixels = []
    {
        std::vector<char> p(kKnob * kKnob * 4);
        for (uint y = 0; y < kKnob; ++y)
            for (uint x = 0; x < kKnob; ++x)
            {
                const float dx = x - kKnob / 2.f + 0.5f, dy = y - kKnob / 2.f + 0.5f;
                const bool inside = dx * dx + dy * dy < 39.f * 39.f, pointer = std::abs(dx) < 3.f && dy < -14.f;
                auto* const px = &p[(y * kKnob + x) * 4];
                px[0] = px[1] = px[2] = char(pointer ? 240 : 70 + y / 2);
                px[3] = char(inside ? 255 : 0);
            }
        return p;
    }();
    return pixels.data();
}
}

class ExampleUI : public UI, public ImageKnob::Callback
{
public:
    ExampleUI()
        : UI(DISTRHO_UI_DEFAULT_WIDTH, DISTRHO_UI_DEFAULT_HEIGHT, true), // true: DGL scales everything on high-DPI screens
          gain(this, Image(knobPixels(), kKnob, kKnob, kImageFormatRGBA)),
          drive(this, Image(knobPixels(), kKnob, kKnob, kImageFormatRGBA))
    {
        loadSharedResources();
        int x = 40;
        for (auto* const knob : { &gain, &drive })
        {
            knob->setAbsolutePos(x, 60);
            knob->setRotationAngle(270);
            knob->setCallback(this);
            x += 110;
        }
        gain.setId(kGain);
        gain.setRange(-60.f, 12.f);
        gain.setValue(0.f);
        drive.setId(kDrive);
        drive.setRange(0.f, 1.f);
        drive.setValue(0.2f);
    }

protected:
    void parameterChanged(uint32_t index, float value) override
    {
        if (index == kGain) gain.setValue(value);
        if (index == kDrive) drive.setValue(value);
        if (index == kPeak) peak = value;
        repaint();
    }

    void stateChanged(const char* key, const char* value) override
    {
        if (std::strcmp(key, "clicks") == 0) clicks = std::atoi(value);
        else typed = value;
        repaint();
    }

    void onNanoDisplay() override
    {
        beginPath();
        rect(0, 0, getWidth(), getHeight());
        fillPaint(linearGradient(0, 0, 0, getHeight(), Color(52, 58, 70), Color(28, 30, 36)));
        fill();
        fillColor(Color(230, 230, 230));
        fontSize(16);
        textAlign(ALIGN_CENTER | ALIGN_MIDDLE);
        text(80, 160, "Gain", nullptr);
        text(190, 160, "Drive", nullptr);
        text(getWidth() / 2.f, 25, "DPF Example", nullptr);
        text(getWidth() / 2.f, 198, (typed.empty() ? "Clicks: " + std::to_string(clicks) : typed).c_str(), nullptr);
        beginPath(); // translucent: shows the page if the canvas isn't opaque
        roundedRect(30, 48, 210, 125, 8);
        fillColor(Color(255, 255, 255, 0.12f));
        fill();
        beginPath();
        roundedRect(290, 60, 20, 80, 3);
        fillColor(Color(18, 18, 20));
        fill();
        beginPath();
        rect(292, 62 + 76 * (1.f - peak), 16, 76 * peak);
        fillColor(Color(90, 200, 120));
        fill();
    }

    bool onMouse(const MouseEvent& event) override
    {
        if (UI::onMouse(event)) return true;
        if (!event.press || event.pos.getY() < 180) return false;
        setState("clicks", String(++clicks));
        repaint();
        return true;
    }

    // A small text field, always in focus: characters, Backspace, copy and paste
    bool onCharacterInput(const CharacterInputEvent& event) override
    {
        if ((event.mod & (kModifierControl | kModifierAlt)) == 0) setText(typed + event.string);
        return true;
    }

    bool onKeyboard(const KeyboardEvent& event) override
    {
        if (!event.press) return false;
        if (event.key == kKeyBackspace && !typed.empty())
        {
            auto end = typed.size() - 1;
            while (end > 0 && (typed[end] & 0xc0) == 0x80) --end; // the bytes after the first of a character
            setText(typed.substr(0, end));
        }
        else if (event.mod == kModifierControl && event.key == 'c')
            setClipboard(nullptr, typed.c_str(), typed.size() + 1);
        else if (event.mod == kModifierControl && event.key == 'v')
        {
            size_t size = 0;
            if (const void* const data = getClipboard(size)) setText(typed + std::string(static_cast<const char*>(data), size));
        }
        else return false;
        return true;
    }

    void imageKnobDragStarted(ImageKnob* knob) override { editParameter(knob->getId(), true); }
    void imageKnobDragFinished(ImageKnob* knob) override { editParameter(knob->getId(), false); }
    void imageKnobValueChanged(ImageKnob* knob, float value) override { setParameterValue(knob->getId(), value); }

private:
    void setText(const std::string& text)
    {
        typed = text;
        setState("text", typed.c_str());
        repaint();
    }

    ImageKnob gain, drive;
    float peak = 0.f;
    int clicks = 0;
    std::string typed;
};

UI* createUI() { return new ExampleUI; }

END_NAMESPACE_DISTRHO
