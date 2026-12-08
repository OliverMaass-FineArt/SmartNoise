#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "PluginProcessor.h"
#include "AbletonLookAndFeel.h"
#include <array>

namespace slatedsp
{

class NoiseVisualizerComponent : public juce::Component, private juce::Timer
{
public:
    explicit NoiseVisualizerComponent(SlateSmartNoiseAudioProcessor& proc);
    ~NoiseVisualizerComponent() override = default;

    void paint(juce::Graphics& g) override;
    void timerCallback() override;

private:
    SlateSmartNoiseAudioProcessor& processor;

    std::array<float, SpectralDenoiserDSP::kDisplayBins> inBinsDb {};
    std::array<float, SpectralDenoiserDSP::kDisplayBins> outBinsDb {};
    std::array<float, SpectralDenoiserDSP::kDisplayBins> noiseBinsDb {};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(NoiseVisualizerComponent)
};

} // namespace slatedsp
