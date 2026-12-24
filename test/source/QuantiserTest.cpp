// The quantiser as the 2017 dissertation specifies it: a note is delayed, then
// moved towards the closest allowed line by a share of the distance.
#include <gtest/gtest.h>

#include <cmath>
#include <map>
#include <vector>

#include <juce_audio_processors/juce_audio_processors.h>

#include "Neurythmic/Neurythmic.h"
#include "QuantisedEventQueue.h"

namespace {

using GridType = QuantisedEventQueue::gridType;

struct Played {
  double free;    // lines, where the note sounds without quantising
  double actual;  // lines
};

// One note at each of 96 places in a bar of 2 s.
std::vector<Played> play(unsigned rate,
                         GridType grid,
                         unsigned multiple,
                         unsigned offset,
                         float amount) {
  const int lines = grid == GridType::_24th ? 24 : 32;
  const double samplesPerLine = rate * 2.0 / lines;
  std::vector<Played> result;
  for (int i = 0; i < 96; ++i) {
    QuantisedEventQueue queue(rate, 30.0f);
    queue.setNoteDelayTempo(30.0f);
    queue.setNodeGrid(1, grid);
    queue.setNodeGridMultiple(1, multiple);
    queue.setNodeGridOffset(1, offset);
    queue.setQuantiseAmount(1.0f);
    queue.setQuantiseAmount(1u, amount);
    const double at = lines + (i + 0.5) * lines / 96.0;
    queue.seekToBars(at / lines);
    queue.addEvent({1, 1.0});
    for (int s = 1; s < 6 * static_cast<int>(rate); ++s) {
      queue.tick();
      if (queue.getNote().nodeID == 1u) {
        result.push_back({at + queue.getNoteDelay() / samplesPerLine + offset,
                          at + s / samplesPerLine});
        break;
      }
    }
  }
  return result;
}

double closest(double x, unsigned multiple, unsigned offset) {
  return std::round((x - offset) / multiple) * multiple + offset;
}

struct Note {
  int note;
  double bars;
};

// Plays a network of four children at 120 bpm in 4/4.
std::vector<Note> playNetwork(bool host,
                              double startBar,
                              int stoppedBlocks,
                              double loopBars,
                              int seconds,
                              GridType grid = GridType::_32nd) {
  neurythmic::FakeTempoSource tempo;
  neurythmic::PluginProcessor p;
  tempo.info.hasHost = tempo.info.hasPpq = host;
  tempo.info.bpm = 120.0;
  if (host)
    p.setTempoSource(&tempo);
  auto* rootFreq = p.getAPVTS().getParameter("rootFreq");
  rootFreq->setValueNotifyingHost(rootFreq->convertTo0to1(0.5f));
  p.setRateAndBufferSizeDetails(44100.0, 256);
  p.prepareToPlay(44100.0, 256);
  auto& c = p.getController();
  for (int i = 1; i <= 4; ++i) {
    const int id = c.createChild(0);
    c.setNodeFrequencyMultiple(id, i);
    c.setNodeQuantiseGrid(id, grid);
    c.setNodeQuantiseMultiple(id, 4.0f);
  }
  juce::AudioBuffer<float> buffer(2, 256);
  double position = startBar * 88200.0;
  tempo.info.ppqPosition = position / 22050.0;
  if (loopBars > 0.0) {
    tempo.info.isLooping = tempo.info.hasLoopPoints = true;
    tempo.info.ppqLoopEnd = loopBars * 4.0;
  }
  for (int i = 0; i < stoppedBlocks; ++i) {
    juce::MidiBuffer midi;
    p.processBlock(buffer, midi);
    EXPECT_TRUE(midi.isEmpty());
  }
  tempo.info.isPlaying = host;
  std::vector<Note> notes;
  double played = 0.0;
  while (played < seconds * 44100.0) {
    int n = 256;
    if (loopBars > 0.0)
      n = std::min(n, static_cast<int>(loopBars * 88200.0 - position));
    buffer.setSize(2, n, false, false, true);
    juce::MidiBuffer midi;
    tempo.info.ppqPosition = position / 22050.0;
    p.processBlock(buffer, midi);
    for (const auto m : midi)
      if (m.getMessage().isNoteOn())
        notes.push_back({m.getMessage().getNoteNumber(),
                         startBar + (played + m.samplePosition) / 88200.0});
    played += n;
    position += n;
    if (loopBars > 0.0 && position >= loopBars * 88200.0)
      position = 0.0;
  }
  return notes;
}

double distanceFrom(double x, double step) {
  return std::abs(x - std::round(x / step) * step);
}

constexpr double kSample = 1.0 / 88200.0;  // bars

}  // namespace

TEST(QuantiserSpecification, NotesGoToTheClosestLine) {
  for (unsigned rate : {44100u, 48000u})
    for (GridType grid : {GridType::_24th, GridType::_32nd})
      for (unsigned multiple : {8u, 4u, 2u, 1u})
        for (unsigned offset : {0u, 3u}) {
          const auto notes = play(rate, grid, multiple, offset, 1.0f);
          ASSERT_EQ(notes.size(), 96u);
          for (const auto& n : notes) {
            const double line = closest(n.actual, multiple, offset);
            EXPECT_NEAR(n.actual, line, 0.01);
            EXPECT_LE(std::abs(n.free - line), 0.5 * multiple + 0.01);
          }
        }
}

TEST(QuantiserSpecification, FreedomIsTheShareOfTheDistanceThatIsLeft) {
  for (float amount : {0.0f, 0.1f, 0.5f, 0.8f}) {
    for (const auto& n : play(44100, GridType::_32nd, 8, 0, amount)) {
      const double line = closest(n.free, 8, 0);
      if (std::abs(std::abs(n.free - line) - 4.0) < 0.01)
        continue;  // halfway: either line is right
      EXPECT_NEAR(n.actual, n.free + amount * (line - n.free), 0.01);
    }
  }
}

TEST(QuantiserHost, NotesLandOnTheHostsGridFromTheStart) {
  for (double start : {0.0, 2.5, -1.0}) {
    const auto notes = playNetwork(true, start, 100, 0.0, 16);
    ASSERT_GT(notes.size(), 60u);
    for (const auto& n : notes)
      EXPECT_LE(distanceFrom(n.bars, n.note == 60 ? 1.0 : 0.125), 1.5 * kSample)
          << "note " << n.note << " at bar " << n.bars;
    EXPECT_NEAR(notes[0].bars, start, 0.126);
  }
}

TEST(QuantiserHost, WithoutPreparationOnlyTheFirstNotesAreLate) {
  for (const auto& n : playNetwork(true, 0.0, 0, 0.0, 16))
    if (n.bars > 0.1)
      EXPECT_LE(distanceFrom(n.bars, n.note == 60 ? 1.0 : 0.125),
                1.5 * kSample);
}

TEST(QuantiserHost, ANetworkPlaysThePatternItPlaysWithoutAHost) {
  // The free places of the notes relative to the root's.
  auto pattern = [](const std::vector<Note>& notes) {
    std::map<int, std::vector<double>> result;
    double root = -1.0;
    for (const auto& n : notes) {
      if (n.note == 60)
        root = n.bars;
      else if (n.bars > 8.0 && root >= 0.0)
        result[n.note].push_back(n.bars - root);
    }
    return result;
  };
  auto a = pattern(playNetwork(false, 0.0, 0, 0.0, 24, GridType::unQuantised));
  auto b = pattern(playNetwork(true, 0.0, 100, 0.0, 24, GridType::unQuantised));
  ASSERT_EQ(a.size(), 4u);
  ASSERT_EQ(b.size(), 4u);
  for (auto& [note, places] : a)
    for (double x : places) {
      double nearest = 1.0;
      for (double y : b[note])
        nearest = std::min(nearest, std::abs(x - y));
      EXPECT_LT(nearest, 0.02) << "note " << note;
    }
}

TEST(QuantiserHost, ALoopRepeatsWithoutAGap) {
  const auto notes = playNetwork(true, 0.0, 100, 2.0, 24);
  std::vector<std::vector<Note>> passes(6);
  for (const auto& n : notes) {
    const int pass = static_cast<int>((n.bars + kSample) / 2.0);
    if (pass < 6)
      passes[static_cast<size_t>(pass)].push_back(n);
  }
  for (size_t pass = 2; pass < 6; ++pass) {
    ASSERT_EQ(passes[pass].size(), passes[1].size());
    for (size_t i = 0; i < passes[pass].size(); ++i)
      EXPECT_NEAR(passes[pass][i].bars - 2.0 * static_cast<double>(pass),
                  passes[1][i].bars - 2.0, 3.0 * kSample);
  }
  for (const auto& n : notes)
    EXPECT_LE(distanceFrom(n.bars, n.note == 60 ? 1.0 : 0.125), 3.0 * kSample);
}

TEST(QuantiserMenu, ClickingTheGridSetsTheOffset) {
  neurythmic::ConstraintGUI view;
  view.setBounds(0, 0, 320, 80);
  view.setGrid(GridType::_32nd);
  int offset = -1;
  view.onOffsetChange = [&](int x) { offset = x; };
  const auto now = juce::Time::getCurrentTime();
  const juce::Point<float> at(51.0f, 40.0f);
  view.mouseDown(
      juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), at,
                       juce::ModifierKeys::leftButtonModifier, 0.0f, 0.0f, 0.0f,
                       0.0f, 0.0f, &view, &view, now, at, now, 1, false));
  EXPECT_EQ(offset, 5);
}
