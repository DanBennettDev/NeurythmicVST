#pragma once

#include <cstdint>
#include <math.h>

/*! \class QuantiseGrid_soft
 *   \brief Engine: mechanics for the variable quantiser, used in
 * QuantisedEventQueue - see that class for more detail
 */
class QuantiseGrid_soft {
public:
  struct noteCoordinate {
    uint64_t gridline;
    float phase;

    noteCoordinate(uint64_t g, float p);
    bool operator<(const noteCoordinate& other);
    bool operator<=(const noteCoordinate& other);
  };

  QuantiseGrid_soft(unsigned id,
                    unsigned divisions,
                    unsigned sampleRate,
                    float tempo);

  noteCoordinate tick();

  unsigned getID();

  noteCoordinate getMarker() const;

  /// Directly positions the grid at a musical coordinate. Used when the host
  /// transport seeks: O(1), never advances tick-by-tick.
  void setPosition(uint64_t marker, float phase);

  noteCoordinate getBarStart();

  noteCoordinate getPlaceWithinBar();

  noteCoordinate jumpToNextBar();

  void resetToBarStart();

  noteCoordinate jumpToNextDivision();

  void setTempo(float tempo);

  void setSampleRate(unsigned sampleRate);

  void setDelay(double samples);

  float getTempo() const;

  unsigned getSampleRate() const;

  bool getIsNoteDue(noteCoordinate noteMarker);

  /// Where a note that is detected now should sound. It is delayed by the note
  /// delay and by `offset` lines, then moved towards the closest allowed line:
  /// every `gridMultiple` lines, shifted by `offset`. The share of the distance
  /// it moves is the quantise amount. A place that has passed means at once.
  noteCoordinate getNoteCoordinate(unsigned gridMultiple, unsigned offset);
  /// As above, but only delayed. `extraSamples` adds to the note delay.
  noteCoordinate getNoteCoordinateUnquantised(double extraSamples = 0.0);

  float getQuantiseAmount();
  void setQuantiseAmount(float amount);

private:
  static noteCoordinate _toCoordinate(double lines);
  void _setPhaseDelta();
  void _incrementDivision();

  unsigned _id;
  double _phase;
  unsigned _sampleRate;
  unsigned _divisions;
  float _tempo;
  double _phaseDelta;
  uint64_t _gridMarker;
  uint64_t _nextBar;
  float _quantiseAmount;
  double _delaySamples;
};