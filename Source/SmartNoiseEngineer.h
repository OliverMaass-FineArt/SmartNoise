#pragma once

#include <array>

namespace slatedsp
{

struct NoiseEngineerConfig
{
    int presetIndex = 0;
    float smartIntensity = 0.85f;
    float engineerSpeed = 70.0f;
};

struct NoiseLocks
{
    bool reduction = false;
    bool sensitivity = false;
    bool tailPreserve = false;
    bool smoothing = false;
    bool deHissTilt = false;
    bool rumbleHpf = false;
    bool naturalFloor = false;
    bool breathGuard = false;
    bool mix = false;
};

struct NoiseParameters
{
    float reductionDb = 18.0f;
    float sensitivity = 1.0f;       // 0.4 .. 2.2
    float tailPreservePct = 88.0f;
    float smoothingPct = 72.0f;
    float deHissTiltDb = 2.5f;
    float rumbleHpfHz = 55.0f;
    float naturalFloorDb = -28.0f;
    float breathGuardPct = 45.0f;
    float mixPct = 100.0f;
};

struct NoiseAnalysisSnapshot
{
    float inputRmsDb = -60.0f;
    float noiseFloorDb = -58.0f;
    float estimatedSnrDb = 24.0f;
    float harmonicScore = 0.5f;      // 0..1 (high = pitched handpan/acoustic)
    float highFreqHissRatio = 0.3f; // 0..1
    float subRumbleRatio = 0.2f;     // 0..1
    float flatness = 0.3f;           // 0..1 (high = breath/rustle/hiss)
};

class SmartNoiseEngineer
{
public:
    void prepare(double sampleRate);
    void reset();

    NoiseParameters computeOptimalParameters(
        const NoiseAnalysisSnapshot& analysis,
        const NoiseEngineerConfig& config,
        const NoiseParameters& manualVals,
        const NoiseLocks& locks,
        double blockDurationSec);

private:
    double fs = 48000.0;
    NoiseParameters smoothed;
};

} // namespace slatedsp
