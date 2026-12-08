#include "PluginEditor.h"

namespace
{
struct ParamMeta
{
    const char* id;
    const char* lockId;
    const char* title;
};

constexpr ParamMeta kNoiseKnobMeta[10] = {
    { "reduction",      "lock_reduction",    "Reduction" },
    { "sensitivity",    "lock_sensitivity",  "Sensitivity" },
    { "tailPreserve",   "lock_tailPreserve", "Tail Guard" },
    { "smoothing",      "lock_smoothing",    "Smoothing" },
    { "deHissTilt",     "lock_deHissTilt",   "De-Hiss" },
    { "rumbleHpf",      "lock_rumbleHpf",    "Rumble HPF" },
    { "naturalFloor",   "lock_naturalFloor", "Floor" },
    { "breathGuard",    "lock_breathGuard",  "Breath Guard" },
    { "mix",            "lock_mix",          "Mix" },
    { "smartIntensity", "",                  "Smart Amt" }
};
}

SlateSmartNoiseAudioProcessorEditor::SlateSmartNoiseAudioProcessorEditor(SlateSmartNoiseAudioProcessor& p)
    : AudioProcessorEditor(&p), processor(p), visualizer(p)
{
    setLookAndFeel(&lookAndFeel);
    setSize(1040, 620);

    addAndMakeVisible(visualizer);

    qualityBox.addItemList({ "Mix HQ (4096-pt)", "Live (1024-pt)" }, 1);
    presetBox.addItemList({ "Handpan Solo", "Acoustic Guitar", "Spoken Voice", "Room + Fan" }, 1);
    addAndMakeVisible(qualityBox);
    addAndMakeVisible(presetBox);

    learnBtn.setClickingTogglesState(true);
    noiseOnlyBtn.setClickingTogglesState(true);
    bypassBtn.setClickingTogglesState(true);
    addAndMakeVisible(learnBtn);
    addAndMakeVisible(noiseOnlyBtn);
    addAndMakeVisible(bypassBtn);

    qualityAtt   = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment>(processor.apvts, "qualityMode", qualityBox);
    presetAtt    = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment>(processor.apvts, "preset", presetBox);
    learnAtt     = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(processor.apvts, "learnNoise", learnBtn);
    noiseOnlyAtt = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(processor.apvts, "noiseOnly", noiseOnlyBtn);
    bypassAtt    = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(processor.apvts, "bypass", bypassBtn);

    for (size_t i = 0; i < 10; ++i)
    {
        auto& slot = knobs[i];
        slot.slider.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
        slot.slider.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 64, 18);
        addAndMakeVisible(slot.slider);

        slot.label.setText(kNoiseKnobMeta[i].title, juce::dontSendNotification);
        slot.label.setJustificationType(juce::Justification::centred);
        addAndMakeVisible(slot.label);

        slot.sliderAtt = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(
            processor.apvts, kNoiseKnobMeta[i].id, slot.slider);

        if (juce::String(kNoiseKnobMeta[i].lockId).isNotEmpty())
        {
            slot.lockBtn.setClickingTogglesState(true);
            addAndMakeVisible(slot.lockBtn);
            slot.lockAtt = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(
                processor.apvts, kNoiseKnobMeta[i].lockId, slot.lockBtn);

            slot.slider.onDragStart = [this, i]()
            {
                if (auto* pLock = processor.apvts.getParameter(kNoiseKnobMeta[i].lockId))
                    pLock->setValueNotifyingHost(1.0f);
            };
        }
    }

    startTimerHz(20);
}

SlateSmartNoiseAudioProcessorEditor::~SlateSmartNoiseAudioProcessorEditor()
{
    setLookAndFeel(nullptr);
}

void SlateSmartNoiseAudioProcessorEditor::timerCallback()
{
    const bool learning = processor.uiIsLearning.load();
    learnBtn.setButtonText(learning ? "Learning..." : "Learn Noise");

    for (size_t i = 0; i < 10; ++i)
    {
        if (juce::String(kNoiseKnobMeta[i].lockId).isNotEmpty())
        {
            const bool locked = *processor.apvts.getRawParameterValue(kNoiseKnobMeta[i].lockId) > 0.5f;
            knobs[i].slider.getProperties().set("isLocked", locked);
            knobs[i].lockBtn.setButtonText(locked ? "Locked" : "Auto");
            knobs[i].slider.repaint();
        }
    }
}

void SlateSmartNoiseAudioProcessorEditor::paint(juce::Graphics& g)
{
    g.fillAll(juce::Colour(slatedsp::AbletonLookAndFeel::kBgCanvas));
    g.setColour(juce::Colour(slatedsp::AbletonLookAndFeel::kTextPrimary));
    g.setFont(juce::FontOptions(15.0f, juce::Font::bold));
    g.drawText("SlateSmartNoise", 16, 12, 220, 24, juce::Justification::centredLeft);
}

void SlateSmartNoiseAudioProcessorEditor::resized()
{
    auto area = getLocalBounds().reduced(14);
    auto topBar = area.removeFromTop(34);
    topBar.removeFromLeft(170);
    qualityBox.setBounds(topBar.removeFromLeft(160).reduced(2));
    presetBox.setBounds(topBar.removeFromLeft(150).reduced(2));
    bypassBtn.setBounds(topBar.removeFromRight(80).reduced(2));
    noiseOnlyBtn.setBounds(topBar.removeFromRight(100).reduced(2));
    learnBtn.setBounds(topBar.removeFromRight(110).reduced(2));

    area.removeFromTop(10);
    visualizer.setBounds(area.removeFromTop(static_cast<int>(area.getHeight() * 0.48f)));
    area.removeFromTop(12);

    const int rowH = area.getHeight() / 2;
    const int colW = area.getWidth() / 5;

    for (int i = 0; i < 10; ++i)
    {
        const int r = i / 5;
        const int c = i % 5;
        auto cell = juce::Rectangle<int>(area.getX() + c * colW, area.getY() + r * rowH, colW, rowH).reduced(4);
        knobs[static_cast<size_t>(i)].label.setBounds(cell.removeFromTop(18));
        if (juce::String(kNoiseKnobMeta[i].lockId).isNotEmpty())
            knobs[static_cast<size_t>(i)].lockBtn.setBounds(cell.removeFromBottom(20).reduced(22, 0));
        knobs[static_cast<size_t>(i)].slider.setBounds(cell);
    }
}
