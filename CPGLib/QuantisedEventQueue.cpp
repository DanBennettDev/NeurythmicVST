#include "QuantisedEventQueue.h"

// Two notes of one node closer than this (in seconds), one on each side of a
// loop point, are the same beat.
static constexpr double MIN_LOOP_NOTE_GAP = 0.02;

QuantisedEventQueue::QuantisedEventQueue(unsigned sampleRate, float tempo)
    : _grid24(0, 24, sampleRate, tempo),
      _grid32(0, 32, sampleRate, tempo),
      _mark24(0, 0),
      _mark32(0, 0) {
  _tempo = tempo;
  _noteDelayTempo = tempo;
  _sampleRate = sampleRate;
  setNoteDelays();
  _quantiseAmount = 1;
  _nullEvent.nodeID = -1;

  setNodeGrid(0, gridType::unQuantised);
  for (int i = 1; i < MAX_NODES; i++) {
    setNodeGrid(i, gridType::_32nd);
    setNodeGridMultiple(i, 8);
  }
}

QuantisedEventQueue::QuantisedEventQueue(const QuantisedEventQueue& rhs)
    : _grid24(0, 24, rhs.getSampleRate(), rhs.getTempo()),
      _grid32(0, 32, rhs.getSampleRate(), rhs.getTempo()),
      _mark24(0, 0),
      _mark32(0, 0) {
  _tempo = rhs.getTempo();
  _noteDelayTempo = rhs._noteDelayTempo;
  _sampleRate = rhs.getSampleRate();
  setNoteDelays();
}

void QuantisedEventQueue::addEvent(outputEvent e) {
  if (nodes[e.nodeID].grid != gridType::unQuantised) {
    unsigned mult = nodes[e.nodeID].multiple;
    unsigned off = nodes[e.nodeID].offset;
    queuedEvent qe;
    qe.event = e;
    // add to correct place in relevant queue
    switch (nodes[e.nodeID].grid) {
      case gridType::_32nd: {
        _grid32.setQuantiseAmount(nodes[e.nodeID].amount * _quantiseAmount);
        qe.queueMarker = _grid32.getNoteCoordinate(mult, off);
        qe.freeMarker = _grid32.getNoteCoordinateUnquantised();
        _eventQueue32.dropCarried(e.nodeID, qe.queueMarker,
                                  linesIn(MIN_LOOP_NOTE_GAP, 32));
        _eventQueue32.add(qe);
        return;
      }
      case gridType::_24th: {
        _grid24.setQuantiseAmount(nodes[e.nodeID].amount * _quantiseAmount);
        qe.queueMarker = _grid24.getNoteCoordinate(mult, off);
        qe.freeMarker = _grid24.getNoteCoordinateUnquantised();
        _eventQueue24.dropCarried(e.nodeID, qe.queueMarker,
                                  linesIn(MIN_LOOP_NOTE_GAP, 24));
        _eventQueue24.add(qe);
        return;
      }
    }

  } else {
    queuedEvent qe;
    qe.event = e;
    qe.queueMarker = _grid32.getNoteCoordinateUnquantised();
    qe.freeMarker = qe.queueMarker;
    _eventQueue32.dropCarried(e.nodeID, qe.queueMarker,
                              linesIn(MIN_LOOP_NOTE_GAP, 32));
    _eventQueue32.add(qe);
  }
}

void QuantisedEventQueue::addRootEvent(outputEvent e) {
  queuedEvent qe;
  qe.event = e;
  qe.queueMarker = _grid32.getNoteCoordinateUnquantised(_rootLagSamples());
  qe.freeMarker = qe.queueMarker;
  _eventQueue32.dropCarried(e.nodeID, qe.queueMarker,
                            linesIn(MIN_LOOP_NOTE_GAP, 32));
  _eventQueue32.add(qe);
}

void QuantisedEventQueue::setLead(double samples, double rootLag) {
  _hasLead = true;
  _lead = samples;
  _rootLag = rootLag;
  setNoteDelays();
}

void QuantisedEventQueue::clearLead() {
  if (!_hasLead)
    return;
  _hasLead = false;
  _rootLag = 0.0;
  setNoteDelays();
}

void QuantisedEventQueue::markCarried() {
  _eventQueue24.markCarried();
  _eventQueue32.markCarried();
}

void QuantisedEventQueue::dropAhead() {
  _eventQueue24.dropAhead(_grid24.getMarker());
  _eventQueue32.dropAhead(_grid32.getMarker());
}

double QuantisedEventQueue::_rootLagSamples() const {
  return _tempo > 0.0f ? _rootLag * _sampleRate * 60.0 / _tempo : 0.0;
}

void QuantisedEventQueue::tick() {
  _mark32 = _grid32.tick();
  _mark24 = _grid24.tick();
}

QuantisedEventQueue::outputEvent QuantisedEventQueue::getNote() {
  outputEvent* e = _eventQueue24.getEvent(_mark24);
  if (e != nullptr) {
    return *e;
  };
  e = _eventQueue32.getEvent(_mark32);
  if (e != nullptr) {
    if (e->nodeID == 0 && !_hasLead) {
      syncToBarStart();
    }
    return *e;
  };

  return _nullEvent;
}

void QuantisedEventQueue::setSampleRate(unsigned sampleRate) {
  _sampleRate = sampleRate;
  _grid24.setSampleRate(sampleRate);
  _grid32.setSampleRate(sampleRate);
  setNoteDelays();
}

void QuantisedEventQueue::setTempo(float tempo) {
  float changeTempo = (tempo / _tempo) - 1;
  if (changeTempo > TEMPOCHANGETHRESHOLD ||
      (-1 * changeTempo) > TEMPOCHANGETHRESHOLD) {
    _tempo = tempo;
    _grid24.setTempo(tempo);
    _grid32.setTempo(tempo);
    setNoteDelays();
  }
}

void QuantisedEventQueue::setQuantiseAmount(float amount) {
  if (amount < 0) {
    amount = 0;
  } else if (amount > 1) {
    amount = 1;
  }
  _quantiseAmount = amount;
  _grid24.setQuantiseAmount(amount);
  _grid32.setQuantiseAmount(amount);
}

void QuantisedEventQueue::setQuantiseAmount(unsigned node, float amount) {
  if (amount < 0) {
    amount = 0;
  } else if (amount > 1) {
    amount = 1;
  }
  nodes[node].amount = amount;
}

float QuantisedEventQueue::getQuantiseAmount() {
  return _quantiseAmount;
}

float QuantisedEventQueue::getQuantiseAmount(unsigned node) {
  return nodes[node].amount;
}

unsigned QuantisedEventQueue::getSampleRate() const {
  return _sampleRate;
}

float QuantisedEventQueue::getTempo() const {
  return _tempo;
}

void QuantisedEventQueue::setNodeGrid(unsigned nodeID, gridType grid) {
  if (nodeID == 0) {
    // node 0 must remain free running - it syncs the rest
    return;
  }
  nodes[nodeID].grid = grid;
}

void QuantisedEventQueue::setNodeGridMultiple(unsigned nodeID, unsigned mult) {
  nodes[nodeID].multiple = mult;
}

void QuantisedEventQueue::setNodeGridOffset(unsigned nodeID, unsigned off) {
  nodes[nodeID].offset = off;
}

QuantisedEventQueue::gridType QuantisedEventQueue::getNodeGrid(
    unsigned nodeID) {
  return nodes[nodeID].grid;
}

unsigned QuantisedEventQueue::getNodeGridMultiple(unsigned nodeID) {
  return nodes[nodeID].multiple;
}

unsigned QuantisedEventQueue::getNodeGridOffset(unsigned nodeID) {
  return nodes[nodeID].offset;
}

unsigned QuantisedEventQueue::getNodeBarDivision(unsigned nodeID) {
  float grid;
  if (nodes[nodeID].grid == gridType::_24th) {
    grid = 24;
  } else if (nodes[nodeID].grid == gridType::_32nd) {
    grid = 32;
  } else {
    return 0;
  }

  return (unsigned)(grid / nodes[nodeID].multiple);
}

void QuantisedEventQueue::syncToBarStart() {
  _grid24.resetToBarStart();
  _grid32.resetToBarStart();
}

void QuantisedEventQueue::setNoteDelays() {
  // All notes are delayed by the same time; this allows free and quantised
  // notes to be played alongside each other (see setNoteDelayTempo).
  const float delayTempo = _noteDelayTempo > 0.0f ? _noteDelayTempo : 120.0f;
  _delayNotes = (unsigned)((_sampleRate * 60) / (delayTempo * 4));
  const double nodeDelay =
      _hasLead ? _lead - _rootLagSamples() : static_cast<double>(_delayNotes);
  _grid24.setDelay(nodeDelay);
  _grid32.setDelay(nodeDelay);
}

unsigned QuantisedEventQueue::getNoteDelay() const {
  return _delayNotes;
}

void QuantisedEventQueue::setNoteDelayTempo(float bpm) {
  if (bpm <= 0.0f)
    return;
  _noteDelayTempo = bpm;
  setNoteDelays();
}

void QuantisedEventQueue::seekToBars(double bars) {
  if (bars < 0.0)
    bars = 0.0;

  auto seed = [bars](QuantiseGrid_soft& grid, unsigned divisions) {
    const double step = bars * static_cast<double>(divisions);
    const auto marker = static_cast<uint64_t>(step);
    const auto phase = static_cast<float>(step - static_cast<double>(marker));
    grid.setPosition(marker, phase);
  };

  seed(_grid24, 24);
  seed(_grid32, 32);
  _mark24 = _grid24.getMarker();
  _mark32 = _grid32.getMarker();
}

void QuantisedEventQueue::loopToBars(double bars) {
  const auto from24 = _grid24.getMarker();
  const auto from32 = _grid32.getMarker();
  seekToBars(bars);
  _eventQueue24.shift(from24, _mark24);
  _eventQueue32.shift(from32, _mark32);
}

double QuantisedEventQueue::linesIn(double seconds, unsigned divisions) const {
  return seconds * static_cast<double>(_tempo) / 60.0 * divisions;
}

void QuantisedEventQueue::clearEvents() {
  _eventQueue24.clear();
  _eventQueue32.clear();
}

QuantisedEventQueue::noteCoordinate QuantisedEventQueue::getGridMarker(
    gridType grid) const {
  return grid == gridType::_24th ? _grid24.getMarker() : _grid32.getMarker();
}
