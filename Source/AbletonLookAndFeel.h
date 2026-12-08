#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <cmath>

namespace slatedsp
{

class AbletonLookAndFeel : public juce::LookAndFeel_V4
{
public:
    static constexpr juce::uint32 kBgCanvas     = 0xff1e1f22;
    static constexpr juce::uint32 kBgWell       = 0xff16171a;
    static constexpr juce::uint32 kBgModule     = 0xff25272b;
    static constexpr juce::uint32 kBorderHair   = 0xff2e3035;
    static constexpr juce::uint32 kTextPrimary  = 0xffe6e8ec;
    static constexpr juce::uint32 kTextMuted    = 0xff949aa6;
    static constexpr juce::uint32 kCyanAccent   = 0xff00d4ff;
    static constexpr juce::uint32 kAmberAccent  = 0xffff9e2c;

    AbletonLookAndFeel()
    {
        setColour(juce::ResizableWindow::backgroundColourId, juce::Colour(kBgCanvas));
        setColour(juce::Label::textColourId, juce::Colour(kTextPrimary));
        setColour(juce::ComboBox::backgroundColourId, juce::Colour(kBgModule));
        setColour(juce::ComboBox::outlineColourId, juce::Colour(kBorderHair));
        setColour(juce::ComboBox::textColourId, juce::Colour(kTextPrimary));
    }

    void drawRotarySlider(juce::Graphics& g, int x, int y, int width, int height,
                          float sliderPos, float rotaryStartAngle, float rotaryEndAngle,
                          juce::Slider& slider) override
    {
        const bool isLocked = slider.getProperties().getWithDefault("isLocked", false);
        const auto accent = isLocked ? juce::Colour(kAmberAccent) : juce::Colour(kCyanAccent);

        const float radius = static_cast<float>(juce::jmin(width, height)) * 0.40f;
        const float cx = static_cast<float>(x) + static_cast<float>(width) * 0.5f;
        const float cy = static_cast<float>(y) + static_cast<float>(height) * 0.5f;
        const float angle = rotaryStartAngle + sliderPos * (rotaryEndAngle - rotaryStartAngle);

        g.setColour(juce::Colour(kBgWell));
        g.fillEllipse(cx - radius, cy - radius, radius * 2.0f, radius * 2.0f);
        g.setColour(juce::Colour(kBorderHair));
        g.drawEllipse(cx - radius, cy - radius, radius * 2.0f, radius * 2.0f, 1.0f);

        juce::Path trackArc;
        trackArc.addCentredArc(cx, cy, radius + 4.0f, radius + 4.0f, 0.0f, rotaryStartAngle, rotaryEndAngle, true);
        g.setColour(juce::Colour(kBorderHair));
        g.strokePath(trackArc, juce::PathStrokeType(2.5f, juce::PathStrokeType::curved, juce::PathStrokeType::butt));

        juce::Path valueArc;
        valueArc.addCentredArc(cx, cy, radius + 4.0f, radius + 4.0f, 0.0f, rotaryStartAngle, angle, true);
        g.setColour(accent);
        g.strokePath(valueArc, juce::PathStrokeType(2.8f, juce::PathStrokeType::curved, juce::PathStrokeType::butt));

        juce::Path pointer;
        pointer.addRectangle(-1.2f, -radius + 3.0f, 2.4f, radius * 0.45f);
        pointer.applyTransform(juce::AffineTransform::rotation(angle).translated(cx, cy));
        g.setColour(juce::Colour(kTextPrimary));
        g.fillPath(pointer);
    }
};

} // namespace slatedsp
