#include "PluginProcessor.h"
#include "PluginEditor.h"
#include <algorithm>
#include <cmath>
#include <vector>

OMsSmartNoiseAudioProcessor::OMsSmartNoiseAudioProcessor()
    : AudioProcessor(BusesProperties()
                         .withInput("Input", juce::AudioChannelSet::stereo(), true)
                         .withOutput("Output", juce::AudioChannelSet::stereo(), true)),
      apvts(*this, nullptr, "PARAMETERS", createParameterLayout())
{
}

juce::AudioProcessorValueTreeState::ParameterLayout OMsSmartNoiseAudioProcessor::createParameterLayout()
{
    std::vector<std::unique_ptr<juce::RangedAudioParameter>> params;

    params.push_back(std::make_unique<juce::AudioParameterChoice>(
        "qualityMode", "Quality Mode", juce::StringArray { "Mix HQ (4096-pt)", "Live (1024-pt)" }, 0));
    params.push_back(std::make_unique<juce::AudioParameterChoice>(
        "preset", "Profile",
        juce::StringArray { "Handpan Solo", "Acoustic Guitar", "Spoken Voice", "Room + Fan" },
        0));

    params.push_back(std::make_unique<juce::AudioParameterBool>("learnNoise", "Learn Noise", false));
    params.push_back(std::make_unique<juce::AudioParameterBool>("noiseOnly", "Noise Only", false));
    params.push_back(std::make_unique<juce::AudioParameterBool>("bypass", "Bypass", false));

    params.push_back(std::make_unique<juce::AudioParameterFloat>("smartIntensity", "Smart Amt", 0.0f, 100.0f, 85.0f));
    params.push_back(std::make_unique<juce::AudioParameterFloat>("reduction", "Reduction", 0.0f, 36.0f, 18.0f));
    params.push_back(std::make_unique<juce::AudioParameterFloat>("sensitivity", "Sensitivity", 0.4f, 2.2f, 1.0f));
    params.push_back(std::make_unique<juce::AudioParameterFloat>("tailPreserve", "Tail Preserve", 0.0f, 100.0f, 88.0f));
    params.push_back(std::make_unique<juce::AudioParameterFloat>("smoothing", "Smoothing", 0.0f, 100.0f, 75.0f));
    params.push_back(std::make_unique<juce::AudioParameterFloat>("deHissTilt", "De-Hiss Tilt", 0.0f, 8.0f, 2.5f));
    params.push_back(std::make_unique<juce::AudioParameterFloat>("rumbleHpf", "Rumble HPF", 20.0f, 140.0f, 55.0f));
    params.push_back(std::make_unique<juce::AudioParameterFloat>("naturalFloor", "Natural Floor", -48.0f, -12.0f, -28.0f));
    params.push_back(std::make_unique<juce::AudioParameterFloat>("breathGuard", "Breath Guard", 0.0f, 100.0f, 45.0f));
    params.push_back(std::make_unique<juce::AudioParameterFloat>("mix", "Mix", 0.0f, 100.0f, 100.0f));

    for (const auto& lockId : { "lock_reduction", "lock_sensitivity", "lock_tailPreserve",
                                "lock_smoothing", "lock_deHissTilt", "lock_rumbleHpf",
                                "lock_naturalFloor", "lock_breathGuard", "lock_mix" })
    {
        params.push_back(std::make_unique<juce::AudioParameterBool>(lockId, lockId, false));
    }

    return { params.begin(), params.end() };
}

void OMsSmartNoiseAudioProcessor::prepareToPlay(double sampleRate, int /*samplesPerBlock*/)
{
    const bool isMixHQ = (*apvts.getRawParameterValue("qualityMode") < 0.5f);
    denoiser.prepare(sampleRate, getTotalNumInputChannels());
    denoiser.setQualityMode(isMixHQ);
    engineer.prepare(sampleRate);
    setLatencySamples(denoiser.getLatencySamples());
}

void OMsSmartNoiseAudioProcessor::releaseResources()
{
    denoiser.reset();
    engineer.reset();
}

bool OMsSmartNoiseAudioProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const
{
    const auto mainIn = layouts.getMainInputChannelSet();
    const auto mainOut = layouts.getMainOutputChannelSet();
    return mainIn == mainOut
        && (mainIn == juce::AudioChannelSet::stereo() || mainIn == juce::AudioChannelSet::mono());
}

void OMsSmartNoiseAudioProcessor::updateParameterFromEngineer(const juce::String& paramId, float value)
{
    if (auto* p = apvts.getParameter(paramId))
    {
        const float norm = p->convertTo0to1(value);
        if (std::abs(p->getValue() - norm) > 0.0015f)
            p->setValueNotifyingHost(norm);
    }
}

void OMsSmartNoiseAudioProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;
    const int nCh = buffer.getNumChannels();
    const int nSmp = buffer.getNumSamples();
    if (nCh == 0 || nSmp == 0)
        return;

    const bool isMixHQ = (*apvts.getRawParameterValue("qualityMode") < 0.5f);
    denoiser.setQualityMode(isMixHQ);
    const int targetLatency = denoiser.getLatencySamples();
    if (getLatencySamples() != targetLatency)
        setLatencySamples(targetLatency);

    const bool learnPressed = (*apvts.getRawParameterValue("learnNoise") > 0.5f);
    if (learnPressed && !prevLearnBtn)
        denoiser.triggerLearnNoise(true);
    else if (!learnPressed && prevLearnBtn && denoiser.isLearning())
        denoiser.triggerLearnNoise(false);
    prevLearnBtn = learnPressed;

    if (!denoiser.isLearning() && learnPressed)
        updateParameterFromEngineer("learnNoise", 0.0f);

    float inPeak = 0.0f;
    for (int c = 0; c < nCh; ++c)
    {
        const float* ptr = buffer.getReadPointer(c);
        for (int i = 0; i < nSmp; ++i)
            inPeak = std::max(inPeak, std::abs(ptr[i]));
    }
    uiInputPeakDb.store(juce::Decibels::gainToDecibels(inPeak, -72.0f));

    slatedsp::NoiseEngineerConfig engCfg;
    engCfg.presetIndex = static_cast<int>(*apvts.getRawParameterValue("preset"));
    engCfg.smartIntensity = *apvts.getRawParameterValue("smartIntensity") * 0.01f;

    slatedsp::NoiseParameters manualVals;
    manualVals.reductionDb     = *apvts.getRawParameterValue("reduction");
    manualVals.sensitivity     = *apvts.getRawParameterValue("sensitivity");
    manualVals.tailPreservePct = *apvts.getRawParameterValue("tailPreserve");
    manualVals.smoothingPct    = *apvts.getRawParameterValue("smoothing");
    manualVals.deHissTiltDb    = *apvts.getRawParameterValue("deHissTilt");
    manualVals.rumbleHpfHz     = *apvts.getRawParameterValue("rumbleHpf");
    manualVals.naturalFloorDb  = *apvts.getRawParameterValue("naturalFloor");
    manualVals.breathGuardPct  = *apvts.getRawParameterValue("breathGuard");
    manualVals.mixPct          = *apvts.getRawParameterValue("mix");

    slatedsp::NoiseLocks locks;
    locks.reduction    = *apvts.getRawParameterValue("lock_reduction") > 0.5f;
    locks.sensitivity  = *apvts.getRawParameterValue("lock_sensitivity") > 0.5f;
    locks.tailPreserve = *apvts.getRawParameterValue("lock_tailPreserve") > 0.5f;
    locks.smoothing    = *apvts.getRawParameterValue("lock_smoothing") > 0.5f;
    locks.deHissTilt   = *apvts.getRawParameterValue("lock_deHissTilt") > 0.5f;
    locks.rumbleHpf    = *apvts.getRawParameterValue("lock_rumbleHpf") > 0.5f;
    locks.naturalFloor = *apvts.getRawParameterValue("lock_naturalFloor") > 0.5f;
    locks.breathGuard  = *apvts.getRawParameterValue("lock_breathGuard") > 0.5f;
    locks.mix          = *apvts.getRawParameterValue("lock_mix") > 0.5f;

    const double blockSec = static_cast<double>(nSmp) / std::max(getSampleRate(), 8000.0);
    const auto active = engineer.computeOptimalParameters(lastAnalysis, engCfg, manualVals, locks, blockSec);

    if (!locks.reduction)    updateParameterFromEngineer("reduction", active.reductionDb);
    if (!locks.sensitivity)  updateParameterFromEngineer("sensitivity", active.sensitivity);
    if (!locks.tailPreserve) updateParameterFromEngineer("tailPreserve", active.tailPreservePct);
    if (!locks.smoothing)    updateParameterFromEngineer("smoothing", active.smoothingPct);
    if (!locks.deHissTilt)   updateParameterFromEngineer("deHissTilt", active.deHissTiltDb);
    if (!locks.rumbleHpf)    updateParameterFromEngineer("rumbleHpf", active.rumbleHpfHz);
    if (!locks.naturalFloor) updateParameterFromEngineer("naturalFloor", active.naturalFloorDb);
    if (!locks.breathGuard)  updateParameterFromEngineer("breathGuard", active.breathGuardPct);
    if (!locks.mix)          updateParameterFromEngineer("mix", active.mixPct);

    const bool bypass = (*apvts.getRawParameterValue("bypass") > 0.5f);
    const bool noiseOnly = (*apvts.getRawParameterValue("noiseOnly") > 0.5f);

    float noiseRedDb = 0.0f, snrGainDb = 0.0f, harmPct = 0.0f;
    denoiser.process(buffer, active, bypass, noiseOnly, lastAnalysis, noiseRedDb, snrGainDb, harmPct);

    uiNoiseReducedDb.store(noiseRedDb);
    uiSnrGainDb.store(snrGainDb);
    uiHarmonicProtectPct.store(harmPct);
    uiIsLearning.store(denoiser.isLearning());
    uiLearnProgress.store(denoiser.getLearnProgress());

    float outPeak = 0.0f;
    for (int c = 0; c < nCh; ++c)
    {
        const float* ptr = buffer.getReadPointer(c);
        for (int i = 0; i < nSmp; ++i)
            outPeak = std::max(outPeak, std::abs(ptr[i]));
    }
    uiOutputPeakDb.store(juce::Decibels::gainToDecibels(outPeak, -72.0f));
}

juce::AudioProcessorEditor* OMsSmartNoiseAudioProcessor::createEditor()
{
    return new OMsSmartNoiseAudioProcessorEditor(*this);
}

void OMsSmartNoiseAudioProcessor::getStateInformation(juce::MemoryBlock& destData)
{
    auto state = apvts.copyState();
    std::unique_ptr<juce::XmlElement> xml(state.createXml());
    copyXmlToBinary(*xml, destData);
}

void OMsSmartNoiseAudioProcessor::setStateInformation(const void* data, int sizeInBytes)
{
    std::unique_ptr<juce::XmlElement> xmlState(getXmlFromBinary(data, sizeInBytes));
    if (xmlState && xmlState->hasTagName(apvts.state.getType()))
        apvts.replaceState(juce::ValueTree::fromXml(*xmlState));
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new OMsSmartNoiseAudioProcessor();
}
