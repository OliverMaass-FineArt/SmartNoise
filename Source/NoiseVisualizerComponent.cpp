#include "NoiseVisualizerComponent.h"
#include <algorithm>
#include <cmath>

namespace slatedsp
{

NoiseVisualizerComponent::NoiseVisualizerComponent(SlateSmartNoiseAudioProcessor& proc)
    : processor(proc)
{
    inBinsDb.fill(-84.0f);
    outBinsDb.fill(-84.0f);
    noiseBinsDb.fill(-72.0f);
    startTimerHz(60);
}

void NoiseVisualizerComponent::timerCallback()
{
    processor.getDenoiser().getDisplayCurves(inBinsDb, outBinsDb, noiseBinsDb);
    repaint();
}

void NoiseVisualizerComponent::paint(juce::Graphics& g)
{
    const auto bounds = getLocalBounds().toFloat();
    const float w = bounds.getWidth();

    g.setColour(juce::Colour(AbletonLookAndFeel::kBgWell));
    g.fillRoundedRectangle(bounds, 4.0f);
    g.setColour(juce::Colour(AbletonLookAndFeel::kBorderHair));
    g.drawRoundedRectangle(bounds.reduced(0.5f), 4.0f, 1.0f);

    g.setColour(juce::Colour(0xff23252a));
    for (float hz : { 50.0f, 120.0f, 500.0f, 1000.0f, 5000.0f, 12000.0f })
    {
        const float norm = std::log10(hz / 20.0f) / 3.0f;
        const float x = bounds.getX() + norm * w;
        g.drawVerticalLine(static_cast<int>(x), bounds.getY() + 6.0f, bounds.getBottom() - 6.0f);
    }

    juce::Path inPath, outPath, noisePath;
    for (int i = 0; i < SpectralDenoiserDSP::kDisplayBins; ++i)
    {
        const float x = bounds.getX() + (static_cast<float>(i) / static_cast<float>(SpectralDenoiserDSP::kDisplayBins - 1)) * w;
        const float yIn    = juce::jmap(inBinsDb[static_cast<size_t>(i)],    -90.0f, 0.0f, bounds.getBottom() - 8.0f, bounds.getY() + 14.0f);
        const float yOut   = juce::jmap(outBinsDb[static_cast<size_t>(i)],   -90.0f, 0.0f, bounds.getBottom() - 8.0f, bounds.getY() + 14.0f);
        const float yNoise = juce::jmap(noiseBinsDb[static_cast<size_t>(i)], -90.0f, 0.0f, bounds.getBottom() - 8.0f, bounds.getY() + 14.0f);

        if (i == 0)
        {
            inPath.startNewSubPath(x, yIn);
            outPath.startNewSubPath(x, yOut);
            noisePath.startNewSubPath(x, yNoise);
        }
        else
        {
            inPath.lineTo(x, yIn);
            outPath.lineTo(x, yOut);
            noisePath.lineTo(x, yNoise);
        }
    }

    g.setColour(juce::Colour(AbletonLookAndFeel::kCyanAccent).withAlpha(0.25f));
    g.strokePath(inPath, juce::PathStrokeType(1.4f));

    g.setColour(juce::Colour(AbletonLookAndFeel::kAmberAccent));
    g.strokePath(noisePath, juce::PathStrokeType(1.8f));

    g.setColour(juce::Colour(AbletonLookAndFeel::kCyanAccent));
    g.strokePath(outPath, juce::PathStrokeType(2.2f));

    g.setColour(juce::Colour(AbletonLookAndFeel::kTextPrimary));
    g.setFont(juce::FontOptions(12.0f, juce::Font::bold));
    const auto hud = "NOISE RED " + juce::String(processor.uiNoiseReducedDb.load(), 1) + " dB   |   "
                   + "HARMONIC GUARD " + juce::String(processor.uiHarmonicProtectPct.load(), 0) + "%";
    g.drawText(hud, bounds.reduced(12.0f, 8.0f), juce::Justification::topRight);
}

} // namespace slatedsp
