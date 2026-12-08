#pragma once

#include <juce_dsp/juce_dsp.h>
#include "SmartNoiseEngineer.h"
#include <array>
#include <vector>

namespace slatedsp
{

struct RumbleHpfBiquad
{
    float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f, a1 = 0.0f, a2 = 0.0f;
    float z1[2] { 0.0f, 0.0f };
    float z2[2] { 0.0f, 0.0f };

    void reset()
    {
        z1[0] = z1[1] = 0.0f;
        z2[0] = z2[1] = 0.0f;
    }

    inline float processSample(int ch, float x) noexcept
    {
        const float y = b0 * x + z1[ch];
        z1[ch] = b1 * x - a1 * y + z2[ch];
        z2[ch] = b2 * x - a2 * y;
        return y;
    }

    void setHighPass(double fs, float freq);
};

class SpectralDenoiserDSP
{
public:
    static constexpr int kMaxFftOrder = 12; // 4096 samples (Mix HQ)
    static constexpr int kMaxFftSize  = 1 << kMaxFftOrder;
    static constexpr int kMaxNumBins  = (kMaxFftSize / 2) + 1;
    static constexpr int kDisplayBins = 64;

    void prepare(double sampleRate, int maxChannels);
    void reset();

    void setQualityMode(bool isMixHQ);
    int getLatencySamples() const noexcept { return activeFftSize; }

    void triggerLearnNoise(bool shouldLearn);
    bool isLearning() const noexcept { return learnFramesRemaining > 0; }
    float getLearnProgress() const noexcept;

    void process(juce::AudioBuffer<float>& buffer,
                 const NoiseParameters& params,
                 bool bypass,
                 bool noiseOnlyListen,
                 NoiseAnalysisSnapshot& outAnalysis,
                 float& outNoiseReducedDb,
                 float& outSnrGainDb,
                 float& outHarmonicProtectPct);

    void getDisplayCurves(std::array<float, kDisplayBins>& outInDb,
                          std::array<float, kDisplayBins>& outCleanedDb,
                          std::array<float, kDisplayBins>& outNoiseProfileDb);

private:
    double fs = 48000.0;
    bool mixHqMode = true;
    int activeFftOrder = 12;
    int activeFftSize = 4096;
    int activeHopSize = 1024;
    int numChannels = 2;

    juce::dsp::FFT fftMixHQ { 12 };
    juce::dsp::FFT fftLive  { 10 };

    std::vector<float> sqrtHannMix;
    std::vector<float> sqrtHannLive;

    // Sample-aligned circular WOLA buffers per channel
    std::array<std::vector<float>, 2> inRing;
    std::array<std::vector<float>, 2> outRing;
    std::array<std::vector<float>, 2> dryDelayRing;
    int ringPos = 0;
    int hopCounter = 0;

    std::vector<juce::dsp::Complex<float>> fftInL, fftOutL;
    std::vector<juce::dsp::Complex<float>> fftInR, fftOutR;
    float invScaleMix = 1.0f / 4096.0f;
    float invScaleLive = 1.0f / 1024.0f;
    float fwdNormMix = 1.0f / 4096.0f;
    float fwdNormLive = 1.0f / 1024.0f;

    // Per-bin spectral tracking arrays (up to 2049 bins)
    std::vector<float> noisePsd;
    std::vector<float> minTracker;
    std::vector<float> prevPostSnr;
    std::vector<float> prevGain;
    std::vector<float> currentGain;
    std::vector<float> curPower;
    std::vector<float> smoothPower;
    std::vector<float> harmonicMask;

    // Learn Noise capture & min-tracker startup state
    int settledFrames = 0;
    int learnTotalFrames = 64;
    int learnFramesRemaining = 0;
    bool hasManualProfile = false;
    std::vector<float> learnAccum;
    int learnAccumCount = 0;

    RumbleHpfBiquad rumbleHpf;

    // Display spectrum snapshots
    std::array<float, kDisplayBins> dispInDb {};
    std::array<float, kDisplayBins> dispOutDb {};
    std::array<float, kDisplayBins> dispNoiseDb {};

    float lastNoiseReducedDb = 0.0f;
    float lastSnrGainDb = 0.0f;
    float lastHarmonicProtectPct = 0.0f;
    NoiseAnalysisSnapshot lastAnalysis;

    void processStftFrame(const NoiseParameters& params);
};

} // namespace slatedsp
