#include "SmartNoiseEngineer.h"
#include <algorithm>
#include <cmath>

namespace slatedsp
{

namespace
{
inline float clampf(float x, float lo, float hi) { return std::max(lo, std::min(hi, x)); }
}

void SmartNoiseEngineer::prepare(double sampleRate)
{
    fs = std::max(sampleRate, 8000.0);
    reset();
}

void SmartNoiseEngineer::reset()
{
    smoothed = NoiseParameters{};
}

NoiseParameters SmartNoiseEngineer::computeOptimalParameters(
    const NoiseAnalysisSnapshot& analysis,
    const NoiseEngineerConfig& config,
    const NoiseParameters& manualVals,
    const NoiseLocks& locks,
    double blockDurationSec)
{
    NoiseParameters target;
    const float intensity = clampf(config.smartIntensity, 0.0f, 1.0f);

    // Preset baseline biases: 0=HandpanSolo, 1=AcousticGuitar, 2=SpokenVoice, 3=RoomAmbience
    const bool isHandpan = (config.presetIndex == 0);
    const bool isHeavy = (config.presetIndex == 3);

    // 1. Reduction Depth scales smoothly with estimated noise floor severity (never over-crushes clean signals)
    const float noiseSeverity = clampf((analysis.noiseFloorDb + 74.0f) / 26.0f, 0.0f, 1.0f);
    target.reductionDb = clampf((12.0f + noiseSeverity * 16.0f + (isHeavy ? 4.0f : 0.0f)) * (0.45f + 0.55f * intensity),
                                6.0f, 32.0f);

    // 2. Sensitivity slightly > 1.0 suppresses random noise variance without cutting quiet harmonic tails
    target.sensitivity = clampf(1.05f + noiseSeverity * 0.35f - analysis.harmonicScore * 0.18f, 0.7f, 1.85f);

    // 3. Tail Preserve: critical for Handpan ringing decays! Automatically rises on harmonic instruments
    target.tailPreservePct = clampf((isHandpan ? 86.0f : 70.0f) + analysis.harmonicScore * 12.0f, 50.0f, 98.0f);

    // 4. 2D Spectral Smoothing: suppresses musical noise / watery chirping
    target.smoothingPct = clampf(64.0f + noiseSeverity * 22.0f + (isHandpan ? 8.0f : 0.0f), 40.0f, 95.0f);

    // 5. De-Hiss High-Frequency Tilt: targets preamp hiss > 3 kHz gently
    target.deHissTiltDb = clampf(1.5f + analysis.highFreqHissRatio * 4.5f * intensity, 0.0f, 6.0f);

    // 6. Adaptive Sub-Rumble HPF: cleans handling thumps / AC rumble without cutting Handpan Ding (~110-150Hz)
    target.rumbleHpfHz = clampf(38.0f + analysis.subRumbleRatio * 55.0f, 25.0f, isHandpan ? 75.0f : 95.0f);

    // 7. Natural Comfort Floor: prevents artificial dead-digital-silence gating on handpan decays
    target.naturalFloorDb = clampf(-28.0f - noiseSeverity * 6.0f, -42.0f, -16.0f);

    // 8. Breath & Handling Rustle Guard: activates on broadband flat non-harmonic puffs
    target.breathGuardPct = clampf(30.0f + analysis.flatness * 55.0f * intensity, 10.0f, 90.0f);
    target.mixPct = 100.0f;

    const float tauSec = clampf(1.5f - (config.engineerSpeed / 100.0f) * 1.15f, 0.20f, 1.6f);
    const float alpha = 1.0f - std::exp(-static_cast<float>(blockDurationSec) / tauSec);

    auto smoothOrLock = [alpha](float& st, float tgt, float man, bool locked) -> float
    {
        if (locked)
        {
            st = man;
            return man;
        }
        st += alpha * (tgt - st);
        return st;
    };

    NoiseParameters out;
    out.reductionDb     = smoothOrLock(smoothed.reductionDb, target.reductionDb, manualVals.reductionDb, locks.reduction);
    out.sensitivity     = smoothOrLock(smoothed.sensitivity, target.sensitivity, manualVals.sensitivity, locks.sensitivity);
    out.tailPreservePct = smoothOrLock(smoothed.tailPreservePct, target.tailPreservePct, manualVals.tailPreservePct, locks.tailPreserve);
    out.smoothingPct    = smoothOrLock(smoothed.smoothingPct, target.smoothingPct, manualVals.smoothingPct, locks.smoothing);
    out.deHissTiltDb    = smoothOrLock(smoothed.deHissTiltDb, target.deHissTiltDb, manualVals.deHissTiltDb, locks.deHissTilt);
    out.rumbleHpfHz     = smoothOrLock(smoothed.rumbleHpfHz, target.rumbleHpfHz, manualVals.rumbleHpfHz, locks.rumbleHpf);
    out.naturalFloorDb  = smoothOrLock(smoothed.naturalFloorDb, target.naturalFloorDb, manualVals.naturalFloorDb, locks.naturalFloor);
    out.breathGuardPct  = smoothOrLock(smoothed.breathGuardPct, target.breathGuardPct, manualVals.breathGuardPct, locks.breathGuard);
    out.mixPct          = smoothOrLock(smoothed.mixPct, target.mixPct, manualVals.mixPct, locks.mix);
    return out;
}

} // namespace slatedsp
