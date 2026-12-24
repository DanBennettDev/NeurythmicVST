#include "QuantiseGrid_soft.h"

#include <algorithm>
#include <cmath>

QuantiseGrid_soft::noteCoordinate::noteCoordinate(uint64_t g, float p) {
  gridline = g;
  phase = p;
}

bool QuantiseGrid_soft::noteCoordinate::operator<(const noteCoordinate& other) {
  if (gridline < other.gridline) {
    return true;
  }
  if (gridline == other.gridline) {
    return phase < other.phase;
  }
  return false;
}

bool QuantiseGrid_soft::noteCoordinate::operator<=(
    const noteCoordinate& other) {
  if (gridline < other.gridline) {
    return true;
  }
  if (gridline == other.gridline) {
    return phase <= other.phase;
  }
  return false;
}

QuantiseGrid_soft::QuantiseGrid_soft(unsigned id,
                                     unsigned divisions,
                                     unsigned sampleRate,
                                     float tempo) {
  _id = id;
  _divisions = divisions;
  _sampleRate = sampleRate;
  _tempo = tempo;
  _gridMarker = 0;
  _nextBar = _divisions;
  _phase = 0.0;
  _setPhaseDelta();
  _quantiseAmount = 1;
  _delaySamples = 0;
}

QuantiseGrid_soft::noteCoordinate QuantiseGrid_soft::tick() {
  _phase += _phaseDelta;
  if (_phase >= 1.0) {
    _phase -= 1.0;
    _incrementDivision();
  }

  return noteCoordinate(_gridMarker, static_cast<float>(_phase));
}

unsigned QuantiseGrid_soft::getID() {
  return _id;
}

QuantiseGrid_soft::noteCoordinate QuantiseGrid_soft::getMarker() const {
  return noteCoordinate(_gridMarker, static_cast<float>(_phase));
}

void QuantiseGrid_soft::setPosition(uint64_t marker, float phase) {
  _gridMarker = marker;
  // Keep phase in [0, 1) so the next tick behaves like a normal tick.
  while (phase >= 1.0f) {
    phase -= 1.0f;
    ++_gridMarker;
  }
  while (phase < 0.0f && _gridMarker > 0) {
    phase += 1.0f;
    --_gridMarker;
  }
  if (phase < 0.0f)
    phase = 0.0f;
  _phase = phase;
  _nextBar =
      ((_gridMarker / _divisions) + 1) * static_cast<uint64_t>(_divisions);
}

QuantiseGrid_soft::noteCoordinate QuantiseGrid_soft::getBarStart() {
  return noteCoordinate(_gridMarker - (_gridMarker % (int)_divisions), _phase);
}

QuantiseGrid_soft::noteCoordinate QuantiseGrid_soft::getPlaceWithinBar() {
  return noteCoordinate(_gridMarker - getBarStart().gridline, _phase);
}

QuantiseGrid_soft::noteCoordinate QuantiseGrid_soft::jumpToNextBar() {
  _phase = 0;
  _gridMarker = _nextBar;
  _nextBar = _gridMarker + _divisions;
  return noteCoordinate(_gridMarker, static_cast<float>(_phase));
}

void QuantiseGrid_soft::resetToBarStart() {
  if (getPlaceWithinBar().gridline == 0) {
    _phase = 0;
    return;
  }
  _phase = 0;
  _gridMarker = _nextBar;
  _nextBar = _gridMarker + _divisions;
}

QuantiseGrid_soft::noteCoordinate QuantiseGrid_soft::jumpToNextDivision() {
  _phase = 0;
  _incrementDivision();
  return noteCoordinate(_gridMarker, static_cast<float>(_phase));
}

void QuantiseGrid_soft::setTempo(float tempo) {
  _tempo = tempo;
  _setPhaseDelta();
}

void QuantiseGrid_soft::setSampleRate(unsigned sampleRate) {
  _sampleRate = sampleRate;
  _setPhaseDelta();
}

void QuantiseGrid_soft::setDelay(double samples) {
  _delaySamples = samples;
}

float QuantiseGrid_soft::getTempo() const {
  return _tempo;
}

unsigned QuantiseGrid_soft::getSampleRate() const {
  return (unsigned)_sampleRate;
}

bool QuantiseGrid_soft::getIsNoteDue(
    QuantiseGrid_soft::noteCoordinate noteMarker) {
  if (noteMarker.gridline < _gridMarker) {
    return true;
  }
  if (noteMarker.gridline == _gridMarker) {
    return noteMarker.phase < _phase;
  }
  return false;
}

void QuantiseGrid_soft::setQuantiseAmount(float amount) {
  _quantiseAmount = std::min(1.0f, std::max(0.0f, amount));
}

float QuantiseGrid_soft::getQuantiseAmount() {
  return _quantiseAmount;
}

QuantiseGrid_soft::noteCoordinate QuantiseGrid_soft::_toCoordinate(
    double lines) {
  // A hair below a line is that line, not the end of the one before.
  const double line = std::floor(std::max(0.0, lines) + 1e-6);
  return noteCoordinate(static_cast<uint64_t>(line),
                        static_cast<float>(std::max(0.0, lines - line)));
}

QuantiseGrid_soft::noteCoordinate
QuantiseGrid_soft::getNoteCoordinateUnquantised(double extraSamples) {
  return _toCoordinate(static_cast<double>(_gridMarker) + _phase +
                       (_delaySamples + extraSamples) * _phaseDelta);
}

QuantiseGrid_soft::noteCoordinate QuantiseGrid_soft::getNoteCoordinate(
    unsigned gridMultiple,
    unsigned offset) {
  const double spacing = std::max(1u, gridMultiple);
  const double now = static_cast<double>(_gridMarker) + _phase;
  const double free = now + _delaySamples * _phaseDelta + offset;
  const double target =
      std::round((free - offset) / spacing) * spacing + offset;
  return _toCoordinate(free + _quantiseAmount * (target - free));
}

void QuantiseGrid_soft::_setPhaseDelta() {
  _phaseDelta =
      (static_cast<double>(_tempo) * _divisions) / (_sampleRate * 60.0);
}

void QuantiseGrid_soft::_incrementDivision() {
  if (_gridMarker++ == _nextBar) {
    _nextBar += (uint64_t)_divisions;
  }
}
