#pragma once

#include <functional>
#include <memory>

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include "NetworkController.h"
#include "PluginProcessor.h"

namespace neurythmic {

// Strip below the network with the A/B slider (see NetworkMorph.h). The A and B
// buttons jump to an end; the end that edits go to is lit, both in between. The
// buttons on the right copy one end over the other.
class MorphBar : public juce::Component {
public:
  MorphBar(NetworkController& controller, PluginProcessor& processor);
  ~MorphBar() override = default;

  void resized() override;
  void paint(juce::Graphics&) override;

  // Lights the buttons for the slider's position (editor timer).
  void refresh();

  static constexpr int kHeight = 36;

private:
  void jumpTo(float position);

  NetworkController& _controller;
  PluginProcessor& _processor;
  juce::TextButton _a{"A"};
  juce::TextButton _b{"B"};
  juce::Slider _slider;
  std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment>
      _attachment;
  juce::TextButton _copyAToB{"Copy A to B"};
  juce::TextButton _copyBToA{"Copy B to A"};

  JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MorphBar)
};

}  // namespace neurythmic
