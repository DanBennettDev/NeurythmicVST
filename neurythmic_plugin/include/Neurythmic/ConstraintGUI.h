#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include "MatsuokaEngine.h"

namespace neurythmic {

// Horizontal strip showing the quantise grid for the constraint tab. Draws a
// number of vertical grid lines (24 or 32), with a dot on each line that notes
// are pulled to. Clicking or dragging sets the offset: the node plays that many
// lines later and the allowed lines move with it.
class ConstraintGUI : public juce::Component {
public:
  ConstraintGUI();

  void setGrid(MatsuokaEngine::gridType grid);
  void setGridMultiplier(int mult);
  void setGridOffset(int off);

  void paint(juce::Graphics&) override;
  void mouseDown(const juce::MouseEvent&) override;
  void mouseDrag(const juce::MouseEvent&) override;

  std::function<void(int)> onOffsetChange;

private:
  void setOffsetFromMouse(float x);
  int _gridlineCount = 0;
  int _multiple = 8;
  int _offset = 0;

  JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ConstraintGUI)
};

}  // namespace neurythmic
