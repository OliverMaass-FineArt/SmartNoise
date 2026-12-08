#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include "SpectralDenoiserDSP.h"
#include "SmartNoiseEngineer.h"
#include <atomic>

class SlateSmartNoiseAudioProcessor : public juce::AudioProcessor
{
public:
    SlateSmartNoiseAudioProcessor();
    ~SlateSmartNoiseAudioProcessor() override = default;

    void prepareToPlay(double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    bool isBusesLayoutSupported(const BusesLayout& layouts) const override;
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return JucePlugin_Name; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 0.1; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}

    void getStateInformation(juce::MemoryBlock& destData) override;
    void setStateInformation(const void* data, int sizeInBytes) override;

    juce::AudioProcessorValueTreeState apvts;
    static juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout();

    slatedsp::SpectralDenoiserDSP& getDenoiser() { return denoiser; }

    std::atomic<float> uiNoiseReducedDb { 0.0f };
    std::atomic<float> uiSnrGainDb { 0.0f };
    std::atomic<float> uiHarmonicProtectPct { 0.0f };
    std::atomic<float> uiInputPeakDb { -72.0f };
    std::atomic<float> uiOutputPeakDb { -72.0f };
    std::atomic<float> uiLearnProgress { 0.0f };
    std::atomic<bool>  uiIsLearning { false };

private:
    slatedsp::SpectralDenoiserDSP denoiser;
    slatedsp::SmartNoiseEngineer engineer;
    slatedsp::NoiseAnalysisSnapshot lastAnalysis;
    bool prevLearnBtn = false;

    void updateParameterFromEngineer(const juce::String& paramId, float value);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(SlateSmartNoiseAudioProcessor)
};
