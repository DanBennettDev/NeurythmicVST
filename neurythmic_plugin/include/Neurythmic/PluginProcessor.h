#pragma once

#include <atomic>

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_events/juce_events.h>
#include "MatsuokaEngine.h"
#include "MidiOutput.h"
#include "NetworkController.h"
#include "TempoSource.h"

namespace neurythmic {

class PluginProcessor : public juce::AudioProcessor,
                        private juce::Timer,
                        private juce::AudioProcessorValueTreeState::Listener {
public:
  PluginProcessor();
  ~PluginProcessor() override;

  void prepareToPlay(double sampleRate, int samplesPerBlock) override;
  void releaseResources() override;

  bool isBusesLayoutSupported(const BusesLayout& layouts) const override;

  void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
  void processBlock(juce::AudioBuffer<double>& buffer,
                    juce::MidiBuffer& midiMessages) override;

  juce::AudioProcessorEditor* createEditor() override;
  bool hasEditor() const override;

  const juce::String getName() const override;

  bool acceptsMidi() const override;
  bool producesMidi() const override;
  bool isMidiEffect() const override;
  double getTailLengthSeconds() const override;

  int getNumPrograms() override;
  int getCurrentProgram() override;
  void setCurrentProgram(int index) override;
  const juce::String getProgramName(int index) override;
  void changeProgramName(int index, const juce::String& newName) override;

  void getStateInformation(juce::MemoryBlock& destData) override;
  void setStateInformation(const void* data, int sizeInBytes) override;

  // Full plugin state as a ValueTree (network + APVTS). Used by both the host
  // state callbacks and the .nprs preset manager.
  juce::ValueTree createStateTree();
  void restoreStateTree(const juce::ValueTree& state);

  // Phase 2 API
  juce::AudioProcessorValueTreeState& getAPVTS() { return _apvts; }
  void setTempoSource(TempoSource* source);  // test seam
  bool isPlaying() const;                    // last known transport state

  // Phase 7 API
  // Builds the APVTS parameter id for a node field, e.g. ("volume", 0) ->
  // "node_00_volume". Zero-padded so the DAW list sorts naturally.
  static juce::String nodeParamId(int nodeId, const char* field);
  // Applies the host time signature to every "follow host" node. Message
  // thread (processor timer); safe to call headlessly.
  void applyHostGrid();

  // Message-thread servicing: host-grid application + visual event draining.
  // Called by the 30 Hz processor timer and exposed for headless tests.
  void serviceMessageThread();

  // Brings the network tree to the A/B slider's position (message thread).
  void updateMorphPosition();

  // Phase 9: number of transport resyncs (start/seek with a new ppq).
  int getTransportResyncCount() const;

  // Getters exposed for the editor
  double getNodeFrequency(unsigned id) const;
  double getRootFreq() const;  // effective root freq used by the engine (Hz)
  double getBpm() const;       // effective tempo shown in the mixer (BPM)
  NetworkController& getController() { return _controller; }
  MatsuokaEngine& getEngine() { return _engine; }
  const MatsuokaEngine& getEngine() const { return _engine; }

private:
  JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PluginProcessor)

  static juce::AudioProcessorValueTreeState::ParameterLayout
  createParameterLayout();
  void process(juce::MidiBuffer& midiMessages, int numSamples);
  void timerCallback() override;

  // Phase 7 APVTS automation facade (message thread only).
  void parameterChanged(const juce::String& parameterID,
                        float newValue) override;
  void syncAllNodeParams();
  void syncNodeParams(int nodeId);
  void syncGlobalParams();

  MatsuokaEngine _engine;
  NetworkController _controller;  // MUST be declared after engine
  MidiOutput _midiOutput;
  juce::AudioProcessorValueTreeState _apvts;

  PlayheadTempoSource _defaultTempoSource;
  TempoSource* _tempoSource;
  TempoInfo _lastTempo;
  int _currentSample = 0;
  std::atomic<bool> _midiResetRequested{false};

  // Phase 7 bridge / transport state.
  bool _syncingParams = false;
  // Timer ticks since the A/B slider last changed the network. While it moves,
  // the per-node parameters are not written to the host: the host would send
  // them back late, and they would arrive as edits.
  static constexpr int kMorphSettleTicks = 10;
  std::atomic<int> _morphStillTicks{kMorphSettleTicks};
  bool _wasPlaying = false;
  bool _hasLastPpq = false;
  double _lastPpq = 0.0;
  double _lastBlockLength = 0.0;  // quarter notes
  std::atomic<int> _hostTimeSigNumerator{4};
  std::atomic<int> _hostTimeSigDenominator{4};

  // Phase 9 transport resync (B3a).
  bool _hasPpqAtStop = false;
  double _ppqAtStop = 0.0;
  std::atomic<int> _transportResyncCount{0};
  float _lastQuantiserDelayBpm = -1.0f;

  // In a host, the network runs a quarter of a bar ahead of the playhead. The
  // quantiser can then move a note to an earlier line, and still nothing sounds
  // late. All positions are in bars.
  struct HostClock {
    double samplesPerBar = 0.0;
    double lead = 0.0;      // samples the network is ahead
    double network = 0.0;   // where the network is
    double nextSync = 0.0;  // the bar line that restarts the root next
    // The network goes back to the loop start before the playhead does.
    bool canWrap = false;
    bool wrapped = false;
    double loopStart = 0.0;
    double loopEnd = 0.0;
  };
  HostClock _clock;
  bool _primed = false;  // the network waits, ready, for a start at _primedPpq
  double _primedPpq = 0.0;
  double _primedSamplesPerBar = 0.0;
  bool _networkReplaced = false;  // a preset was loaded

  void restartNetworkAt(double bars, bool looped);
  void placeClock(double bars);
  void beforeNetworkStep();
  void runAhead(int maxSteps);
  void applyNetworkSettings(double rootFrequency);
  void prime(double bars, int numSamples);

  // Phase 10: root bar model, tempo-relative child frequencies, hard bar sync.
  float _lastAppliedRootFreq = -1.0f;
  double _lastCalibratedSampleRate = 44100.0;
  int _lastTimeSigNumerator = 0;
  int _lastTimeSigDenominator = 0;
  bool _rootZeroStateCaptured = false;

  // Lock-free display values for the UI (written on the audio thread).
  std::atomic<double> _displayBpm{120.0};
  std::atomic<double> _displayRootFreq{2.0};
};

}  // namespace neurythmic
