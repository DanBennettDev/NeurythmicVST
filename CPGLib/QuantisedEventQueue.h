#pragma once
#include <cstdint>
#include <array>
#include <mutex>
#include "QuantiseGrid_soft.h"
#include "core.h"

#define EVENTPOOLSIZE 1024
#define TEMPOCHANGETHRESHOLD 0.0001

/*! \class QuantisedEventQueue
 *  \brief Engine: Takes events as inputs and outputs them at the correct
 * quantised interval correct quantised interval depends on settings, quantiser
 * grid size, etc. introduces a delay. Push pull quantiser - moves incoming
 * events to nearest beat
 */

class QuantisedEventQueue {
public:
  using noteCoordinate = QuantiseGrid_soft::noteCoordinate;

  QuantisedEventQueue(unsigned sampleRate, float tempo);
  QuantisedEventQueue(const QuantisedEventQueue& rhs);

  /// struct specifying for the events the queue quantises
  struct outputEvent {
    unsigned nodeID;
    double velocity;

    bool operator<(const outputEvent& rhs) { return nodeID < rhs.nodeID; }
  };

  /// the types of grids available to be quantised to
  enum class gridType { unQuantised, _24th, _32nd };

  // Thoughts - handling of multiple notes for same coord - take most recent
  //  build QuantisedNoteQueue to handle the note level side of this
  // allows setting of quantisation (or lack of) per node, plus divisions,
  // courseness, offset

  /// move the system forwards 1 sample
  void tick();

  /// add an event to the system
  void addEvent(outputEvent e);

  /// Adds the root's note for the bar line. The root is never quantised; when it
  /// sounds, it starts the bar of the grid.
  void addRootEvent(outputEvent e);

  /// Runs the nodes ahead of the grid, for a host: a note then sounds on time
  /// although the quantiser needs to see it early. `samples` is how far ahead
  /// they are now; it replaces the note delay. Root events are added at the bar
  /// line, but the root fires `rootLag` cycles later, at its peak. The other
  /// nodes' notes come that much earlier, so that they keep their place
  /// relative to the root's note. The host positions the grid, not the root.
  void setLead(double samples, double rootLag);
  /// Back to the note delay.
  void clearLead();

  /// Marks the waiting notes as from before a loop point (see loopToBars).
  void markCarried();
  /// Drops waiting notes that would have sounded after now without quantising.
  void dropAhead();

  /// set the sample rate of the system
  void setSampleRate(unsigned sampleRate);

  /// set the tempo in beats per minute
  void setTempo(float tempo);

  /// set the amount of quantisation (0=none, 1=strict)
  void setQuantiseAmount(float amount);

  void setQuantiseAmount(unsigned node, float amount);

  /// get the amount of quantisation (0=none, 1=strict)
  float getQuantiseAmount();
  float getQuantiseAmount(unsigned node);

  /// set the quantise grid type for the node
  void setNodeGrid(unsigned nodeID, gridType grid);
  /// sets the grid multiplier for the node (space between grid lines
  /// that are valid for beat placement)
  void setNodeGridMultiple(unsigned nodeID, unsigned mult);

  /// sets the grid offset
  void setNodeGridOffset(unsigned nodeID, unsigned off);

  unsigned getNoteDelay() const;

  /// Sets the tempo used to derive the fixed look-ahead delay, a quarter of a
  /// beat of this tempo. Pass bars per minute, as for the grid: a note can only
  /// go to the closest line if the delay is at least half the largest division
  /// (8 lines), and a quarter of a bar is enough on both grids.
  void setNoteDelayTempo(float bpm);

  /// Positions both grids from an absolute musical position in bars. O(1).
  void seekToBars(double bars);

  /// As seekToBars, but events that are still waiting keep their remaining
  /// delay. Used when the host loops: a note detected just before the loop
  /// point is due just after it.
  void loopToBars(double bars);

  /// Drops any events still waiting in either grid queue.
  void clearEvents();

  unsigned getSampleRate() const;
  float getTempo() const;
  gridType getNodeGrid(unsigned nodeID);
  unsigned getNodeGridMultiple(unsigned nodeID);
  unsigned getNodeGridOffset(unsigned nodeID);
  unsigned getNodeBarDivision(unsigned nodeID);

  /// Current marker/phase of one of the two grids (for diagnostics/tests).
  noteCoordinate getGridMarker(gridType grid) const;

  /// moves to the start of the next bar
  void syncToBarStart();

  /// returns any notes which are ready to be played (call every tick())
  outputEvent getNote();

private:
  struct queuedEvent {
    outputEvent event;
    noteCoordinate queueMarker;
    noteCoordinate freeMarker;  // where it would sound without quantising
    bool active;
    bool carried;  // waited across a loop point
    queuedEvent* next;

    queuedEvent()
        : event(),
          queueMarker(0, 0),
          freeMarker(0, 0),
          active{false},
          carried{false},
          next{nullptr} {}
  };

  struct nodeDetails {
    gridType grid;
    unsigned multiple;
    unsigned offset;
    float amount;

    nodeDetails() {
      grid = gridType::unQuantised;
      multiple = 1;
      offset = 0;
      amount = 1;
    }
  };

  class EventQueue {
  private:
    std::array<queuedEvent, EVENTPOOLSIZE> _pool;

    queuedEvent* _queueStart;
    queuedEvent* _queueEnd;
    queuedEvent* _cursor;

    queuedEvent* _getMem() {
      for (int i = 0; i < EVENTPOOLSIZE; i++) {
        if (!_pool[i].active) {
          return &_pool[i];
        }
      }
      return nullptr;
    }

    queuedEvent* _place(queuedEvent e) {
      queuedEvent* newEvent = _getMem();
      *newEvent = e;
      newEvent->active = true;
      newEvent->next = nullptr;

      if (e.queueMarker < _queueStart->queueMarker) {
        newEvent->next = _queueStart;
        _queueStart = newEvent;
        return _queueEnd;
      }

      _cursor = _queueStart;
      while (_cursor->next != nullptr &&
             _cursor->next->queueMarker < e.queueMarker) {
        _cursor = _cursor->next;
      }
      newEvent->next = _cursor->next;
      _cursor->next = newEvent;
      if (newEvent->next == nullptr) {
        _queueEnd = newEvent;
      }
      return _queueEnd;
    }

  public:
    EventQueue() {
      _queueStart = nullptr;
      _queueEnd = nullptr;
      _cursor = nullptr;
    }

    void add(queuedEvent e) {
      e.next = nullptr;
      e.active = true;
      if (_queueStart == nullptr) {
        _pool[0] = e;
        _queueStart = &_pool[0];
        _queueEnd = &_pool[0];
      } else {
        _place(e);
      }
    }

    outputEvent* getEvent(noteCoordinate currTime) {
      if (_queueStart == nullptr || currTime < _queueStart->queueMarker) {
        return nullptr;
      }
      outputEvent* ret = &_queueStart->event;
      _queueStart->active = false;
      _queueStart = _queueStart->next;
      return ret;
    }

    /// Moves every waiting event by the distance the grid was moved.
    void shift(noteCoordinate from, noteCoordinate to) {
      for (auto* e = _queueStart; e != nullptr; e = e->next) {
        uint64_t line = 0;
        float phase = e->queueMarker.phase - from.phase + to.phase;
        if (e->queueMarker.gridline > from.gridline)
          line = e->queueMarker.gridline - from.gridline;
        line += to.gridline;
        while (phase >= 1.0f) {
          phase -= 1.0f;
          ++line;
        }
        while (phase < 0.0f && line > 0) {
          phase += 1.0f;
          --line;
        }
        e->queueMarker = noteCoordinate(line, phase < 0.0f ? 0.0f : phase);
        e->carried = true;
      }
    }

    /// Drops a carried event of this node that is due within `lines` grid lines
    /// of `marker`. A loop restarts the nodes, so a node that fired just before
    /// the loop point can fire again just after it.
    void dropCarried(unsigned nodeID, noteCoordinate marker, double lines) {
      queuedEvent* previous = nullptr;
      for (auto* e = _queueStart; e != nullptr; previous = e, e = e->next) {
        const double distance =
            (static_cast<double>(marker.gridline) -
             static_cast<double>(e->queueMarker.gridline)) +
            (marker.phase - e->queueMarker.phase);
        if (!e->carried || e->event.nodeID != nodeID || distance > lines ||
            distance < -lines)
          continue;
        (previous == nullptr ? _queueStart : previous->next) = e->next;
        if (_queueEnd == e)
          _queueEnd = previous;
        e->active = false;
        return;
      }
    }

    void markCarried() {
      for (auto* e = _queueStart; e != nullptr; e = e->next)
        e->carried = true;
    }

    void dropAhead(noteCoordinate now) {
      queuedEvent* previous = nullptr;
      for (auto* e = _queueStart; e != nullptr; e = e->next) {
        if (e->freeMarker < now) {
          previous = e;
          continue;
        }
        (previous == nullptr ? _queueStart : previous->next) = e->next;
        if (_queueEnd == e)
          _queueEnd = previous;
        e->active = false;
      }
    }

    void clear() {
      for (auto& event : _pool)
        event.active = false;
      _queueStart = nullptr;
      _queueEnd = nullptr;
      _cursor = nullptr;
    }
  };

  void setNoteDelays();
  /// Grid lines that pass in `seconds` at the current grid tempo.
  double linesIn(double seconds, unsigned divisions) const;
  unsigned _delayNotes;
  bool _hasLead = false;
  double _lead = 0.0;     // samples
  double _rootLag = 0.0;  // root cycles (bars)
  double _rootLagSamples() const;
  float _tempo;
  float _noteDelayTempo;
  float _quantiseAmount;
  unsigned _sampleRate;
  nodeDetails nodes[MAX_NODES];
  EventQueue _eventQueue24;
  EventQueue _eventQueue32;

  outputEvent _nullEvent;

  QuantiseGrid_soft _grid24;
  QuantiseGrid_soft _grid32;
  noteCoordinate _mark24;
  noteCoordinate _mark32;
  std::mutex _queue_mutex;
};