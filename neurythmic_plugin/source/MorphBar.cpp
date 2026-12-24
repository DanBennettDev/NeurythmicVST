#include "../include/Neurythmic/MorphBar.h"

#include "../include/Neurythmic/MenuTheme.h"

namespace neurythmic {

MorphBar::MorphBar(NetworkController& controller, PluginProcessor& processor)
    : _controller(controller), _processor(processor) {
  for (auto* c : std::initializer_list<juce::Component*>{
           &_a, &_slider, &_b, &_copyAToB, &_copyBToA})
    addAndMakeVisible(*c);

  _slider.setComponentID("abMorph");
  _slider.setSliderStyle(juce::Slider::LinearHorizontal);
  _slider.setTextBoxStyle(juce::Slider::NoTextBox, true, 0, 0);
  _slider.setTooltip(
      "Moves the network between A and B: node positions, speeds, phases, "
      "self-noise, freedom, sync and connection weights. MIDI settings and "
      "grids are shared.");
  _attachment =
      std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(
          _processor.getAPVTS(), "abMorph", _slider);

  _a.setTooltip("Jump to A. With the slider at A, edits change A only.");
  _b.setTooltip("Jump to B. With the slider at B, edits change B only.");
  _copyAToB.setTooltip("Replace B with a copy of A.");
  _copyBToA.setTooltip("Replace A with a copy of B.");
  _a.onClick = [this] { jumpTo(0.0f); };
  _b.onClick = [this] { jumpTo(1.0f); };
  _copyAToB.onClick = [this] { _controller.copyMorphEnd(0, 1); };
  _copyBToA.onClick = [this] { _controller.copyMorphEnd(1, 0); };
  refresh();
}

void MorphBar::jumpTo(float position) {
  if (auto* p = _processor.getAPVTS().getParameter("abMorph")) {
    p->beginChangeGesture();
    p->setValueNotifyingHost(position);
    p->endChangeGesture();
  }
  // Without waiting for the timer, so that an edit made straight away is
  // stored in the end that was asked for.
  _processor.updateMorphPosition();
  refresh();
}

void MorphBar::refresh() {
  const double s = _controller.getMorphPosition();
  auto light = [](juce::TextButton& button, bool on) {
    button.setColour(juce::TextButton::buttonColourId,
                     on ? MenuTheme::matrixHoverButton : MenuTheme::background);
    button.setColour(juce::TextButton::textColourOffId,
                     on ? juce::Colours::black : MenuTheme::labelColour);
  };
  light(_a, s < 1.0);
  light(_b, s > 0.0);
}

void MorphBar::paint(juce::Graphics& g) {
  g.fillAll(MenuTheme::guiBackground);
}

void MorphBar::resized() {
  auto area = getLocalBounds().reduced(6, 5);
  _copyBToA.setBounds(area.removeFromRight(86));
  area.removeFromRight(4);
  _copyAToB.setBounds(area.removeFromRight(86));
  area.removeFromRight(12);
  _a.setBounds(area.removeFromLeft(34));
  _b.setBounds(area.removeFromRight(34));
  _slider.setBounds(area.reduced(4, 0));
}

}  // namespace neurythmic
