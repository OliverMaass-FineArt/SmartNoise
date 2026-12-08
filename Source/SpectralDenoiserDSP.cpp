#include "SpectralDenoiserDSP.h"
#include <algorithm>
#include <cmath>

namespace slatedsp
{

namespace
{
constexpr float kPi = 3.14159265358979323846f;
inline float clampf(float x, float lo, float hi) { return std::max(lo, std::min(hi, x)); }

// Fast, smooth Ephraim-Malah MMSE-LSA approximation curve
// Computes E1-based log-spectral gain G(xi, gamma) without NaNs or lookup overhead
inline float computeMmseLsaGain(float xi, float gamma) noexcept
{
    const float xiSafe = std::max(xi, 1e-4f);
    const float gammaSafe = clampf(gamma, 1e-4f, 60.0f);
    const float v = (xiSafe / (1.0f + xiSafe)) * gammaSafe;

    // Accurate rational approximation of exp(0.5 * E1(v)) for v > 0
    float expHalfE1 = 1.0f;
    if (v < 0.05f)
        expHalfE1 = std::sqrt(1.0f / (1.7810724f * std::max(v, 1e-5f)));
    else if (v < 2.5f)
        expHalfE1 = 1.0f + 0.56f / std::pow(v, 0.58f);
    else
        expHalfE1 = 1.0f + 0.5f / (v + 0.5f);

    const float g = (xiSafe / (1.0f + xiSafe)) * expHalfE1;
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

    fftWorkL.assign(kMaxFftSize * 2, 0.0f);
    fftWorkR.assign(kMaxFftSize * 2, 0.0f);

    noisePsd.assign(kMaxNumBins, 1e-7f);
    minTracker.assign(kMaxNumBins, 1e-7f);
    prevPostSnr.assign(kMaxNumBins, 1.0f);
    prevGain.assign(kMaxNumBins, 1.0f);
    currentGain.assign(kMaxNumBins, 1.0f);
    curPower.assign(kMaxNumBins, 0.0f);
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
    std::fill(prevPostSnr.begin(), prevPostSnr.end(), 1.0f);
    std::fill(prevGain.begin(), prevGain.end(), 1.0f);
    std::fill(currentGain.begin(), currentGain.end(), 1.0f);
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

    std::fill(fftWorkL.begin(), fftWorkL.begin() + N * 2, 0.0f);
    std::fill(fftWorkR.begin(), fftWorkR.begin() + N * 2, 0.0f);

    for (int i = 0; i < N; ++i)
    {
        const int idx = (ringPos + i) % N;
        const float w = win[static_cast<size_t>(i)];
        fftWorkL[static_cast<size_t>(i)] = inRing[0][static_cast<size_t>(idx)] * w;
        if (numChannels > 1)
            fftWorkR[static_cast<size_t>(i)] = inRing[1][static_cast<size_t>(idx)] * w;
    }

    fft.performRealOnlyForwardTransform(fftWorkL.data());
    if (numChannels > 1)
        fft.performRealOnlyForwardTransform(fftWorkR.data());

    // 1. Compute Stereo-Linked Power Spectrum (prevents stereo image swirling)
    const float invNorm = 1.0f / static_cast<float>(N);
    double frameTotalPower = 1e-12;
    double highPower = 0.0;
    double subPower = 0.0;
    double logSum = 0.0;
    double arithSum = 1e-12;

    const float binHz = static_cast<float>(fs) / static_cast<float>(N);

    for (int k = 0; k < numBins; ++k)
    {
        float reL = 0.0f, imL = 0.0f, reR = 0.0f, imR = 0.0f;
        if (k == 0)
        {
            reL = fftWorkL[0];
            reR = (numChannels > 1) ? fftWorkR[0] : reL;
        }
        else if (k == N / 2)
        {
            reL = fftWorkL[1];
            reR = (numChannels > 1) ? fftWorkR[1] : reL;
        }
        else
        {
            reL = fftWorkL[static_cast<size_t>(2 * k)];
            imL = fftWorkL[static_cast<size_t>(2 * k + 1)];
            reR = (numChannels > 1) ? fftWorkR[static_cast<size_t>(2 * k)] : reL;
            imR = (numChannels > 1) ? fftWorkR[static_cast<size_t>(2 * k + 1)] : imL;
        }

        const float pL = (reL * reL + imL * imL) * invNorm * invNorm;
        const float pR = (reR * reR + imR * imR) * invNorm * invNorm;
        const float p = 0.5f * (pL + pR);
        curPower[static_cast<size_t>(k)] = p;
        frameTotalPower += static_cast<double>(p);

        const float freq = static_cast<float>(k) * binHz;
        if (freq > 3200.0f) highPower += static_cast<double>(p);
        if (freq < 95.0f)   subPower += static_cast<double>(p);
        if (k > 2 && k < numBins - 2)
        {
            logSum += std::log(std::max(static_cast<double>(p), 1e-12));
            arithSum += static_cast<double>(p);
        }
    }

    // Spectral flatness (0 = pure Handpan harmonics, 1 = white noise / breath)
    const int flatCount = std::max(1, numBins - 5);
    const float geoMean = static_cast<float>(std::exp(logSum / static_cast<double>(flatCount)));
    const float ariMean = static_cast<float>(arithSum / static_cast<double>(flatCount));
    const float flatness = clampf(geoMean / std::max(ariMean, 1e-12f), 0.0f, 1.0f);

    // 2. Hybrid Noise Profile Update: Manual "Learn Noise" capture OR Continuous Min-Statistics
    if (learnFramesRemaining > 0)
    {
        for (int k = 0; k < numBins; ++k)
            learnAccum[static_cast<size_t>(k)] += curPower[static_cast<size_t>(k)];
        learnAccumCount++;
        learnFramesRemaining--;

        if (learnFramesRemaining == 0 && learnAccumCount > 0)
        {
            const float invCnt = 1.0f / static_cast<float>(learnAccumCount);
            for (int k = 0; k < numBins; ++k)
                noisePsd[static_cast<size_t>(k)] = std::max(learnAccum[static_cast<size_t>(k)] * invCnt, 1e-10f);
            hasManualProfile = true;
        }
    }
    else
    {
        // Continuous minimum-statistics tracking (faster drop during quiet gaps, very slow rise during notes)
        for (int k = 0; k < numBins; ++k)
        {
            const float p = curPower[static_cast<size_t>(k)];
            float& m = minTracker[static_cast<size_t>(k)];
            if (p < m)
                m += 0.18f * (p - m);
            else
                m += (hasManualProfile ? 0.0008f : 0.0045f) * (p - m);

            if (!hasManualProfile)
                noisePsd[static_cast<size_t>(k)] = std::max(m * 1.18f, 1e-10f);
            else
                // Gently adapt learned profile if room noise shifts slightly downward
                noisePsd[static_cast<size_t>(k)] = 0.996f * noisePsd[static_cast<size_t>(k)] + 0.004f * std::max(m * 1.15f, 1e-10f);
        }
    }

    // 3. Harmonic Peak & Handpan Tail Protector (detects narrowband resonant peaks vs flat noise)
    float harmonicBinsEnergy = 0.0f;
    for (int k = 2; k < numBins - 2; ++k)
    {
        const float pCenter = curPower[static_cast<size_t>(k)];
        const float pNeighbors = 0.25f * (
            curPower[static_cast<size_t>(k - 2)] + curPower[static_cast<size_t>(k - 1)] +
            curPower[static_cast<size_t>(k + 1)] + curPower[static_cast<size_t>(k + 2)]);
        const float peakRatio = pCenter / std::max(pNeighbors, 1e-12f);
        const float mask = clampf((peakRatio - 1.6f) * 0.35f, 0.0f, 1.0f);
        harmonicMask[static_cast<size_t>(k)] = mask;
        harmonicBinsEnergy += mask * pCenter;
    }

    // 4. Ephraim-Malah MMSE-LSA Estimator + 2D Spectral & Temporal Smoothing
    const float maxRedLin = std::pow(10.0f, -params.reductionDb / 20.0f);
    const float floorLin  = std::pow(10.0f, params.naturalFloorDb / 20.0f);
    const float minGainFloor = std::max(maxRedLin, floorLin);

    const float sens = clampf(params.sensitivity, 0.3f, 2.5f);
    const float tailProtect = clampf(params.tailPreservePct * 0.01f, 0.0f, 1.0f);
    const float smoothFactor = clampf(params.smoothingPct * 0.01f, 0.0f, 0.98f);
    const float breathGuard = clampf(params.breathGuardPct * 0.01f, 0.0f, 1.0f);
    const float ddAlpha = 0.88f + 0.105f * smoothFactor; // Decision-directed smoothing (0.88..0.985)

    double noiseTotal = 1e-12;
    double reducedSum = 0.0;

    for (int k = 0; k < numBins; ++k)
    {
        const float freq = static_cast<float>(k) * binHz;
        const float tiltBoost = (freq > 3000.0f)
            ? std::pow(10.0f, (params.deHissTiltDb * clampf((freq - 3000.0f) / 10000.0f, 0.0f, 1.0f)) / 10.0f)
            : 1.0f;

        const float nPsd = std::max(noisePsd[static_cast<size_t>(k)] * sens * tiltBoost, 1e-10f);
        noiseTotal += static_cast<double>(noisePsd[static_cast<size_t>(k)]);

        const float gamma = curPower[static_cast<size_t>(k)] / nPsd;
        const float xi = ddAlpha * (prevGain[static_cast<size_t>(k)] * prevGain[static_cast<size_t>(k)] * prevPostSnr[static_cast<size_t>(k)])
                       + (1.0f - ddAlpha) * std::max(gamma - 1.0f, 0.0f);

        float g = computeMmseLsaGain(xi, gamma);

        // Protect narrowband Handpan overtones & long quiet decays
        const float hProtect = harmonicMask[static_cast<size_t>(k)] * tailProtect;
        g = g + hProtect * (1.0f - g) * 0.82f;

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

    // 5. 3-Bin Frequency Smoothing + Temporal Hold/Release (eliminates "musical noise" / watery artifacts)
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

        if (k == 0)
        {
            fftWorkL[0] *= finalG;
            if (numChannels > 1) fftWorkR[0] *= finalG;
        }
        else if (k == N / 2)
        {
            fftWorkL[1] *= finalG;
            if (numChannels > 1) fftWorkR[1] *= finalG;
        }
        else
        {
            fftWorkL[static_cast<size_t>(2 * k)]     *= finalG;
            fftWorkL[static_cast<size_t>(2 * k + 1)] *= finalG;
            if (numChannels > 1)
            {
                fftWorkR[static_cast<size_t>(2 * k)]     *= finalG;
                fftWorkR[static_cast<size_t>(2 * k + 1)] *= finalG;
            }
        }
    }

    // 6. Inverse Real FFT & Exact 75%-Overlap WOLA Synthesis (1 / (2 * N))
    fft.performRealOnlyInverseTransform(fftWorkL.data());
    if (numChannels > 1)
        fft.performRealOnlyInverseTransform(fftWorkR.data());

    const float wolaScale = 1.0f / (2.0f * static_cast<float>(N));
    for (int i = 0; i < N; ++i)
    {
        const int idx = (ringPos + i) % N;
        const float w = win[static_cast<size_t>(i)] * wolaScale;
        outRing[0][static_cast<size_t>(idx)] += fftWorkL[static_cast<size_t>(i)] * w;
        if (numChannels > 1)
            outRing[1][static_cast<size_t>(idx)] += fftWorkR[static_cast<size_t>(i)] * w;
    }

    // 7. Update UI Telemetry & 64-bin Log-Frequency Display Arrays
    for (int b = 0; b < kDisplayBins; ++b)
    {
        const float norm = static_cast<float>(b) / static_cast<float>(kDisplayBins - 1);
        const float freq = 20.0f * std::pow(1000.0f, norm);
        const int bin = std::clamp(static_cast<int>(freq / binHz), 1, numBins - 1);

        const float inDb = 10.0f * std::log10(std::max(curPower[static_cast<size_t>(bin)], 1e-9f));
        const float nDb  = 10.0f * std::log10(std::max(noisePsd[static_cast<size_t>(bin)], 1e-9f));
        const float gDb  = 20.0f * std::log10(std::max(prevGain[static_cast<size_t>(bin)], 1e-4f));

        dispInDb[static_cast<size_t>(b)]    += 0.35f * (clampf(inDb, -90.0f, 0.0f) - dispInDb[static_cast<size_t>(b)]);
        dispOutDb[static_cast<size_t>(b)]   += 0.35f * (clampf(inDb + gDb, -90.0f, 0.0f) - dispOutDb[static_cast<size_t>(b)]);
        dispNoiseDb[static_cast<size_t>(b)] += 0.25f * (clampf(nDb, -90.0f, 0.0f) - dispNoiseDb[static_cast<size_t>(b)]);
    }

    lastNoiseReducedDb = static_cast<float>(reducedSum / static_cast<double>(numBins));
    const float snrDb = 10.0f * std::log10(std::max(frameTotalPower / noiseTotal, 1e-4));
    lastSnrGainDb = clampf(-lastNoiseReducedDb * 0.85f, 0.0f, 32.0f);
    lastHarmonicProtectPct = clampf((harmonicBinsEnergy / static_cast<float>(frameTotalPower)) * 100.0f, 0.0f, 100.0f);

    lastAnalysis.inputRmsDb = 10.0f * std::log10(std::max(static_cast<float>(frameTotalPower), 1e-9f));
    lastAnalysis.noiseFloorDb = 10.0f * std::log10(std::max(static_cast<float>(noiseTotal), 1e-9f));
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
