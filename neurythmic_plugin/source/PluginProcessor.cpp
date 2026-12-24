#include "../include/Neurythmic/PluginProcessor.h"
#include "../include/Neurythmic/PluginEditor.h"
#include "../include/Neurythmic/ConfigManager.h"
#include "../include/Neurythmic/NetworkState.h"

#include <cmath>
#include <limits>

namespace neurythmic {

// How far the network runs ahead of the host, in bars. It must cover half the
// largest division of the grid (a sixth of a bar) and the root's rise to its
// peak (about a twentieth).
static constexpr double kLeadBars = 0.25;
// Steps the network may take per sample to get that far ahead while playing.
static constexpr int kCatchUpSpeed = 4;
// Keeps grid positions positive during a count-in.
static constexpr double kGridOffsetBars = 16.0;

// Constructor
PluginProcessor::PluginProcessor()
    : AudioProcessor(
          BusesProperties().withOutput("Output",
                                       juce::AudioChannelSet::stereo(),
                                       true)),
      _engine(44100,
              true,
              false,
              true),  // eventOnRise, fireOnPeak -> amplitude
      _controller(_engine, ConfigManager::get()),
      _midiOutput(ConfigManager::get().midiTriggerNote,
                  ConfigManager::get().midiDrumChannel),
      _apvts(*this, nullptr, "Parameters", createParameterLayout()),
      _defaultTempoSource(),
      _tempoSource(&_defaultTempoSource) {
  auto& cfg = ConfigManager::get();
  _engine.setParam_t2Overt1(cfg.t1Overt2);
  _engine.setParam_c(cfg.c);
  _engine.setParam_b(cfg.b);
  _engine.setParam_g(cfg.g);
  _engine.setFreqCompensation(cfg.freqCompensation);
  _engine.setConnectionWeightScaling(cfg.connectionWeightScalingOn);
  _engine.setUnityConnectionWeight(cfg.connectionWeightScalingUnity);
  _engine.loadConnectionWeightCurve(cfg.getWeightScalingCurveX(),
                                    cfg.getWeightScalingCurveY());
  _engine.doQueuedActions();
  _engine.calibrate();

  _engine.setEventCallback([this](int nodeId, float amplitude) {
    _midiOutput.fire(nodeId, amplitude, _currentSample);
  });

  // Phase 7: mirror per-node parameter changes into the APVTS automation
  // facade, and listen for host automation to push back into the controller.
  _controller.setOnNetworkChanged([this] { syncAllNodeParams(); });
  _apvts.addParameterListener("rootFreq", this);
  _apvts.addParameterListener("fireOnPeak", this);
  for (int id = 0; id < NetworkState::kMaxNodes; ++id) {
    if (id != NetworkState::kRootNodeId)
      _apvts.addParameterListener(nodeParamId(id, "freq"), this);
    _apvts.addParameterListener(nodeParamId(id, "volume"), this);
    _apvts.addParameterListener(nodeParamId(id, "pitch"), this);
    _apvts.addParameterListener(nodeParamId(id, "mute"), this);
    _apvts.addParameterListener(nodeParamId(id, "quantAmount"), this);
  }
  _controller.setRootFrequency(_apvts.getRawParameterValue("rootFreq")->load());
  _engine.setFireOnPeak(_apvts.getRawParameterValue("fireOnPeak")->load() >
                        0.5f);
  syncAllNodeParams();

  // Host-grid mapping and visual-event draining are owned by the processor
  // (not the editor) so they keep working with the plugin window closed.
  startTimerHz(30);
}

PluginProcessor::~PluginProcessor() {
  stopTimer();
}

// PUBLIC
const juce::String PluginProcessor::getName() const {
  return NEURYTHMIC_PLUGIN_NAME;
}
bool PluginProcessor::acceptsMidi() const {
  return true;
}
bool PluginProcessor::producesMidi() const {
  return true;
}
bool PluginProcessor::isMidiEffect() const {
  return false;
}
double PluginProcessor::getTailLengthSeconds() const {
  return 0.0;
}

int PluginProcessor::getNumPrograms() {
  return 1;
}
int PluginProcessor::getCurrentProgram() {
  return 0;
}
void PluginProcessor::setCurrentProgram(int) {}
const juce::String PluginProcessor::getProgramName(int) {
  return {};
}
void PluginProcessor::changeProgramName(int, const juce::String&) {}

void PluginProcessor::prepareToPlay(double sampleRate, int samplesPerBlock) {
  const EngineLock::ScopedEdit engineLock(_controller.getEngineLock());
  _engine.setSampleRate(static_cast<unsigned>(sampleRate));
  _engine.doQueuedActions();

  // Frequency compensation is sample-rate dependent. The constructor
  // calibrates at 44.1 kHz; recalibrate whenever the host chooses another rate
  // (48/96 kHz are common). Calibration runs on the non-realtime prepare path.
  if (std::abs(sampleRate - _lastCalibratedSampleRate) > 0.5) {
    _engine.setFreqCompensation(ConfigManager::get().freqCompensation);
    _engine.doQueuedActions();
    _engine.calibrate();
    _lastCalibratedSampleRate = sampleRate;
  }

  // Capture the root zero-crossing state once; the hard bar sync reuses it.
  _engine.captureRootZeroState();
  _engine.doQueuedActions();
  _rootZeroStateCaptured = true;
  _lastAppliedRootFreq = -1.0f;
  _lastQuantiserDelayBpm = -1.0f;
  juce::ignoreUnused(samplesPerBlock);
}

void PluginProcessor::releaseResources() {}

bool PluginProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const {
  if (layouts.getNumChannels(true, 0) > 0)  // reject input buses
    return false;

  if (layouts.getMainOutputChannelSet() != juce::AudioChannelSet::mono() &&
      layouts.getMainOutputChannelSet() != juce::AudioChannelSet::stereo())
    return false;

  return true;
}

juce::AudioProcessorValueTreeState::ParameterLayout
PluginProcessor::createParameterLayout() {
  auto& cfg = ConfigManager::get();
  juce::AudioProcessorValueTreeState::ParameterLayout layout;
  layout.add(std::make_unique<juce::AudioParameterFloat>(
      "rootFreq", "Root Frequency", juce::NormalisableRange<float>(0.1f, 20.0f),
      2.0f));
  layout.add(std::make_unique<juce::AudioParameterFloat>(
      "masterVolume", "Master Volume", 0.0f, 1.0f, 0.8f));
  layout.add(std::make_unique<juce::AudioParameterFloat>(
      "masterQuantAmount", "Quantise Amount", 0.0f, 1.0f, 1.0f));
  layout.add(std::make_unique<juce::AudioParameterBool>("fireOnPeak",
                                                        "Fire on Peak", true));
  layout.add(std::make_unique<juce::AudioParameterBool>(
      "velocityMode", "Velocity Mode (Amplitude)", true));
  layout.add(std::make_unique<juce::AudioParameterChoice>(
      "routingMode", "Routing Mode",
      juce::StringArray{"Drum Machine", "Per-channel"}, 0));

  // Phase 7: fixed 16-slot pool of per-node automation parameters. JUCE cannot
  // remove parameters, so a stable pool is the only automation-safe option;
  // slots for non-existent nodes stay inert but present.
  for (int id = 0; id < NetworkState::kMaxNodes; ++id) {
    const juce::String label = "Node " + juce::String(id) + " ";
    if (id != NetworkState::kRootNodeId)  // root freq is the global rootFreq
      layout.add(std::make_unique<juce::AudioParameterFloat>(
          nodeParamId(id, "freq"), label + "Freq",
          juce::NormalisableRange<float>(0.25f, 16.0f),
          cfg.newNodeFreqMultiple));
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        nodeParamId(id, "volume"), label + "Volume",
        juce::NormalisableRange<float>(0.0f, 1.5f), cfg.newNodeVolumeInit));
    layout.add(std::make_unique<juce::AudioParameterInt>(
        nodeParamId(id, "pitch"), label + "Pitch", 0, 127,
        cfg.midiTriggerNote + id));
    layout.add(std::make_unique<juce::AudioParameterBool>(
        nodeParamId(id, "mute"), label + "Mute", false));
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        nodeParamId(id, "quantAmount"), label + "Quantise", 0.0f, 1.0f, 1.0f));
  }
  // Last, so that the order of the older parameters does not change.
  layout.add(std::make_unique<juce::AudioParameterFloat>("abMorph", "A/B", 0.0f,
                                                         1.0f, 0.0f));
  return layout;
}

juce::String PluginProcessor::nodeParamId(int nodeId, const char* field) {
  return "node_" + juce::String(nodeId).paddedLeft('0', 2) + "_" + field;
}

void PluginProcessor::processBlock(juce::AudioBuffer<float>& buffer,
                                   juce::MidiBuffer& midiMessages) {
  juce::ScopedNoDenormals noDenormals;

  process(midiMessages, buffer.getNumSamples());

  auto totalNumInputChannels = getTotalNumInputChannels();
  auto totalNumOutputChannels = getTotalNumOutputChannels();
  for (auto i = totalNumInputChannels; i < totalNumOutputChannels; ++i)
    buffer.clear(i, 0, buffer.getNumSamples());
}

void PluginProcessor::processBlock(juce::AudioBuffer<double>& buffer,
                                   juce::MidiBuffer& midiMessages) {
  juce::ScopedNoDenormals noDenormals;

  process(midiMessages, buffer.getNumSamples());

  auto totalNumInputChannels = getTotalNumInputChannels();
  auto totalNumOutputChannels = getTotalNumOutputChannels();
  for (auto i = totalNumInputChannels; i < totalNumOutputChannels; ++i)
    buffer.clear(i, 0, buffer.getNumSamples());
}

void PluginProcessor::process(juce::MidiBuffer& midiMessages, int numSamples) {
  const EngineLock::ScopedBlock engineLock(_controller.getEngineLock());
  _defaultTempoSource.setPlayhead(getPlayHead());
  _lastTempo = _tempoSource->read();

  _hostTimeSigNumerator.store(_lastTempo.timeSigNumerator);
  _hostTimeSigDenominator.store(_lastTempo.timeSigDenominator);

  if (_midiResetRequested.exchange(false))
    _midiOutput.allNotesOff(0);

  // Transport alignment (Phase 9, B3a): a stop->start only resumes if the
  // playhead did not move while stopped. Any position change — and any seek
  // while rolling — re-seeds the nodes and quantiser from ppq so the output is
  // deterministic and stays aligned with the host grid.
  const double beatsPerBar = beatsPerBarForSignature(
      _lastTempo.timeSigNumerator, _lastTempo.timeSigDenominator);
  const double ppq = _lastTempo.ppqPosition;
  const double hostBars = ppq / beatsPerBar;
  bool resync = false;
  bool looped = false;

  if (_lastTempo.hasPpq) {
    const double reportedSampleRate = getSampleRate();
    const double sampleRate =
        reportedSampleRate > 0.0 ? reportedSampleRate
                                 : static_cast<double>(_engine.getSampleRate());
    const double expectedDelta =
        sampleRate > 0.0
            ? ((static_cast<double>(numSamples) * _lastTempo.bpm / 60.0) /
               sampleRate)
            : 0.0;

    if (_lastTempo.isPlaying) {
      if (_wasPlaying && _hasLastPpq) {
        if (isPositionJump(_lastPpq, ppq, expectedDelta)) {
          resync = true;
          // A host may split a block at the loop point: allow for the longer
          // one.
          looped = isLoopJump(_lastTempo, _lastPpq,
                              std::max(expectedDelta, _lastBlockLength));
        }
      } else if (!_wasPlaying) {
        // First start, or resume after a stop. A pure pause (same ppq, within
        // one block of normal advance) continues; a reset/seek while stopped
        // must re-align.
        const double restingPpq = _primed ? _primedPpq : _ppqAtStop;
        if ((!_primed && !_hasPpqAtStop) || _networkReplaced ||
            std::abs(ppq - restingPpq) > expectedDelta + 1e-3)
          resync = true;
        _primed = false;
      }
      _networkReplaced = false;
      // The network went back for a loop that the host did not take.
      if (_clock.wrapped && !resync &&
          hostBars * beatsPerBar >
              _clock.loopEnd * beatsPerBar + expectedDelta + 1e-3)
        resync = true;
    } else if (_wasPlaying) {
      // Record the position at the moment of stopping. If the host keeps
      // advancing ppq while stopped, the start comparison re-aligns too. Use
      // the last position that played: a host may rewind in the block that
      // stops.
      _ppqAtStop = _hasLastPpq ? _lastPpq : ppq;
      _hasPpqAtStop = true;
    }

    _lastPpq = ppq;
    _lastBlockLength = expectedDelta;
    _hasLastPpq = true;
  }
  _wasPlaying = _lastTempo.isPlaying;

  const double reportedRate = getSampleRate();
  const double rate = reportedRate > 0.0
                          ? reportedRate
                          : static_cast<double>(_engine.getSampleRate());
  _clock.samplesPerBar =
      _lastTempo.bpm > 0.0 ? beatsPerBar * 60.0 / _lastTempo.bpm * rate : 0.0;

  if (resync) {
    if (looped && _clock.wrapped) {
      // The network is already in the next pass.
      _engine.loopQuantiserToBars(hostBars + kGridOffsetBars);
      _engine.doQueuedActions();
      _clock.wrapped = false;
    } else {
      restartNetworkAt(hostBars, looped);
    }
    _midiOutput.allNotesOff(0);
    _transportResyncCount.fetch_add(1);
  }

  const bool run = !_lastTempo.hasHost || _lastTempo.isPlaying;

  // Effective tempo/root for the UI, published lock-free to the message thread.
  const float rootFreqParam = _apvts.getRawParameterValue("rootFreq")->load();
  const double effectiveBpm =
      _lastTempo.hasHost ? _lastTempo.bpm : rootFreqParam * 60.0;
  const double effectiveRoot = _lastTempo.isPlaying
                                   ? _lastTempo.bpm / (60.0 * beatsPerBar)
                                   : rootFreqParam;
  _displayBpm.store(effectiveBpm);
  _displayRootFreq.store(effectiveRoot);

  // A meter change while playing changes the bar length: re-seed the grid at
  // the new bar phase (grid only, no node reset).
  const bool meterChanged =
      _lastTimeSigNumerator != 0 &&
      (_lastTimeSigNumerator != _lastTempo.timeSigNumerator ||
       _lastTimeSigDenominator != _lastTempo.timeSigDenominator);
  _lastTimeSigNumerator = _lastTempo.timeSigNumerator;
  _lastTimeSigDenominator = _lastTempo.timeSigDenominator;
  if (meterChanged && run && _lastTempo.hasPpq) {
    // Notes that wait keep their remaining delay.
    _engine.loopQuantiserToBars(hostBars + kGridOffsetBars);
    _engine.doQueuedActions();
    _clock.wrapped = false;
    placeClock(hostBars);
    _clock.nextSync = std::ceil(_clock.network - 1e-6);
  }

  // Mirror the message-thread mixer snapshot into the audio-thread MidiOutput.
  const auto& snapshot = _controller.getMixerSnapshot();
  for (int id = 0; id < NetworkState::kMaxNodes; ++id) {
    _midiOutput.setNodeNote(id, snapshot.note(id));
    _midiOutput.setNodeGain(id, snapshot.gain(id));
    _midiOutput.setNodeEnabled(id, snapshot.enabled(id));
  }

  _midiOutput.setMasterVolume(
      _apvts.getRawParameterValue("masterVolume")->load());
  _midiOutput.setVelocityMode(
      _apvts.getRawParameterValue("velocityMode")->load() > 0.5f
          ? VelocityMode::Amplitude
          : VelocityMode::Constant);
  _midiOutput.setRoutingMode(
      _apvts.getRawParameterValue("routingMode")->load() > 0.5f
          ? RoutingMode::PerChannel
          : RoutingMode::DrumMachine);

  const bool hostSynced =
      run && _lastTempo.hasPpq && _clock.samplesPerBar > 0.0;

  if (run) {
    applyNetworkSettings(effectiveRoot);

    const float delayBpm = static_cast<float>(effectiveRoot * 60.0);
    if (std::abs(delayBpm - _lastQuantiserDelayBpm) > 1e-4f) {
      _engine.setQuantiserNoteDelayTempo(delayBpm);
      _lastQuantiserDelayBpm = delayBpm;
    }

    if (hostSynced && !_rootZeroStateCaptured) {
      _engine.captureRootZeroState();
      _rootZeroStateCaptured = true;
    }

    _engine.setSuppressNaturalRootEvents(hostSynced);
    _engine.doQueuedActions();

    if (hostSynced) {
      // The host's position is exact; adding up tempo changes is not.
      _engine.seekQuantiserToBars(hostBars + kGridOffsetBars);
      _engine.doQueuedActions();

      const double loopStart = _lastTempo.ppqLoopStart / beatsPerBar;
      const double loopEnd = _lastTempo.ppqLoopEnd / beatsPerBar;
      if (!_clock.wrapped) {
        _clock.canWrap = _lastTempo.isLooping && _lastTempo.hasLoopPoints &&
                         loopEnd - loopStart > 1.5 * kLeadBars &&
                         hostBars >= loopStart - 1e-6 && hostBars < loopEnd;
        _clock.loopStart = loopStart;
        _clock.loopEnd = loopEnd;
      }
      placeClock(hostBars);
      _engine.setLead(_clock.lead);
      if (isNonRealtime())
        runAhead(std::numeric_limits<int>::max());
    } else {
      _engine.clearLead();
    }

    for (int sample = 0; sample < numSamples; ++sample) {
      _currentSample = sample;
      if (hostSynced) {
        runAhead(kCatchUpSpeed - 1);
        beforeNetworkStep();
        _clock.network += 1.0 / _clock.samplesPerBar;
      }
      _engine.step();
    }
    _midiOutput.flush(midiMessages);
  } else {
    _midiOutput.allNotesOff(0);
    _midiOutput.flush(midiMessages);
    if (_lastTempo.hasPpq && _clock.samplesPerBar > 0.0)
      prime(hostBars, numSamples);
  }
}

// Sends the settings that automation can change to the engine.
void PluginProcessor::applyNetworkSettings(double rootFrequency) {
  const bool rootChanged =
      std::abs(rootFrequency - _lastAppliedRootFreq) > 1e-6;
  if (rootChanged) {
    // C: the root is the bar. Inherit scales every child, preserving the
    // canonical multiples stored in the tree.
    _engine.setNodeFrequency(0, rootFrequency, true);
    _lastAppliedRootFreq = static_cast<float>(rootFrequency);
  }

  // The A/B slider is applied here, not on the message thread, so that its
  // automation also works when the host renders offline.
  _engine.doQueuedActions();
  _controller.applyMorphToEngine(_apvts.getRawParameterValue("abMorph")->load(),
                                 rootChanged);
  _engine.setQuantiseAmount(
      _apvts.getRawParameterValue("masterQuantAmount")->load());
  _engine.doQueuedActions();
}

// Starts the network afresh for a playhead at `bars`.
void PluginProcessor::restartNetworkAt(double bars, bool looped) {
  _engine.reset();
  if (looped) {
    // Notes from before the loop point that were moved past it belong at the
    // start of the next pass. The network is ahead: what it found after the
    // loop point will not be reached.
    _engine.dropNotesAhead();
    _engine.loopQuantiserToBars(bars + kGridOffsetBars);
  } else {
    _engine.clearQuantiserEvents();
    _engine.seekQuantiserToBars(bars + kGridOffsetBars);
  }
  _engine.doQueuedActions();
  _clock.lead = 0.0;
  _clock.wrapped = false;
  placeClock(bars);
  _clock.nextSync = std::ceil(bars - 1e-6);
}

void PluginProcessor::placeClock(double bars) {
  _clock.network = bars + _clock.lead / _clock.samplesPerBar -
                   (_clock.wrapped ? _clock.loopEnd - _clock.loopStart : 0.0);
}

void PluginProcessor::beforeNetworkStep() {
  const double halfSample = 0.5 / _clock.samplesPerBar;
  if (_clock.canWrap && !_clock.wrapped &&
      _clock.network >= _clock.loopEnd - halfSample) {
    _engine.markNotesCarried();
    _engine.reset();
    _engine.doQueuedActions();
    _clock.wrapped = true;
    _clock.network -= _clock.loopEnd - _clock.loopStart;
    _clock.nextSync = std::ceil(_clock.loopStart - 1e-6);
  }
  if (_clock.network >= _clock.nextSync - halfSample) {
    _engine.syncRootToBarNow();
    _clock.nextSync = std::floor(_clock.network + halfSample) + 1.0;
  }
}

// Moves the network towards its full lead.
void PluginProcessor::runAhead(int maxSteps) {
  const double target = kLeadBars * _clock.samplesPerBar;
  for (int i = 0; i < maxSteps && _clock.lead < target; ++i) {
    beforeNetworkStep();
    _clock.lead += 1.0;
    _clock.network += 1.0 / _clock.samplesPerBar;
    _engine.setLead(_clock.lead);
    _engine.stepAhead();
  }
}

// While the host is stopped, gets the network ready for a start at the
// playhead. A host that does not call the plugin while stopped, or that starts
// somewhere else, gets the lead in the first moments of playback instead.
void PluginProcessor::prime(double bars, int numSamples) {
  const double ppq = _lastTempo.ppqPosition;
  const bool paused = _hasPpqAtStop && !_networkReplaced && !_primed &&
                      std::abs(ppq - _ppqAtStop) <= _lastBlockLength + 1e-3;
  if (paused)
    return;  // carries on where it was

  if (!_primed || _networkReplaced || std::abs(ppq - _primedPpq) > 1e-6 ||
      std::abs(_clock.samplesPerBar - _primedSamplesPerBar) > 1e-6) {
    applyNetworkSettings(static_cast<double>(getSampleRate() > 0.0
                                                 ? getSampleRate()
                                                 : _engine.getSampleRate()) /
                         _clock.samplesPerBar);
    _engine.setSuppressNaturalRootEvents(true);
    _clock.canWrap = false;
    restartNetworkAt(bars, false);
    _transportResyncCount.fetch_add(1);
    _primed = true;
    _networkReplaced = false;
    _primedPpq = ppq;
    _primedSamplesPerBar = _clock.samplesPerBar;
  }
  _engine.setLead(_clock.lead);
  runAhead(kCatchUpSpeed * numSamples);
}

juce::ValueTree PluginProcessor::createStateTree() {
  // Save both halves of the canonical state: the network tree (root + nodes)
  // and the APVTS (master controls, root parameter, trigger mode). Older
  // presets were a single <Network> tree; restoreStateTree still accepts that
  // shape.
  juce::ValueTree state("NeurythmicState");
  state.setProperty("formatVersion", 1, nullptr);
  state.addChild(_controller.getTree().createCopy(), -1, nullptr);
  state.addChild(_apvts.copyState(), -1, nullptr);
  // One preset holds one A/B pair. <Network> is what plays now; older versions
  // read only that.
  _controller.appendMorphState(state);
  return state;
}

void PluginProcessor::restoreStateTree(const juce::ValueTree& state) {
  if (!state.isValid())
    return;

  juce::ValueTree network;
  juce::ValueTree parameters;
  if (state.hasType("Network")) {
    network = state;  // legacy single-tree preset
  } else {
    network = state.getChildWithName("Network");
    parameters = state.getChildWithName("Parameters");
  }
  if (!network.isValid())
    return;

  if (parameters.isValid()) {
    _syncingParams = true;
    _apvts.replaceState(parameters);
    _syncingParams = false;
  }

  // A preset from before the A/B slider says nothing about its position.
  if (!parameters.getChildWithProperty("id", "abMorph").isValid())
    if (auto* morph = _apvts.getParameter("abMorph"))
      morph->setValueNotifyingHost(0.0f);

  _controller.rebuild(network);
  _controller.restoreMorphState(state,
                                _apvts.getRawParameterValue("abMorph")->load());
  // The rebuild writes the loaded standalone root into the engine. Force the
  // next process block to re-apply the host-derived root while playing.
  {
    const EngineLock::ScopedEdit engineLock(_controller.getEngineLock());
    _lastAppliedRootFreq = -1.0f;
    _networkReplaced = true;
  }

  // The tree root is canonical. Mirror it into the APVTS root parameter after
  // the tree has been rebuilt, without re-entering parameterChanged.
  _syncingParams = true;
  if (auto* rootParam = _apvts.getParameter("rootFreq")) {
    rootParam->setValueNotifyingHost(rootParam->convertTo0to1(
        static_cast<float>(_controller.getRootFrequency())));
  }
  _syncingParams = false;

  syncGlobalParams();
  syncAllNodeParams();
  _midiResetRequested.store(true);
}

void PluginProcessor::getStateInformation(juce::MemoryBlock& destData) {
  auto xml = createStateTree().createXml();
  if (xml == nullptr)
    return;

  juce::MemoryOutputStream stream(destData, false);
  {
    juce::GZIPCompressorOutputStream gzip(stream, 9);
    xml->writeTo(gzip);
  }
}

void PluginProcessor::setStateInformation(const void* data, int sizeInBytes) {
  juce::MemoryInputStream stream(data, static_cast<size_t>(sizeInBytes), false);
  juce::GZIPDecompressorInputStream gzip(stream);

  const juce::String text = gzip.readEntireStreamAsString();
  auto xml = juce::parseXML(text);
  if (xml == nullptr)
    return;

  restoreStateTree(juce::ValueTree::fromXml(*xml));
}

juce::AudioProcessorEditor* PluginProcessor::createEditor() {
  return new PluginEditor(*this);  // uses the defined PluginEditor
}

bool PluginProcessor::hasEditor() const {
  return true;
}

// Phase 2 API
void PluginProcessor::setTempoSource(TempoSource* source) {
  _tempoSource = source;
}

bool PluginProcessor::isPlaying() const {
  return _lastTempo.isPlaying;
}

// Getters exposed for the editor
double PluginProcessor::getNodeFrequency(unsigned id) const {
  return _controller.getNodeFrequency(static_cast<int>(id));
}

double PluginProcessor::getRootFreq() const {
  return _displayRootFreq.load();
}

double PluginProcessor::getBpm() const {
  return _displayBpm.load();
}

// Phase 7: APVTS <-> controller automation facade (message thread only) -------
void PluginProcessor::parameterChanged(const juce::String& parameterID,
                                       float newValue) {
  if (_syncingParams)
    return;  // our own writeback, not host automation

  if (parameterID == "fireOnPeak") {
    _engine.setFireOnPeak(newValue > 0.5f);
    return;
  }
  if (parameterID == "rootFreq") {
    _controller.setRootFrequency(static_cast<double>(newValue));
    return;
  }

  if (!parameterID.startsWith("node_"))
    return;

  const int id = parameterID.substring(5, 7).getIntValue();
  const juce::String field = parameterID.substring(8);
  if ((field == "freq" || field == "quantAmount") &&
      _morphStillTicks.load() < kMorphSettleTicks &&
      _controller.doesMorphMoveNodeParams(id))
    return;  // the A/B slider is moving this value

  _syncingParams = true;
  if (field == "volume")
    _controller.setNodeVolume(id, newValue);
  else if (field == "pitch")
    _controller.setNodeMidiNote(id, juce::roundToInt(newValue));
  else if (field == "mute")
    _controller.setNodeMuted(id, newValue > 0.5f);
  else if (field == "freq")
    _controller.setNodeFrequencyMultiple(id, static_cast<double>(newValue));
  else if (field == "quantAmount")
    _controller.setNodeQuantiseAmount(id, newValue);
  _syncingParams = false;
}

void PluginProcessor::syncAllNodeParams() {
  if (_syncingParams)
    return;
  _syncingParams = true;
  for (int id = 0; id < NetworkState::kMaxNodes; ++id)
    syncNodeParams(id);
  _syncingParams = false;
}

void PluginProcessor::syncNodeParams(int nodeId) {
  const juce::ValueTree node =
      NetworkState::getNode(_controller.getTree(), nodeId);
  const bool exists = node.isValid();
  auto& cfg = ConfigManager::get();

  auto setValue = [this, nodeId](const char* field, float value) {
    if (auto* p = _apvts.getParameter(nodeParamId(nodeId, field)))
      p->setValueNotifyingHost(p->convertTo0to1(value));
  };

  if (nodeId != NetworkState::kRootNodeId)
    setValue("freq", exists ? static_cast<float>(
                                  _controller.getNodeFrequencyMultiple(nodeId))
                            : cfg.newNodeFreqMultiple);
  setValue("volume", exists ? _controller.getNodeVolume(nodeId) : 0.0f);
  setValue("pitch",
           static_cast<float>(exists ? _controller.getNodeMidiNote(nodeId)
                                     : cfg.midiTriggerNote + nodeId));
  setValue("mute", exists && _controller.getNodeMuted(nodeId) ? 1.0f : 0.0f);
  setValue("quantAmount",
           exists ? _controller.getNodeQuantiseAmount(nodeId) : 1.0f);
}

void PluginProcessor::applyHostGrid() {
  _controller.applyHostGrid(mapTimeSignatureToGrid(
      _hostTimeSigNumerator.load(), _hostTimeSigDenominator.load()));
}

void PluginProcessor::serviceMessageThread() {
  // Cheap (one compare per existing node) and also picks up nodes created
  // since the last tick. Draining visual events here, rather than in the
  // editor, keeps the backlog bounded when the window is closed and makes
  // standalone (non-host-transport) visuals work.
  applyHostGrid();
  if (_morphStillTicks.load() < kMorphSettleTicks &&
      _morphStillTicks.fetch_add(1) + 1 == kMorphSettleTicks)
    syncAllNodeParams();
  updateMorphPosition();
  _controller.updateFromEngine();
}

void PluginProcessor::updateMorphPosition() {
  if (_controller.setMorphPosition(
          _apvts.getRawParameterValue("abMorph")->load()))
    _morphStillTicks.store(0);
}

void PluginProcessor::syncGlobalParams() {
  _engine.setFireOnPeak(_apvts.getRawParameterValue("fireOnPeak")->load() >
                        0.5f);
}

void PluginProcessor::timerCallback() {
  serviceMessageThread();
}

int PluginProcessor::getTransportResyncCount() const {
  return _transportResyncCount.load();
}

}  // namespace neurythmic

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() {
  return new neurythmic::PluginProcessor();
}
