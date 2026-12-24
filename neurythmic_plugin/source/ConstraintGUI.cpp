#include "../include/Neurythmic/ConstraintGUI.h"

#include "../include/Neurythmic/MenuTheme.h"

namespace neurythmic {

ConstraintGUI::ConstraintGUI() = default;

void ConstraintGUI::setGrid(MatsuokaEngine::gridType grid) {
  switch (grid) {
    case MatsuokaEngine::gridType::_24th:
      _gridlineCount = 24;
      break;
    case MatsuokaEngine::gridType::_32nd:
      _gridlineCount = 32;
      break;
    case MatsuokaEngine::gridType::unQuantised:
    default:
      _gridlineCount = 0;
      break;
  }
  repaint();
}

void ConstraintGUI::setGridMultiplier(int mult) {
  _multiple = mult;
  repaint();
}

void ConstraintGUI::setGridOffset(int off) {
  _offset = off;
  repaint();
}

void ConstraintGUI::paint(juce::Graphics& g) {
  g.fillAll(MenuTheme::guiBackground);
  if (_gridlineCount <= 0)
    return;

  const float w = static_cast<float>(getWidth());
  const float h = static_cast<float>(getHeight());
  g.setColour(MenuTheme::sliderFill);
  for (int i = 0; i <= _gridlineCount; ++i) {
    const float x = static_cast<float>(i) * w / _gridlineCount;
    g.drawLine(x, 0.0f, x, h, 1.0f);
  }

  if (_offset > 0) {
    g.setColour(MenuTheme::offsetOverlay);
    g.fillRect(0.0f, 0.0f, static_cast<float>(_offset) * w / _gridlineCount, h);
  }

  const int spacing = juce::jmax(1, _multiple);
  g.setColour(MenuTheme::matrixHoverButton);
  for (int i = _offset % spacing; i < _gridlineCount; i += spacing) {
    const float x = static_cast<float>(i) * w / _gridlineCount;
    const float r = juce::jmin(4.0f, 0.4f * w / _gridlineCount);
    g.drawLine(x, 0.0f, x, h, 1.0f);
    g.fillEllipse(x - r, 0.5f * h - r, 2.0f * r, 2.0f * r);
  }
}

void ConstraintGUI::mouseDown(const juce::MouseEvent& e) {
  setOffsetFromMouse(e.position.x);
}

void ConstraintGUI::mouseDrag(const juce::MouseEvent& e) {
  setOffsetFromMouse(e.position.x);
}

void ConstraintGUI::setOffsetFromMouse(float x) {
  if (_gridlineCount <= 0 || getWidth() <= 0)
    return;
  const int line =
      juce::jlimit(0, _gridlineCount - 1,
                   juce::roundToInt(x * static_cast<float>(_gridlineCount) /
                                    static_cast<float>(getWidth())));
  if (line == _offset)
    return;
  setGridOffset(line);
  if (onOffsetChange)
    onOffsetChange(line);
}

}  // namespace neurythmic
