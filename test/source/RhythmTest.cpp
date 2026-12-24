#include <gtest/gtest.h>

#include <juce_audio_processors/juce_audio_processors.h>

#include "MatsuokaEngine.h"
#include "QuantiseGrid_soft.h"
#include "QuantisedEventQueue.h"
#include "Neurythmic/Neurythmic.h"

namespace {

using Grid = MatsuokaEngine::gridType;

struct TimedEvent {
  int sample;
  int note;

  bool operator==(const TimedEvent& other) const {
    return sample == other.sample && note == other.note;
  }
};

std::vector<TimedEvent> collectNoteOns(neurythmic::PluginProcessor& processor,
                                       neurythmic::FakeTempoSource& tempo,
                                       juce::AudioBuffer<float>& buffer,
                                       int blocks,
                                       int blockSize) {
  std::vector<TimedEvent> events;
  for (int block = 0; block < blocks; ++block) {
    tempo.info.ppqPosition +=
        (static_cast<double>(blockSize) * tempo.info.bpm / 60.0) / 44100.0;
    juce::MidiBuffer midi;
    processor.processBlock(buffer, midi);
    for (const auto metadata : midi) {
      const auto message = metadata.getMessage();
      if (message.isNoteOn())
        events.push_back({block * blockSize + metadata.samplePosition,
                          message.getNoteNumber()});
    }
  }
  return events;
}

std::unique_ptr<neurythmic::PluginProcessor> makeProcessor(
    neurythmic::FakeTempoSource& tempo) {
  auto processor = std::make_unique<neurythmic::PluginProcessor>();
  tempo.info.hasHost = true;
  tempo.info.isPlaying = true;
  tempo.info.bpm = 120.0;
  tempo.info.hasPpq = true;
  tempo.info.ppqPosition = 0.0;
  tempo.info.timeSigNumerator = 4;
  tempo.info.timeSigDenominator = 4;
  processor->setTempoSource(&tempo);
  processor->setRateAndBufferSizeDetails(44100.0, 512);
  processor->prepareToPlay(44100.0, 512);
  return processor;
}

}  // namespace

// ---------------------------------------------------------------------------
// C1 — time-signature -> 24/32 step bar mapping
// ---------------------------------------------------------------------------

TEST(TimeSignatureMapping, NumeratorAware) {
  EXPECT_EQ(neurythmic::mapTimeSignatureToGrid(3, 4), Grid::_24th);
  EXPECT_EQ(neurythmic::mapTimeSignatureToGrid(4, 4), Grid::_32nd);
  EXPECT_EQ(neurythmic::mapTimeSignatureToGrid(6, 8), Grid::_24th);
  EXPECT_EQ(neurythmic::mapTimeSignatureToGrid(2, 4), Grid::_24th);  // 16 -> 24
  EXPECT_EQ(neurythmic::mapTimeSignatureToGrid(5, 4), Grid::_32nd);  // 40 -> 32
  EXPECT_EQ(neurythmic::mapTimeSignatureToGrid(7, 8), Grid::_32nd);  // 28 tie
  EXPECT_EQ(neurythmic::mapTimeSignatureToGrid(2, 2), Grid::_32nd);  // 32
}

TEST(TimeSignatureMapping, BeatsPerBarUsesQuarterNotes) {
  EXPECT_NEAR(neurythmic::beatsPerBarForSignature(4, 4), 4.0, 1e-9);
  EXPECT_NEAR(neurythmic::beatsPerBarForSignature(3, 4), 3.0, 1e-9);
  EXPECT_NEAR(neurythmic::beatsPerBarForSignature(6, 8), 3.0, 1e-9);
  EXPECT_NEAR(neurythmic::beatsPerBarForSignature(2, 2), 4.0, 1e-9);
}

// ---------------------------------------------------------------------------
// A1 — quantiser tempo is bars-per-minute, independent of node 0
// ---------------------------------------------------------------------------

TEST(QuantiserTempo, OverrideSurvivesNodeFrequencyUpdates) {
  MatsuokaEngine engine(44100);

  engine.setQuantiserTempo(30.0f);
  engine.doQueuedActions();
  EXPECT_FLOAT_EQ(engine.getQuantiserTempo(), 30.0f);

  engine.setNodeFrequency(0, 2.0, false);
  engine.doQueuedActions();
  EXPECT_FLOAT_EQ(engine.getQuantiserTempo(), 30.0f);

  engine.clearQuantiserTempoOverride();
  engine.doQueuedActions();
  EXPECT_FLOAT_EQ(engine.getQuantiserTempo(),
                  60.0f * static_cast<float>(engine.getNodeFrequency(0)));
}

TEST(QuantiserTempo, DrivesGridAtBarsPerMinute) {
  MatsuokaEngine engine(44100);
  engine.setQuantiserTempo(30.0f);  // 30 bars/min, 32 steps/bar = 16 steps/s
  engine.doQueuedActions();

  for (int i = 0; i < 44100; ++i)
    engine.step();

  EXPECT_NEAR(static_cast<double>(engine.getQuantiserGridMarker(Grid::_32nd)),
              16.0, 1.0);
}

TEST(QuantiserTempo, DelayFollowsBeatTempoNotGridTempo) {
  MatsuokaEngine engine(44100);

  engine.setQuantiserNoteDelayTempo(120.0f);
  engine.doQueuedActions();
  const auto expectedDelay =
      static_cast<unsigned>((44100.0 * 60.0) / (120.0 * 4.0));
  EXPECT_EQ(engine.getQuantiserNoteDelay(), expectedDelay);

  engine.setQuantiserTempo(30.0f);
  engine.doQueuedActions();
  EXPECT_EQ(engine.getQuantiserNoteDelay(), expectedDelay);
}

// ---------------------------------------------------------------------------
// B3a — deterministic grid seeding from ppq/bars
// ---------------------------------------------------------------------------

TEST(QuantiserSeek, SeedsBothGridsFromBars) {
  MatsuokaEngine engine(44100);

  engine.seekQuantiserToBars(1.25);  // one bar + one beat in 4/4
  engine.doQueuedActions();
  EXPECT_EQ(engine.getQuantiserGridMarker(Grid::_32nd), 40u);  // 1.25 * 32
  EXPECT_NEAR(engine.getQuantiserGridPhase(Grid::_32nd), 0.0f, 1e-6f);
  EXPECT_EQ(engine.getQuantiserGridMarker(Grid::_24th), 30u);  // 1.25 * 24
  EXPECT_NEAR(engine.getQuantiserGridPhase(Grid::_24th), 0.0f, 1e-6f);

  engine.seekQuantiserToBars(1.26);
  engine.doQueuedActions();
  EXPECT_EQ(engine.getQuantiserGridMarker(Grid::_32nd), 40u);
  EXPECT_NEAR(engine.getQuantiserGridPhase(Grid::_32nd), 0.32f, 1e-4f);
  EXPECT_EQ(engine.getQuantiserGridMarker(Grid::_24th), 30u);
  EXPECT_NEAR(engine.getQuantiserGridPhase(Grid::_24th), 0.24f, 1e-4f);
}

TEST(QuantiserSeek, HugePositionIsSeededDirectly) {
  MatsuokaEngine engine(44100);

  engine.seekQuantiserToBars(10000.0);
  engine.doQueuedActions();
  EXPECT_EQ(engine.getQuantiserGridMarker(Grid::_32nd), 320000u);
  EXPECT_EQ(engine.getQuantiserGridMarker(Grid::_24th), 240000u);
}

TEST(QuantiserSeek, ClearDropsInFlightEvents) {
  QuantisedEventQueue queue(44100, 120.0f);
  queue.addEvent({1, 1.0});
  queue.clearEvents();

  for (int i = 0; i < 2000; ++i)
    queue.tick();

  const auto event = queue.getNote();
  EXPECT_EQ(event.nodeID, static_cast<unsigned>(-1));
}

// ---------------------------------------------------------------------------
// Transport determinism through processBlock
// ---------------------------------------------------------------------------

TEST(TransportDeterminism, RestartAfterResetReproducesEvents) {
  constexpr int blockSize = 512;
  constexpr int blocks = 200;
  juce::AudioBuffer<float> buffer(2, blockSize);

  // Baseline: a freshly started processor.
  neurythmic::FakeTempoSource firstTempo;
  auto first = makeProcessor(firstTempo);
  first->getController().createChild(0);
  first->getController().createChild(0);
  *first->getAPVTS().getRawParameterValue("masterQuantAmount") = 1.0f;
  first->applyHostGrid();
  const auto expected =
      collectNoteOns(*first, firstTempo, buffer, blocks, blockSize);
  ASSERT_FALSE(expected.empty());

  // Play, stop, reset the playhead to zero, then play again.
  neurythmic::FakeTempoSource secondTempo;
  auto second = makeProcessor(secondTempo);
  second->getController().createChild(0);
  second->getController().createChild(0);
  *second->getAPVTS().getRawParameterValue("masterQuantAmount") = 1.0f;
  second->applyHostGrid();

  juce::MidiBuffer warmup;
  for (int i = 0; i < 40; ++i) {
    secondTempo.info.ppqPosition +=
        (static_cast<double>(blockSize) * secondTempo.info.bpm / 60.0) /
        44100.0;
    second->processBlock(buffer, warmup);
  }

  secondTempo.info.isPlaying = false;
  juce::MidiBuffer stopped;
  second->processBlock(buffer, stopped);

  secondTempo.info.ppqPosition = 0.0;
  secondTempo.info.isPlaying = true;

  const auto actual =
      collectNoteOns(*second, secondTempo, buffer, blocks, blockSize);

  ASSERT_EQ(expected.size(), actual.size());
  for (size_t i = 0; i < expected.size(); ++i) {
    EXPECT_EQ(expected[i].sample, actual[i].sample) << "event " << i;
    EXPECT_EQ(expected[i].note, actual[i].note) << "event " << i;
  }
}

TEST(TransportDeterminism, PurePauseDoesNotResync) {
  constexpr int blockSize = 512;
  juce::AudioBuffer<float> buffer(2, blockSize);

  neurythmic::FakeTempoSource tempo;
  auto processor = makeProcessor(tempo);

  juce::MidiBuffer midi;
  for (int i = 0; i < 20; ++i) {
    tempo.info.ppqPosition +=
        (static_cast<double>(blockSize) * tempo.info.bpm / 60.0) / 44100.0;
    processor->processBlock(buffer, midi);
  }

  const int before = processor->getTransportResyncCount();

  tempo.info.isPlaying = false;
  processor->processBlock(buffer, midi);
  tempo.info.isPlaying = true;
  tempo.info.ppqPosition +=
      (static_cast<double>(blockSize) * tempo.info.bpm / 60.0) / 44100.0;
  processor->processBlock(buffer, midi);

  EXPECT_EQ(processor->getTransportResyncCount(), before);
}

TEST(TransportDeterminism, ResetWhileStoppedResyncsOnPlay) {
  constexpr int blockSize = 512;
  juce::AudioBuffer<float> buffer(2, blockSize);

  neurythmic::FakeTempoSource tempo;
  auto processor = makeProcessor(tempo);

  juce::MidiBuffer midi;
  for (int i = 0; i < 20; ++i) {
    tempo.info.ppqPosition +=
        (static_cast<double>(blockSize) * tempo.info.bpm / 60.0) / 44100.0;
    processor->processBlock(buffer, midi);
  }

  const int before = processor->getTransportResyncCount();

  tempo.info.isPlaying = false;
  processor->processBlock(buffer, midi);

  tempo.info.ppqPosition = 0.0;
  tempo.info.isPlaying = true;
  processor->processBlock(buffer, midi);

  EXPECT_GT(processor->getTransportResyncCount(), before);
}

// ---------------------------------------------------------------------------
// "Sync once" nodes restart with the network
// ---------------------------------------------------------------------------

TEST(SyncOnce, RestartsAfterOneBarAndAgainAfterAReset) {
  MatsuokaEngine engine(44100);
  engine.setNodeFrequency(0, 1.0, false);
  engine.addChild(0, 1);
  engine.setConnection(0, 1, 0.0);
  engine.setNodeFrequency(1, 1.37, false);
  engine.setNodeSynchMode(1, MatsuNode::synchMode::synchOnce);
  engine.doQueuedActions();

  for (int pass = 0; pass < 2; ++pass) {
    engine.reset();
    engine.doQueuedActions();
    EXPECT_EQ(engine.getNodeSynchMode(1), MatsuNode::synchMode::synchOnce);

    for (int i = 0; i < 44100 / 2; ++i)
      engine.step();
    EXPECT_EQ(engine.getNodeSynchMode(1), MatsuNode::synchMode::synchOnce)
        << "too early, pass " << pass;

    for (int i = 0; i < 44100 * 2; ++i)
      engine.step();
    EXPECT_EQ(engine.getNodeSynchMode(1), MatsuNode::synchMode::free)
        << "pass " << pass;
  }
}

TEST(SyncLock, EveryLockedChildFollowsTheParent) {
  MatsuokaEngine engine(44100);
  engine.setNodeFrequency(0, 1.0, false);
  for (unsigned id = 1; id <= 2; ++id) {
    engine.addChild(0, id);
    engine.setConnection(0, id, 0.0);
    engine.setNodeFrequency(id, 1.3, false);
    engine.setNodeSynchMode(id, MatsuNode::synchMode::synchLock);
  }
  engine.doQueuedActions();

  // Put the second child out of step. The next root event resets both.
  for (int i = 0; i < 10000; ++i)
    engine.step();
  engine.reset(2);
  engine.doQueuedActions();
  for (int i = 0; i < 44100 * 3; ++i)
    engine.step();
  EXPECT_NEAR(engine.getNodeOutput(1), engine.getNodeOutput(2), 1e-6);
}

TEST(TransportDeterminism, RewindInTheStoppingBlockResyncsOnPlay) {
  constexpr int blockSize = 512;
  juce::AudioBuffer<float> buffer(2, blockSize);
  neurythmic::FakeTempoSource tempo;
  auto processor = makeProcessor(tempo);

  juce::MidiBuffer midi;
  for (int i = 0; i < 20; ++i) {
    processor->processBlock(buffer, midi);
    tempo.info.ppqPosition +=
        (static_cast<double>(blockSize) * tempo.info.bpm / 60.0) / 44100.0;
  }
  const int before = processor->getTransportResyncCount();

  tempo.info.isPlaying = false;
  tempo.info.ppqPosition = 0.0;  // stop and return to the start in one step
  processor->processBlock(buffer, midi);
  tempo.info.isPlaying = true;
  processor->processBlock(buffer, midi);

  EXPECT_GT(processor->getTransportResyncCount(), before);
}

// ---------------------------------------------------------------------------
// Freedom: zero quantisation amount leaves the raw coordinate untouched
// ---------------------------------------------------------------------------

TEST(QuantiserFreedom, ZeroAmountKeepsRawCoordinate) {
  QuantiseGrid_soft grid(0, 32, 44100, 120.0f);
  for (int i = 0; i < 137; ++i)
    grid.tick();

  grid.setQuantiseAmount(0.0f);
  const auto raw = grid.getNoteCoordinateUnquantised();
  const auto free = grid.getNoteCoordinate(4, 1);
  EXPECT_EQ(free.gridline, raw.gridline + 1);  // the offset delays the note
  EXPECT_NEAR(free.phase, raw.phase, 1e-5f);
}

TEST(QuantiserFreedom, FullAmountSnapsToGrid) {
  QuantiseGrid_soft grid(0, 32, 44100, 120.0f);
  for (int i = 0; i < 137; ++i)
    grid.tick();

  grid.setQuantiseAmount(1.0f);
  const auto snapped = grid.getNoteCoordinate(4, 1);
  EXPECT_EQ(snapped.gridline % 4, 1u);
  EXPECT_NEAR(snapped.phase, 0.0f, 1e-5f);
}

// ---------------------------------------------------------------------------
// Unquantised notes keep their exact time
// ---------------------------------------------------------------------------

TEST(UnquantisedTiming, DelayIsTheSameFromEveryPosition) {
  // 30 bars/min at 44.1 kHz: a grid line is 2756.25 samples and the note delay
  // is 5512 samples, so the delay ends just before a grid line.
  QuantiseGrid_soft grid(0, 32, 44100, 30.0f);
  grid.setDelay(5512);
  const double samplesPerLine = 44100.0 * 60.0 / (30.0 * 32.0);

  for (int i = 0; i < 6000; ++i) {
    grid.tick();
    const auto now = grid.getMarker();
    const auto due = grid.getNoteCoordinateUnquantised();
    EXPECT_LT(due.phase, 1.0f);
    const double delay = (static_cast<double>(due.gridline - now.gridline) +
                          due.phase - now.phase) *
                         samplesPerLine;
    EXPECT_NEAR(delay, 5512.0, 2.0) << "tick " << i;
  }
}

// ---------------------------------------------------------------------------
// Notes that wait across a host loop
// ---------------------------------------------------------------------------

namespace {

// Ticks until the queue gives a note; -1 if it gives none.
int ticksToNote(QuantisedEventQueue& queue, int limit) {
  for (int i = 0; i < limit; ++i) {
    queue.tick();
    if (queue.getNote().nodeID != static_cast<unsigned>(-1))
      return i;
  }
  return -1;
}

// 120 BPM in 4/4: 30 bars/min, notes delayed by 5512 samples.
void setUpFreeQueue(QuantisedEventQueue& queue) {
  queue.setNoteDelayTempo(120.0f);
  queue.setNodeGrid(1, QuantisedEventQueue::gridType::unQuantised);
}

}  // namespace

TEST(LoopQueue, WaitingNoteKeepsItsRemainingDelay) {
  QuantisedEventQueue straight(44100, 30.0f);
  setUpFreeQueue(straight);
  straight.seekToBars(3.97);
  straight.addEvent({1, 1.0});
  const int expected = ticksToNote(straight, 20000);
  ASSERT_GT(expected, 2000);

  QuantisedEventQueue looped(44100, 30.0f);
  setUpFreeQueue(looped);
  looped.seekToBars(3.97);
  looped.addEvent({1, 1.0});
  for (int i = 0; i < 1000; ++i)
    looped.tick();
  looped.loopToBars(0.0);
  EXPECT_NEAR(ticksToNote(looped, 20000) + 1000, expected, 3);
}

TEST(LoopQueue, SameBeatOnBothSidesOfTheLoopSoundsOnce) {
  QuantisedEventQueue queue(44100, 30.0f);
  setUpFreeQueue(queue);
  queue.seekToBars(3.999);
  queue.addEvent({1, 1.0});
  for (int i = 0; i < 88; ++i)
    queue.tick();
  queue.loopToBars(0.0);
  queue.addEvent({1, 1.0});  // the restarted node fires on the loop point

  EXPECT_GE(ticksToNote(queue, 20000), 0);
  EXPECT_EQ(ticksToNote(queue, 20000), -1);
}

TEST(LoopJump, OnlyTheHostLoopCounts) {
  neurythmic::TempoInfo info;
  info.hasPpq = true;
  info.ppqPosition = 0.0;
  EXPECT_FALSE(neurythmic::isLoopJump(info, 7.98, 0.03));  // not looping

  info.isLooping = true;
  EXPECT_TRUE(neurythmic::isLoopJump(info, 7.98, 0.03));  // points unknown

  info.hasLoopPoints = true;
  info.ppqLoopStart = 0.0;
  info.ppqLoopEnd = 8.0;
  EXPECT_TRUE(neurythmic::isLoopJump(info, 7.98, 0.03));
  EXPECT_FALSE(neurythmic::isLoopJump(info, 5.0, 0.03));  // seek to the start
  info.ppqPosition = 2.0;
  EXPECT_FALSE(neurythmic::isLoopJump(info, 7.98, 0.03));  // seek elsewhere
}

TEST(LoopTransport, NotesDueAfterTheLoopPointStillSound) {
  constexpr int blockSize = 441;      // 0.02 quarter notes at 120 BPM
  constexpr int blocksPerPass = 400;  // two bars

  // Notes of a node at four hits a bar in each of passes 3 to 6 of a two-bar
  // loop, or in two bars played straight on. The root sounds at its peak, and
  // the network goes back to the loop start that much before the playhead: the
  // straight run counts the notes up to there.
  constexpr double rootLag = 0.0535;  // bars
  auto countNotes = [&](double phaseOffset, bool looping) {
    neurythmic::FakeTempoSource tempo;
    auto processor = makeProcessor(tempo);
    juce::AudioBuffer<float> buffer(2, blockSize);
    juce::MidiBuffer first;
    processor->processBlock(buffer, first);  // the root takes the host tempo
    auto& controller = processor->getController();
    const int child = controller.createChild(0);
    controller.setNodeQuantiseGrid(child, Grid::unQuantised);
    controller.setNodeFrequencyMultiple(child, 4.0);
    controller.setConnectionScaleFactor(0, child, 0.0);
    controller.setNodePhaseOffset(child, phaseOffset);
    const int childNote = controller.getNodeMidiNote(child);
    tempo.info.isLooping = tempo.info.hasLoopPoints = looping;
    tempo.info.ppqLoopEnd = blocksPerPass * 0.02;
    // Two bars elsewhere, then a jump: a node's phase offset is a delay line
    // that still holds what came before a restart, as it does in a loop.
    for (int block = 0; block < blocksPerPass; ++block) {
      tempo.info.ppqPosition = 400.0 + block * 0.02;
      juce::MidiBuffer midi;
      processor->processBlock(buffer, midi);
    }

    std::vector<int> counts;
    for (int pass = 0; pass < (looping ? 6 : 1); ++pass) {
      int count = 0;
      for (int block = 0; block < blocksPerPass; ++block) {
        tempo.info.ppqPosition = block * 0.02;
        juce::MidiBuffer midi;
        processor->processBlock(buffer, midi);
        for (const auto metadata : midi) {
          const double bars =
              (block * blockSize + metadata.samplePosition) / 88200.0;
          if (metadata.getMessage().isNoteOn() &&
              metadata.getMessage().getNoteNumber() == childNote &&
              (looping || bars < 2.0 - rootLag))
            ++count;
        }
      }
      if (pass >= 2 || !looping)
        counts.push_back(count);
    }
    return counts;
  };

  // The phase offset decides how close to the loop point the node fires. No
  // note is lost or doubled there.
  for (int step = 0; step <= 10; ++step) {
    const double phase = 0.02 * step;
    const int straight = countNotes(phase, false)[0];
    for (int count : countNotes(phase, true))
      EXPECT_EQ(count, straight) << "phase " << phase;
  }
}
