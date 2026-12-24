// The A/B slider: two settings of one network, and moving between them.
#include <gtest/gtest.h>

#include <cmath>

#include <juce_audio_processors/juce_audio_processors.h>

#include "Neurythmic/Neurythmic.h"

namespace {

using neurythmic::NetworkController;
using neurythmic::PluginProcessor;
namespace Props = neurythmic::NetworkState::Props;

struct Rig {
  neurythmic::FakeTempoSource tempo;
  PluginProcessor p;
  NetworkController& c;
  int n1 = 0;
  int n2 = 0;
  long played = 0;

  Rig() : c(p.getController()) {
    tempo.info.hasHost = true;
    tempo.info.isPlaying = true;
    tempo.info.bpm = 120.0;
    tempo.info.hasPpq = true;
    p.setTempoSource(&tempo);
    p.setRateAndBufferSizeDetails(44100.0, 512);
    p.prepareToPlay(44100.0, 512);
  }
  void network() {
    n1 = c.createChild(0);
    n2 = c.createChild(n1);
    c.addConnection(n2, n1);
    c.setConnectionScaleFactor(n2, n1, 2.0);
    c.setNodeFrequencyMultiple(n1, 2.0);
    c.setNodeFrequencyMultiple(n2, 4.0);
  }
  void slider(float s, bool service = true) {
    p.getAPVTS().getParameter("abMorph")->setValueNotifyingHost(s);
    if (service)
      p.serviceMessageThread();
  }
  void play(int blocks = 1) {
    juce::AudioBuffer<float> audio(2, 512);
    for (int i = 0; i < blocks; ++i) {
      juce::MidiBuffer midi;
      tempo.info.ppqPosition = played * 512 / 44100.0 * 2.0;
      p.processBlock(audio, midi);
      ++played;
    }
  }
  // B differs from A in every kind of setting.
  void makePair() {
    network();
    slider(1.0f);
    c.setNodeFrequencyMultiple(n1, 3.0);
    c.setNodePhaseOffset(n1, 0.4);
    c.setNodeSelfNoise(n2, 0.6);
    c.setNodeQuantiseAmount(n2, 0.2f);
    c.setNodeSynchMode(n2, MatsuNode::synchMode::synchLock);
    c.setConnectionScaleFactor(n2, n1, 6.0);
    c.updateConnectionPhase(0, n1, 0.25);
    drag(n2, {0.1f, 0.05f});
    slider(0.0f);
  }
  void drag(int id, juce::Point<float> by) {
    const auto from = c.getNodePosition(id);
    c.clearNodeSelection();
    c.setNodeSelected(id, true);
    c.setNodePositionOffsets(from);
    c.moveSelectedNodes(from + by);
    c.clearNodeSelection();
  }
  double engineWeight(int from, int to) {
    for (const auto& in : p.getEngine().getInputs(static_cast<unsigned>(to)))
      if (static_cast<int>(in.sourceID) == from)
        return in.weight;
    return -1.0;
  }
};

juce::ValueTree throughFile(PluginProcessor& p) {
  auto xml = p.createStateTree().createXml();
  auto copy = juce::parseXML(xml->toString());
  return juce::ValueTree::fromXml(*copy);
}

void expectEngineMatchesTree(Rig& r) {
  auto& e = r.p.getEngine();
  const double root = e.getNodeFrequency(0);
  for (int id : {r.n1, r.n2}) {
    const auto u = static_cast<unsigned>(id);
    EXPECT_NEAR(e.getNodeFrequency(u) / root, r.c.getNodeFrequencyMultiple(id),
                1e-6);
    EXPECT_NEAR(e.getNodePhaseOffset(u), r.c.getNodePhaseOffset(id), 1e-3);
    EXPECT_NEAR(e.getNodeSelfNoise(u), r.c.getNodeSelfNoise(id), 1e-9);
    EXPECT_NEAR(e.getQuantiseAmount(u), r.c.getNodeQuantiseAmount(id), 1e-6);
    EXPECT_EQ(static_cast<int>(e.getNodeSynchMode(u)),
              static_cast<int>(r.c.getNodeSynchMode(id)));
  }
}

}  // namespace

TEST(Morph, OtherEndCopiesUntilEdited) {
  Rig r;
  r.network();
  r.c.setNodeSelfNoise(r.n1, 0.3);
  EXPECT_TRUE(r.c.hasMorphEnd(0));
  EXPECT_FALSE(r.c.hasMorphEnd(1));
  r.slider(1.0f);
  EXPECT_DOUBLE_EQ(r.c.getNodeSelfNoise(r.n1), 0.3);

  // The same the other way round: a B without an A.
  Rig q;
  q.slider(1.0f);
  q.network();
  q.c.setNodeSelfNoise(q.n1, 0.7);
  EXPECT_FALSE(q.c.hasMorphEnd(0));
  EXPECT_TRUE(q.c.hasMorphEnd(1));
  q.slider(0.0f);
  EXPECT_DOUBLE_EQ(q.c.getNodeSelfNoise(q.n1), 0.7);
}

TEST(Morph, EditsGoToTheEndTheSliderIsAt) {
  Rig r;
  r.makePair();
  const auto a = r.c.getNodePosition(r.n2);
  EXPECT_DOUBLE_EQ(r.c.getNodeFrequencyMultiple(r.n1), 2.0);
  EXPECT_DOUBLE_EQ(r.c.getConnectionScaleFactor(r.n2, r.n1), 2.0);
  EXPECT_DOUBLE_EQ(r.c.getNodeSelfNoise(r.n2), 0.0);
  EXPECT_FLOAT_EQ(r.c.getNodeQuantiseAmount(r.n2), 1.0f);
  r.slider(1.0f);
  EXPECT_DOUBLE_EQ(r.c.getNodeFrequencyMultiple(r.n1), 3.0);
  EXPECT_DOUBLE_EQ(r.c.getConnectionScaleFactor(r.n2, r.n1), 6.0);
  EXPECT_DOUBLE_EQ(r.c.getNodeSelfNoise(r.n2), 0.6);
  EXPECT_FLOAT_EQ(r.c.getNodeQuantiseAmount(r.n2), 0.2f);
  EXPECT_NEAR(r.c.getNodePosition(r.n2).getX() - a.getX(), 0.1, 1e-5);
  r.slider(0.5f);
  EXPECT_DOUBLE_EQ(r.c.getNodeFrequencyMultiple(r.n1), 2.5);
  EXPECT_DOUBLE_EQ(r.c.getConnectionScaleFactor(r.n2, r.n1), 4.0);
  EXPECT_NEAR(r.c.getConnectionWeight(r.n2, r.n1),
              r.c.calcWeight(r.n2, r.n1, 4.0), 1e-9);
  EXPECT_NEAR(r.c.getNodePosition(r.n2).getX() - a.getX(), 0.05, 1e-5);
}

TEST(Morph, EditInBetweenKeepsItsValueAndShiftsBoth) {
  Rig r;
  r.makePair();
  r.slider(0.25f);
  r.c.setNodeFrequencyMultiple(r.n1, 2.75);  // was 2.25
  EXPECT_NEAR(r.c.getNodeFrequencyMultiple(r.n1), 2.75, 1e-9);
  r.c.setConnectionScaleFactor(r.n2, r.n1, 0.0);  // below what A can shift to
  EXPECT_NEAR(r.c.getConnectionScaleFactor(r.n2, r.n1), 0.0, 1e-9);
  r.drag(r.n1, {-0.04f, 0.02f});
  const auto moved = r.c.getNodePosition(r.n1);
  r.slider(0.0f);
  EXPECT_NEAR(r.c.getNodeFrequencyMultiple(r.n1), 2.5, 1e-9);
  EXPECT_NEAR(r.c.getNodePosition(r.n1).getX(), moved.getX(), 1e-5);
  EXPECT_NEAR(r.c.getConnectionWeight(0, r.n1), r.c.calcWeight(0, r.n1, 1.0),
              1e-9);
  r.slider(1.0f);
  EXPECT_NEAR(r.c.getNodeFrequencyMultiple(r.n1), 3.5, 1e-9);
  EXPECT_NEAR(r.c.getConnectionWeight(0, r.n1), r.c.calcWeight(0, r.n1, 1.0),
              1e-9);
}

TEST(Morph, PhaseTakesTheShortWayRound) {
  Rig r;
  r.network();
  r.c.setNodePhaseOffset(r.n1, 0.9);
  r.slider(1.0f);
  r.c.setNodePhaseOffset(r.n1, 0.1);
  r.slider(0.25f);
  EXPECT_NEAR(r.c.getNodePhaseOffset(r.n1), 0.95, 1e-6);
  r.slider(0.75f);
  EXPECT_NEAR(r.c.getNodePhaseOffset(r.n1), 0.05, 1e-6);
}

TEST(Morph, MidiAndGridAreShared) {
  Rig r;
  r.makePair();
  r.slider(1.0f);
  r.c.setNodeMidiNote(r.n1, 42);
  r.c.setNodeVolume(r.n1, 0.33f);
  r.c.setNodeMuted(r.n2, true);
  r.c.setNodeQuantiseGrid(r.n1, MatsuokaEngine::gridType::_32nd);
  r.c.setNodeQuantiseMultiple(r.n1, 4.0f);
  r.slider(0.0f);
  EXPECT_EQ(r.c.getNodeMidiNote(r.n1), 42);
  EXPECT_FLOAT_EQ(r.c.getNodeVolume(r.n1), 0.33f);
  EXPECT_TRUE(r.c.getNodeMuted(r.n2));
  EXPECT_EQ(static_cast<int>(r.c.getNodeQuantiseGrid(r.n1)),
            static_cast<int>(MatsuokaEngine::gridType::_32nd));
  EXPECT_FLOAT_EQ(r.c.getNodeQuantiseMultiple(r.n1), 4.0f);
}

TEST(Morph, NodesAndConnectionsAreShared) {
  Rig r;
  r.makePair();
  const int extra = r.c.createChild(0);
  r.slider(1.0f);
  EXPECT_EQ(r.c.getNodeCount(), 4);
  EXPECT_DOUBLE_EQ(r.c.getNodeFrequencyMultiple(extra), 2.0);
  r.c.removeConnection(r.n2, r.n1);
  r.play(3);
  r.c.deleteNode(extra);
  r.play(3);
  r.slider(0.5f);
  r.play(3);
  r.slider(0.0f);
  r.play(3);
  EXPECT_EQ(r.c.getNodeCount(), 3);
  EXPECT_FALSE(r.c.getIsConnected(r.n2, r.n1));
  EXPECT_LT(r.engineWeight(r.n2, r.n1), 0.0);
}

TEST(Morph, EngineFollowsAndReturnsExactly) {
  Rig r;
  r.makePair();
  r.play(4);
  const double w0 = r.engineWeight(r.n2, r.n1);
  expectEngineMatchesTree(r);
  for (float s : {0.2f, 0.5f, 0.8f, 1.0f, 0.3f, 0.0f}) {
    r.slider(s);
    r.play(2);
    expectEngineMatchesTree(r);
    if (s == 1.0f) {
      EXPECT_GT(std::abs(r.engineWeight(r.n2, r.n1) - w0), 0.1);
    }
  }
  EXPECT_DOUBLE_EQ(r.engineWeight(r.n2, r.n1), w0);
}

TEST(Morph, AudioThreadNeedsNoMessageThread) {
  // An offline render runs faster than the message-thread timer.
  Rig r;
  r.makePair();
  r.play(2);
  r.slider(1.0f, false);
  r.play(1);
  const double root = r.p.getEngine().getNodeFrequency(0);
  EXPECT_NEAR(r.p.getEngine().getNodeFrequency(1) / root, 3.0, 1e-6);
  r.slider(0.0f, false);
  r.play(1);
  EXPECT_NEAR(r.p.getEngine().getNodeFrequency(1) / root, 2.0, 1e-6);
}

TEST(Morph, PhasesStayRightWhenTheTempoChanges) {
  Rig r;
  r.makePair();
  r.slider(1.0f);
  r.play(2);
  r.tempo.info.bpm = 90.0;
  r.play(2);
  expectEngineMatchesTree(r);
}

TEST(Morph, LateHostEchoIsNotAnEdit) {
  Rig r;
  r.makePair();
  auto* freq =
      r.p.getAPVTS().getParameter(PluginProcessor::nodeParamId(1, "freq"));
  r.slider(0.5f);
  freq->setValueNotifyingHost(freq->convertTo0to1(2.1f));
  r.slider(0.0f);
  EXPECT_DOUBLE_EQ(r.c.getNodeFrequencyMultiple(r.n1), 2.0);
  r.slider(1.0f);
  EXPECT_DOUBLE_EQ(r.c.getNodeFrequencyMultiple(r.n1), 3.0);
  // Once it rests, the parameter shows the new value and can be automated.
  for (int i = 0; i < 20; ++i)
    r.p.serviceMessageThread();
  EXPECT_NEAR(freq->convertFrom0to1(freq->getValue()), 3.0, 1e-3);
  freq->setValueNotifyingHost(freq->convertTo0to1(5.0f));
  EXPECT_NEAR(r.c.getNodeFrequencyMultiple(r.n1), 5.0, 1e-3);
}

TEST(Morph, PresetHoldsThePairAndThePosition) {
  Rig r;
  r.makePair();
  r.slider(0.25f);
  const auto state = throughFile(r.p);
  EXPECT_TRUE(state.getChildWithName("StateA").isValid());
  EXPECT_TRUE(state.getChildWithName("StateB").isValid());

  Rig q;
  q.n1 = r.n1;
  q.n2 = r.n2;
  q.p.restoreStateTree(state);
  EXPECT_NEAR(q.c.getMorphPosition(), 0.25, 1e-6);
  EXPECT_NEAR(q.c.getNodeFrequencyMultiple(q.n1), 2.25, 1e-6);
  q.play(2);
  expectEngineMatchesTree(q);
  q.slider(1.0f);
  EXPECT_DOUBLE_EQ(q.c.getNodeFrequencyMultiple(q.n1), 3.0);
  q.slider(0.0f);
  EXPECT_DOUBLE_EQ(q.c.getNodeFrequencyMultiple(q.n1), 2.0);
  EXPECT_DOUBLE_EQ(q.c.getConnectionWeight(q.n2, q.n1), [&] {
    r.slider(0.0f);
    return r.c.getConnectionWeight(r.n2, r.n1);
  }());
}

TEST(Morph, PresetWithOneEndHasBothTheSame) {
  for (const char* missing : {"StateA", "StateB"}) {
    Rig r;
    r.makePair();
    auto state = throughFile(r.p);
    state.removeChild(state.getChildWithName(missing), nullptr);
    const double expected = juce::String(missing) == "StateA" ? 3.0 : 2.0;
    Rig q;
    q.p.restoreStateTree(state);
    EXPECT_DOUBLE_EQ(q.c.getNodeFrequencyMultiple(r.n1), expected);
    q.slider(1.0f);
    EXPECT_DOUBLE_EQ(q.c.getNodeFrequencyMultiple(r.n1), expected);
  }
}

TEST(Morph, OldPresetLoadsAtAWithBothTheSame) {
  Rig r;
  r.network();
  auto state = throughFile(r.p);
  state.removeChild(state.getChildWithName("StateA"), nullptr);
  auto parameters = state.getChildWithName("Parameters");
  parameters.removeChild(parameters.getChildWithProperty("id", "abMorph"),
                         nullptr);
  Rig q;
  q.makePair();
  q.slider(0.7f);
  q.play(2);
  q.p.restoreStateTree(state);
  EXPECT_DOUBLE_EQ(q.c.getMorphPosition(), 0.0);
  EXPECT_FLOAT_EQ(q.p.getAPVTS().getRawParameterValue("abMorph")->load(), 0.0f);
  EXPECT_FALSE(q.c.hasMorphEnd(1));
  q.play(2);
  q.slider(1.0f);
  q.play(2);
  EXPECT_DOUBLE_EQ(q.c.getNodeFrequencyMultiple(r.n1), 2.0);
  expectEngineMatchesTree(q);
}

TEST(Morph, CopyMakesTheEndsTheSame) {
  Rig r;
  r.makePair();
  r.slider(1.0f);
  r.play(2);
  r.c.copyMorphEnd(0, 1);
  r.play(2);
  EXPECT_DOUBLE_EQ(r.c.getNodeFrequencyMultiple(r.n1), 2.0);
  EXPECT_FALSE(r.c.hasMorphEnd(1));
  expectEngineMatchesTree(r);
}

TEST(Morph, ClearStartsAgain) {
  Rig r;
  r.makePair();
  r.slider(0.5f);
  r.play(2);
  r.c.clear();
  r.play(2);
  EXPECT_EQ(r.c.getNodeCount(), 1);
  EXPECT_FALSE(r.c.hasMorphEnd(0));
  EXPECT_FALSE(r.c.hasMorphEnd(1));
}
