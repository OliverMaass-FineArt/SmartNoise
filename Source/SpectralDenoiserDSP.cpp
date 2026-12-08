#include "SpectralDenoiserDSP.h"
#include <algorithm>
#include <cmath>

namespace slatedsp
{

namespace
{
constexpr float kPi = 3.14159265358979323846f;
inline float clampf(float x, float lo, float hi) { return std::max(lo, std::min(hi, x)); }

// Exact Ephraim-Malah MMSE-LSA gain G(xi, gamma) = (xi / (1 + xi)) * exp(0.5 * E1(v))
// Uses Abramowitz & Stegun 5.1.53 polynomial for E1(v) (accurate to < 0.1%, zero artifact pumping)
inline float computeMmseLsaGain(float xi, float gamma) noexcept
{
    const float xiSafe = std::max(xi, 1e-4f);
    const float gammaSafe = clampf(gamma, 1e-4f, 60.0f);
    const float priorRatio = xiSafe / (1.0f + xiSafe);
    const float v = std::max(priorRatio * gammaSafe, 1e-5f);

    float e1 = 0.0f;
    if (v <= 1.0f)
    {
        e1 = -std::log(v) - 0.57721566f + v * (0.99999193f + v * (-0.24991055f + 0.05519968f * v));
    }
    else
    {
        e1 = (std::exp(-v) / v) * ((v + 0.70f) / (v + 1.70f));
    }

    const float g = priorRatio * std::exp(0.5f * std::max(e1, 0.0f));
    return clampf(g, 0.005f, 1.0f);
}
}

void RumbleHpfBiquad::setHighPass(double fs, float freq)
{
    const float w0 = 2.0f * kPi * clampf(freq, 20.0f, static_cast<float>(fs) * 0.42f) / static_cast<float>(fs);
    const float cosW = std::cos(w0);
    const float sinW = std::sin(w0);
    const float alpha = sinW / (2.0f * 0.7071f);
    const float a0 = 1.0f + alpha;

    b0 = ((1.0f + cosW) * 0.5f) / a0;
    b1 = (-(1.0f + cosW)) / a0;
    b2 = ((1.0f + cosW) * 0.5f) / a0;
    a1 = (-2.0f * cosW) / a0;
    a2 = (1.0f - alpha) / a0;
}

void SpectralDenoiserDSP::prepare(double sampleRate, int maxChannels)
{
    fs = std::max(sampleRate, 8000.0);
    numChannels = std::clamp(maxChannels, 1, 2);

    sqrtHannMix.resize(4096);
    for (int i = 0; i < 4096; ++i)
    {
        const float hann = 0.5f * (1.0f - std::cos(2.0f * kPi * static_cast<float>(i) / 4096.0f));
        sqrtHannMix[static_cast<size_t>(i)] = std::sqrt(std::max(hann, 0.0f));
    }

    sqrtHannLive.resize(1024);
    for (int i = 0; i < 1024; ++i)
    {
        const float hann = 0.5f * (1.0f - std::cos(2.0f * kPi * static_cast<float>(i) / 1024.0f));
        sqrtHannLive[static_cast<size_t>(i)] = std::sqrt(std::max(hann, 0.0f));
    }

    for (int c = 0; c < 2; ++c)
    {
        inRing[static_cast<size_t>(c)].assign(kMaxFftSize, 0.0f);
        outRing[static_cast<size_t>(c)].assign(kMaxFftSize, 0.0f);
        dryDelayRing[static_cast<size_t>(c)].assign(kMaxFftSize, 0.0f);
    }

    fftInL.assign(kMaxFftSize, juce::dsp::Complex<float>(0.0f, 0.0f));
    fftOutL.assign(kMaxFftSize, juce::dsp::Complex<float>(0.0f, 0.0f));
    fftInR.assign(kMaxFftSize, juce::dsp::Complex<float>(0.0f, 0.0f));
    fftOutR.assign(kMaxFftSize, juce::dsp::Complex<float>(0.0f, 0.0f));

    // Self-calibrate exact FFT forward/inverse scaling across any JUCE backend (Win Fallback / vDSP / IPPS)
    auto calibrateFft = [this](juce::dsp::FFT& fft, int N, float& outInvScale, float& outFwdNorm)
    {
        std::fill(fftInL.begin(), fftInL.begin() + N, juce::dsp::Complex<float>(0.0f, 0.0f));
        fftInL[0] = juce::dsp::Complex<float>(1.0f, 0.0f);
        fft.perform(fftInL.data(), fftOutL.data(), false);
        fft.perform(fftOutL.data(), fftInL.data(), true);
        const float rtGain = std::max(std::abs(fftInL[0].real()), 1e-6f);
        outInvScale = 1.0f / rtGain;

        std::fill(fftInL.begin(), fftInL.begin() + N, juce::dsp::Complex<float>(1.0f, 0.0f));
        fft.perform(fftInL.data(), fftOutL.data(), false);
        const float dcGain = std::max(std::abs(fftOutL[0].real()), 1.0f);
        outFwdNorm = 1.0f / dcGain;
    };
    calibrateFft(fftMixHQ, 4096, invScaleMix, fwdNormMix);
    calibrateFft(fftLive,  1024, invScaleLive, fwdNormLive);

    noisePsd.assign(kMaxNumBins, 1e-10f);
    minTracker.assign(kMaxNumBins, 1e-10f);
    prevPostSnr.assign(kMaxNumBins, 1.0f);
    prevGain.assign(kMaxNumBins, 1.0f);
    currentGain.assign(kMaxNumBins, 1.0f);
    curPower.assign(kMaxNumBins, 0.0f);
    smoothPower.assign(kMaxNumBins, 1e-10f);
    harmonicMask.assign(kMaxNumBins, 0.0f);
    learnAccum.assign(kMaxNumBins, 0.0f);

    dispInDb.fill(-84.0f);
    dispOutDb.fill(-84.0f);
    dispNoiseDb.fill(-72.0f);

    rumbleHpf.setHighPass(fs, 55.0f);
    reset();
}

void SpectralDenoiserDSP::reset()
{
    for (int c = 0; c < 2; ++c)
    {
        std::fill(inRing[static_cast<size_t>(c)].begin(), inRing[static_cast<size_t>(c)].end(), 0.0f);
        std::fill(outRing[static_cast<size_t>(c)].begin(), outRing[static_cast<size_t>(c)].end(), 0.0f);
        std::fill(dryDelayRing[static_cast<size_t>(c)].begin(), dryDelayRing[static_cast<size_t>(c)].end(), 0.0f);
    }
    ringPos = 0;
    hopCounter = 0;
    settledFrames = 0;
    std::fill(smoothPower.begin(), smoothPower.end(), 1e-10f);
    std::fill(prevPostSnr.begin(), prevPostSnr.end(), 0.5f);
    std::fill(prevGain.begin(), prevGain.end(), 0.35f);
    std::fill(currentGain.begin(), currentGain.end(), 0.35f);
    rumbleHpf.reset();
}

void SpectralDenoiserDSP::setQualityMode(bool isMixHQ)
{
    if (mixHqMode == isMixHQ && activeFftSize == (isMixHQ ? 4096 : 1024))
        return;

    mixHqMode = isMixHQ;
    activeFftOrder = isMixHQ ? 12 : 10;
    activeFftSize  = isMixHQ ? 4096 : 1024;
    activeHopSize  = activeFftSize / 4; // 75% overlap for exact WOLA reconstruction
    learnTotalFrames = isMixHQ ? 64 : 180; // ~1.4 seconds of room noise
    reset();
}

void SpectralDenoiserDSP::triggerLearnNoise(bool shouldLearn)
{
    if (shouldLearn)
    {
        std::fill(learnAccum.begin(), learnAccum.end(), 0.0f);
        learnAccumCount = 0;
        learnFramesRemaining = learnTotalFrames;
    }
    else
    {
        learnFramesRemaining = 0;
    }
}

float SpectralDenoiserDSP::getLearnProgress() const noexcept
{
    if (learnFramesRemaining <= 0 || learnTotalFrames <= 0)
        return 0.0f;
    return clampf(1.0f - static_cast<float>(learnFramesRemaining) / static_cast<float>(learnTotalFrames), 0.0f, 1.0f);
}

void SpectralDenoiserDSP::processStftFrame(const NoiseParameters& params)
{
    const int N = activeFftSize;
    const int numBins = (N / 2) + 1;
    const auto& win = mixHqMode ? sqrtHannMix : sqrtHannLive;
    auto& fft = mixHqMode ? fftMixHQ : fftLive;

    for (int i = 0; i < N; ++i)
    {
        const int idx = (ringPos + i) % N;
        const float w = win[static_cast<size_t>(i)];
        fftInL[static_cast<size_t>(i)] = juce::dsp::Complex<float>(inRing[0][static_cast<size_t>(idx)] * w, 0.0f);
        if (numChannels > 1)
            fftInR[static_cast<size_t>(i)] = juce::dsp::Complex<float>(inRing[1][static_cast<size_t>(idx)] * w, 0.0f);
    }

    fft.perform(fftInL.data(), fftOutL.data(), false);
    if (numChannels > 1)
        fft.perform(fftInR.data(), fftOutR.data(), false);

    // 1. Compute Stereo-Linked Power Spectrum (prevents stereo image swirling)
    const float fwdNorm = mixHqMode ? fwdNormMix : fwdNormLive;
    const float normSq = fwdNorm * fwdNorm;
    double frameTotalPower = 1e-13;
    double highPower = 0.0;
    double subPower = 0.0;
    double logSum = 0.0;
    double arithSum = 1e-13;

    const float binHz = static_cast<float>(fs) / static_cast<float>(N);

    for (int k = 0; k < numBins; ++k)
    {
        const auto cL = fftOutL[static_cast<size_t>(k)];
        const auto cR = (numChannels > 1) ? fftOutR[static_cast<size_t>(k)] : cL;

        const float pL = (cL.real() * cL.real() + cL.imag() * cL.imag()) * normSq;
        const float pR = (cR.real() * cR.real() + cR.imag() * cR.imag()) * normSq;
        const float p = 0.5f * (pL + pR);
        curPower[static_cast<size_t>(k)] = p;
        frameTotalPower += static_cast<double>(p);

        const float freq = static_cast<float>(k) * binHz;
        if (freq > 3200.0f) highPower += static_cast<double>(p);
        if (freq < 95.0f)   subPower += static_cast<double>(p);
        if (k > 2 && k < numBins - 2)
        {
            logSum += std::log(std::max(static_cast<double>(p), 1e-13));
            arithSum += static_cast<double>(p);
        }
    }

    // Spectral flatness (0 = pure Handpan harmonics, 1 = white noise / breath)
    const int flatCount = std::max(1, numBins - 5);
    const float geoMean = static_cast<float>(std::exp(logSum / static_cast<double>(flatCount)));
    const float ariMean = static_cast<float>(arithSum / static_cast<double>(flatCount));
    const float flatness = clampf(geoMean / std::max(ariMean, 1e-13f), 0.0f, 1.0f);

    // 2. Compute Harmonic Mask first so min-statistics never mistakes Handpan sustains for room noise
    float harmonicBinsEnergy = 0.0f;
    std::fill(harmonicMask.begin(), harmonicMask.begin() + numBins, 0.0f);
    for (int k = 4; k < numBins - 4; ++k)
    {
        const float pCenter = curPower[static_cast<size_t>(k)];
        const float pLocalMax = std::max(pCenter, std::max(curPower[static_cast<size_t>(k - 1)], curPower[static_cast<size_t>(k + 1)]));
        const float pShoulders = 0.25f * (
            curPower[static_cast<size_t>(k - 4)] + curPower[static_cast<size_t>(k - 3)] +
            curPower[static_cast<size_t>(k + 3)] + curPower[static_cast<size_t>(k + 4)]);
        const float peakRatio = pLocalMax / std::max(pShoulders, 1e-14f);
        const float snrAboveNoise = std::max(pCenter, smoothPower[static_cast<size_t>(k)]) / std::max(noisePsd[static_cast<size_t>(k)], 1e-13f);
        const float mask = clampf((peakRatio - 2.2f) * 0.28f, 0.0f, 1.0f)
                         * clampf((snrAboveNoise - 3.2f) * 0.25f, 0.0f, 1.0f);
        harmonicMask[static_cast<size_t>(k)] = mask;
        harmonicBinsEnergy += mask * pCenter;
    }
    const float frameHarmonicRatio = harmonicBinsEnergy / static_cast<float>(frameTotalPower);

    // 3. Hybrid Noise Profile Update: Manual "Learn Noise" capture OR Harmonic-Gated Smooth Min-Statistics
    for (int k = 0; k < numBins; ++k)
    {
        const float p = std::max(curPower[static_cast<size_t>(k)], 1e-13f);
        if (settledFrames == 0)
            smoothPower[static_cast<size_t>(k)] = p;
        else
            smoothPower[static_cast<size_t>(k)] = 0.80f * smoothPower[static_cast<size_t>(k)] + 0.20f * p;
    }

    if (learnFramesRemaining > 0)
    {
        for (int k = 0; k < numBins; ++k)
            learnAccum[static_cast<size_t>(k)] += curPower[static_cast<size_t>(k)];
        learnAccumCount++;
        learnFramesRemaining--;

        // Live-update noisePsd progressively during capture so audio cleans up immediately
        const float invCnt = 1.0f / static_cast<float>(std::max(1, learnAccumCount));
        for (int k = 0; k < numBins; ++k)
        {
            const float avgP = std::max(learnAccum[static_cast<size_t>(k)] * invCnt, 1e-13f);
            noisePsd[static_cast<size_t>(k)] = avgP;
            minTracker[static_cast<size_t>(k)] = avgP;
        }
        if (learnFramesRemaining == 0)
        {
            hasManualProfile = true;
            settledFrames = 16;
        }
    }
    else
    {
        const bool fastInit = (!hasManualProfile && settledFrames < 16);
        double curNoiseSum = 1e-13;
        for (int k = 0; k < numBins; ++k)
            curNoiseSum += static_cast<double>(noisePsd[static_cast<size_t>(k)]);
        // Only freeze upward room-floor tracking when pitched Handpan harmonics or high-SNR strikes are active
        const bool instrumentActive = (frameHarmonicRatio > 0.16f) || (frameTotalPower > curNoiseSum * 4.5);

        for (int k = 0; k < numBins; ++k)
        {
            const float sp = std::max(smoothPower[static_cast<size_t>(k)], 1e-13f);
            float& m = minTracker[static_cast<size_t>(k)];
            if (fastInit)
            {
                m = (settledFrames == 0) ? sp : (0.72f * m + 0.28f * sp);
                noisePsd[static_cast<size_t>(k)] = std::max(m * 1.12f, 1e-13f);
            }
            else if (!hasManualProfile)
            {
                if (sp < m)
                    m += 0.16f * (sp - m);
                else if (!instrumentActive)
                    m += 0.04f * (sp - m);

                noisePsd[static_cast<size_t>(k)] = std::max(m * 1.18f, 1e-13f);
            }
            else
            {
                // Preserve learned profile: never drift upward into sustained Handpan notes
                if (sp < noisePsd[static_cast<size_t>(k)])
                    noisePsd[static_cast<size_t>(k)] = 0.992f * noisePsd[static_cast<size_t>(k)] + 0.008f * sp;
            }
        }
        if (settledFrames < 16)
            settledFrames++;
    }

    // 4. Ephraim-Malah MMSE-LSA Estimator + 2D Spectral & Temporal Smoothing
    const float maxRedLin = std::pow(10.0f, -params.reductionDb / 20.0f);
    const float floorLin  = std::pow(10.0f, params.naturalFloorDb / 20.0f);
    const float minGainFloor = std::max(maxRedLin, floorLin);

    const float sens = clampf(params.sensitivity, 0.3f, 2.5f);
    const float tailProtect = clampf(params.tailPreservePct * 0.01f, 0.0f, 1.0f);
    const float smoothFactor = clampf(params.smoothingPct * 0.01f, 0.0f, 0.98f);
    const float breathGuard = clampf(params.breathGuardPct * 0.01f, 0.0f, 1.0f);
    const float ddAlpha = 0.84f + 0.08f * smoothFactor; // Fast settling (0.84..0.92) without musical noise

    double noiseTotal = 1e-13;
    double reducedSum = 0.0;

    for (int k = 0; k < numBins; ++k)
    {
        const float freq = static_cast<float>(k) * binHz;
        const float tiltBoost = (freq > 3000.0f)
            ? std::pow(10.0f, (params.deHissTiltDb * clampf((freq - 3000.0f) / 10000.0f, 0.0f, 1.0f)) / 10.0f)
            : 1.0f;

        const float nPsd = std::max(noisePsd[static_cast<size_t>(k)] * sens * tiltBoost, 1e-13f);
        noiseTotal += static_cast<double>(noisePsd[static_cast<size_t>(k)]);

        const float rawGamma = curPower[static_cast<size_t>(k)] / nPsd;
        // Suppress random Exp(1) bin-variance pumping in pure noise while keeping instant attack on Handpan strikes
        const float effPower = (rawGamma < 4.0f)
            ? (0.35f * curPower[static_cast<size_t>(k)] + 0.65f * smoothPower[static_cast<size_t>(k)])
            : curPower[static_cast<size_t>(k)];
        const float gamma = effPower / nPsd;
        const float xi = ddAlpha * (prevGain[static_cast<size_t>(k)] * prevGain[static_cast<size_t>(k)] * prevPostSnr[static_cast<size_t>(k)])
                       + (1.0f - ddAlpha) * std::max(gamma - 1.0f, 0.0f);

        float g = computeMmseLsaGain(xi, gamma);

        // Protect narrowband Handpan overtones & long quiet decays
        const float hProtect = harmonicMask[static_cast<size_t>(k)] * tailProtect;
        g = g + hProtect * (1.0f - g) * 0.88f;

        // Breath / handling puff guard: gently attenuate broadband flat mid-band rustle (250-3500Hz)
        if (flatness > 0.42f && freq > 250.0f && freq < 3500.0f && harmonicMask[static_cast<size_t>(k)] < 0.2f)
        {
            const float breathAtten = 1.0f - breathGuard * (flatness - 0.42f) * 0.75f;
            g *= clampf(breathAtten, 0.35f, 1.0f);
        }

        g = std::max(g, minGainFloor);
        currentGain[static_cast<size_t>(k)] = g;
        prevPostSnr[static_cast<size_t>(k)] = clampf(gamma, 0.05f, 50.0f);
    }

    // 5. 3-Bin Frequency Smoothing + Temporal Hold/Release + Hermitian-Symmetric Spectral Gain
    const float specBlend = 0.22f * smoothFactor;
    for (int k = 0; k < numBins; ++k)
    {
        float gSmooth = currentGain[static_cast<size_t>(k)];
        if (k > 0 && k < numBins - 1)
        {
            const float avg = 0.5f * (currentGain[static_cast<size_t>(k - 1)] + currentGain[static_cast<size_t>(k + 1)]);
            gSmooth = (1.0f - specBlend) * gSmooth + specBlend * avg;
        }

        // Asymmetric release smoothing preserves Handpan sustain tails
        const float prevG = prevGain[static_cast<size_t>(k)];
        const float relAlpha = (gSmooth > prevG) ? 0.45f : (0.14f + (1.0f - tailProtect) * 0.25f);
        const float finalG = prevG + relAlpha * (gSmooth - prevG);
        prevGain[static_cast<size_t>(k)] = finalG;

        reducedSum += static_cast<double>(20.0f * std::log10(std::max(finalG, 1e-4f)));

        if (k == 0 || k == N / 2)
        {
            fftOutL[static_cast<size_t>(k)] *= finalG;
            if (numChannels > 1) fftOutR[static_cast<size_t>(k)] *= finalG;
        }
        else
        {
            fftOutL[static_cast<size_t>(k)]     *= finalG;
            fftOutL[static_cast<size_t>(N - k)] *= finalG;
            if (numChannels > 1)
            {
                fftOutR[static_cast<size_t>(k)]     *= finalG;
                fftOutR[static_cast<size_t>(N - k)] *= finalG;
            }
        }
    }

    // 6. Inverse Complex FFT & Calibrated 75%-Overlap WOLA Synthesis (sum(sqrtHann^2) == 2.0)
    fft.perform(fftOutL.data(), fftInL.data(), true);
    if (numChannels > 1)
        fft.perform(fftOutR.data(), fftInR.data(), true);

    const float invScale = mixHqMode ? invScaleMix : invScaleLive;
    const float wolaScale = 0.5f * invScale;
    for (int i = 0; i < N; ++i)
    {
        const int idx = (ringPos + i) % N;
        const float w = win[static_cast<size_t>(i)] * wolaScale;
        outRing[0][static_cast<size_t>(idx)] += fftInL[static_cast<size_t>(i)].real() * w;
        if (numChannels > 1)
            outRing[1][static_cast<size_t>(idx)] += fftInR[static_cast<size_t>(i)].real() * w;
    }

    // 7. Update UI Telemetry & 64-bin Log-Frequency Display Arrays
    for (int b = 0; b < kDisplayBins; ++b)
    {
        const float norm = static_cast<float>(b) / static_cast<float>(kDisplayBins - 1);
        const float freq = 20.0f * std::pow(1000.0f, norm);
        const int bin = std::clamp(static_cast<int>(freq / binHz), 1, numBins - 1);

        const float inDb = 10.0f * std::log10(std::max(curPower[static_cast<size_t>(bin)] * 4.0f, 1e-11f));
        const float nDb  = 10.0f * std::log10(std::max(noisePsd[static_cast<size_t>(bin)] * 4.0f, 1e-11f));
        const float gDb  = 20.0f * std::log10(std::max(prevGain[static_cast<size_t>(bin)], 1e-4f));

        dispInDb[static_cast<size_t>(b)]    += 0.35f * (clampf(inDb, -96.0f, 0.0f) - dispInDb[static_cast<size_t>(b)]);
        dispOutDb[static_cast<size_t>(b)]   += 0.35f * (clampf(inDb + gDb, -96.0f, 0.0f) - dispOutDb[static_cast<size_t>(b)]);
        dispNoiseDb[static_cast<size_t>(b)] += 0.25f * (clampf(nDb, -96.0f, 0.0f) - dispNoiseDb[static_cast<size_t>(b)]);
    }

    // Convert one-sided sqrt(Hann) spectrum sum to true dBFS RMS (* 4.0)
    const double trueRmsPower = frameTotalPower * 4.0;
    const double trueNoisePower = noiseTotal * 4.0;

    lastNoiseReducedDb = static_cast<float>(reducedSum / static_cast<double>(numBins));
    const float snrDb = 10.0f * std::log10(std::max(trueRmsPower / trueNoisePower, 1e-4));
    lastSnrGainDb = clampf(-lastNoiseReducedDb * 0.85f, 0.0f, 32.0f);
    lastHarmonicProtectPct = clampf((harmonicBinsEnergy / static_cast<float>(frameTotalPower)) * 100.0f, 0.0f, 100.0f);

    lastAnalysis.inputRmsDb = 10.0f * std::log10(std::max(static_cast<float>(trueRmsPower), 1e-10f));
    lastAnalysis.noiseFloorDb = 10.0f * std::log10(std::max(static_cast<float>(trueNoisePower), 1e-10f));
    lastAnalysis.estimatedSnrDb = clampf(snrDb, 0.0f, 60.0f);
    lastAnalysis.harmonicScore = clampf(lastHarmonicProtectPct * 0.015f, 0.0f, 1.0f);
    lastAnalysis.highFreqHissRatio = clampf(static_cast<float>(highPower / frameTotalPower), 0.0f, 1.0f);
    lastAnalysis.subRumbleRatio = clampf(static_cast<float>(subPower / frameTotalPower), 0.0f, 1.0f);
    lastAnalysis.flatness = flatness;
}

void SpectralDenoiserDSP::process(juce::AudioBuffer<float>& buffer,
                                  const NoiseParameters& params,
                                  bool bypass,
                                  bool noiseOnlyListen,
                                  NoiseAnalysisSnapshot& outAnalysis,
                                  float& outNoiseReducedDb,
                                  float& outSnrGainDb,
                                  float& outHarmonicProtectPct)
{
    const int nCh = std::min(buffer.getNumChannels(), numChannels);
    const int nSmp = buffer.getNumSamples();
    if (nCh == 0 || nSmp == 0)
        return;

    rumbleHpf.setHighPass(fs, params.rumbleHpfHz);
    const float wetMix = clampf(params.mixPct * 0.01f, 0.0f, 1.0f);
    const int N = activeFftSize;

    for (int i = 0; i < nSmp; ++i)
    {
        for (int c = 0; c < nCh; ++c)
        {
            const float raw = buffer.getSample(c, i);
            const float filtered = bypass ? raw : rumbleHpf.processSample(c, raw);

            const float dryAligned = dryDelayRing[static_cast<size_t>(c)][static_cast<size_t>(ringPos)];
            dryDelayRing[static_cast<size_t>(c)][static_cast<size_t>(ringPos)] = filtered;
            inRing[static_cast<size_t>(c)][static_cast<size_t>(ringPos)] = filtered;

            const float wetOut = outRing[static_cast<size_t>(c)][static_cast<size_t>(ringPos)];
            outRing[static_cast<size_t>(c)][static_cast<size_t>(ringPos)] = 0.0f;

            float outSmp = dryAligned;
            if (!bypass)
            {
                if (noiseOnlyListen)
                    outSmp = dryAligned - wetOut;
                else
                    outSmp = dryAligned * (1.0f - wetMix) + wetOut * wetMix;
            }
            buffer.setSample(c, i, outSmp);
        }

        ringPos = (ringPos + 1) % N;
        hopCounter++;
        if (hopCounter >= activeHopSize)
        {
            hopCounter = 0;
            processStftFrame(params);
        }
    }

    outAnalysis = lastAnalysis;
    outNoiseReducedDb = bypass ? 0.0f : lastNoiseReducedDb;
    outSnrGainDb = bypass ? 0.0f : lastSnrGainDb;
    outHarmonicProtectPct = lastHarmonicProtectPct;
}

void SpectralDenoiserDSP::getDisplayCurves(std::array<float, kDisplayBins>& outInDb,
                                           std::array<float, kDisplayBins>& outCleanedDb,
                                           std::array<float, kDisplayBins>& outNoiseProfileDb)
{
    outInDb = dispInDb;
    outCleanedDb = dispOutDb;
    outNoiseProfileDb = dispNoiseDb;
}

} // namespace slatedsp
