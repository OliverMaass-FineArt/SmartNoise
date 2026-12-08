#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include "PluginProcessor.h"
#include "NoiseVisualizerComponent.h"
#include "AbletonLookAndFeel.h"
#include <array>
#include <memory>

class SlateSmartNoiseAudioProcessorEditor : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    explicit SlateSmartNoiseAudioProcessorEditor(SlateSmartNoiseAudioProcessor&);
    ~SlateSmartNoiseAudioProcessorEditor() override;

    void paint(juce::Graphics&) override;
    void resized() override;
    void timerCallback() override;

private:
    SlateSmartNoiseAudioProcessor& processor;
    slatedsp::AbletonLookAndFeel lookAndFeel;
    slatedsp::NoiseVisualizerComponent visualizer;

    juce::ComboBox qualityBox, presetBox;
    juce::TextButton learnBtn { "Learn Noise" }, noiseOnlyBtn { "Noise Only" }, bypassBtn { "Bypass" };

    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> qualityAtt, presetAtt;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> learnAtt, noiseOnlyAtt, bypassAtt;

    struct KnobSlot
    {
        juce::Slider slider;
        juce::Label label;
        juce::TextButton lockBtn { "Auto" };
        std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> sliderAtt;
        std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> lockAtt;
    };

    std::array<KnobSlot, 10> knobs;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(SlateSmartNoiseAudioProcessorEditor)
};
