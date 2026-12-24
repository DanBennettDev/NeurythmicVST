#include "../include/Neurythmic/MainMenu.h"

#include "../include/Neurythmic/MenuTheme.h"

#ifndef NEURYTHMIC_VERSION
#define NEURYTHMIC_VERSION "0.0.0"
#endif

namespace neurythmic {

MainMenu::MainMenu(NetworkController& controller,
                   PresetManager& presets,
                   PluginProcessor& processor)
    : _controller(controller),
      _presets(presets),
      _processor(processor),
      _mixer(controller, processor) {
  addAndMakeVisible(_tabCpg);
  addAndMakeVisible(_tabMixer);
  addAndMakeVisible(_tabClose);
  addAndMakeVisible(_newPreset);
  addAndMakeVisible(_savePreset);
  addAndMakeVisible(_loadPreset);
  addAndMakeVisible(_fireOnPeak);
  addAndMakeVisible(_quantiseLabel);
  addAndMakeVisible(_quantiseAmount);
  addAndMakeVisible(_mixer);
  addAndMakeVisible(_version);

  _version.setText("v" NEURYTHMIC_VERSION, juce::dontSendNotification);
  _version.setJustificationType(juce::Justification::centred);
  _version.setColour(juce::Label::textColourId, MenuTheme::labelColour);
  _version.setFont(juce::Font(juce::FontOptions().withHeight(12.0f)));

  for (auto* tab : {&_tabCpg, &_tabMixer}) {
    tab->setColour(juce::TextButton::buttonColourId, MenuTheme::background);
    tab->setColour(juce::TextButton::textColourOffId, MenuTheme::labelColour);
  }

  _newPreset.onClick = [this] {
    _controller.clear();
    if (auto* morph = _processor.getAPVTS().getParameter("abMorph"))
      morph->setValueNotifyingHost(0.0f);
    _processor.updateMorphPosition();
  };
  _savePreset.onClick = [this] { _presets.browseForSave(); };
  _loadPreset.onClick = [this] { _presets.browseForLoad(); };

  _fireOnPeak.setColour(juce::ToggleButton::textColourId,
                        MenuTheme::labelColour);
  _fireOnPeak.setTooltip(
      "On: trigger at the first peak (amplitude velocity). Off: legacy "
      "positive zero crossing (fixed velocity).");
  _fireOnPeakAttachment =
      std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(
          _processor.getAPVTS(), "fireOnPeak", _fireOnPeak);

  _quantiseLabel.setFont(juce::Font(juce::FontOptions().withHeight(12.0f)));
  _quantiseLabel.setColour(juce::Label::textColourId, MenuTheme::labelColour);
  _quantiseAmount.setComponentID("masterQuantAmount");
  _quantiseAmount.setSliderStyle(juce::Slider::LinearHorizontal);
  _quantiseAmount.setTextBoxStyle(juce::Slider::TextBoxRight, false, 46, 18);
  _quantiseAmount.setTooltip(
      "How strongly nodes that have a grid are pulled to it. 0: no quantising. "
      "Nodes without a grid are not affected.");
  _quantiseAttachment =
      std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(
          _processor.getAPVTS(), "masterQuantAmount", _quantiseAmount);
  _quantiseAmount.setNumDecimalPlacesToDisplay(2);

  _tabClose.onClick = [this] {
    if (onClose)
      onClose();
  };

  _tabCpg.onClick = [this] { setTab(0); };
  _tabMixer.onClick = [this] { setTab(1); };

  setTab(0);
}

void MainMenu::paint(juce::Graphics& g) {
  g.fillAll(MenuTheme::guiBackground);
}

void MainMenu::setTab(int tab) {
  _tab = tab;
  _tabCpg.setColour(
      juce::TextButton::buttonColourId,
      tab == 0 ? MenuTheme::downBackground : MenuTheme::background);
  _tabMixer.setColour(
      juce::TextButton::buttonColourId,
      tab == 1 ? MenuTheme::downBackground : MenuTheme::background);

  const bool cpg = tab == 0;
  _newPreset.setVisible(cpg);
  _savePreset.setVisible(cpg);
  _loadPreset.setVisible(cpg);
  _fireOnPeak.setVisible(cpg);
  _quantiseLabel.setVisible(cpg);
  _quantiseAmount.setVisible(cpg);
  _version.setVisible(cpg);
  _mixer.setVisible(!cpg);
  resized();
}

void MainMenu::refresh() {
  _mixer.refresh();
}

void MainMenu::resized() {
  auto area = getLocalBounds().reduced(6);

  auto tabRow = area.removeFromTop(26);
  auto closeArea = tabRow.removeFromRight(30);
  _tabClose.setBounds(closeArea.reduced(2));
  _tabCpg.setBounds(tabRow.removeFromLeft(tabRow.getWidth() / 2).reduced(2));
  _tabMixer.setBounds(tabRow.reduced(2));

  area.removeFromTop(8);

  if (_tab == 0) {
    _version.setBounds(area.removeFromBottom(20).reduced(2));
    _newPreset.setBounds(area.removeFromTop(28));
    area.removeFromTop(6);
    _savePreset.setBounds(area.removeFromTop(28));
    area.removeFromTop(6);
    _loadPreset.setBounds(area.removeFromTop(28));
    area.removeFromTop(10);
    _fireOnPeak.setBounds(area.removeFromTop(24));
    area.removeFromTop(10);
    _quantiseLabel.setBounds(area.removeFromTop(16));
    _quantiseAmount.setBounds(area.removeFromTop(22));
  } else {
    _mixer.setBounds(area);
  }
}

}  // namespace neurythmic
