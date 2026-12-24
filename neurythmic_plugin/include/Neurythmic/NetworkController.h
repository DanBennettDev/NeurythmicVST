#pragma once

#include <array>
#include <atomic>
#include <functional>
#include <map>
#include <set>
#include <utility>
#include <vector>

#include <juce_core/juce_core.h>

#include "ConfigManager.h"
#include "EngineLock.h"
#include "FlashEnvelope.h"
#include "MatsuokaEngine.h"
#include "MixerSnapshot.h"
#include "NetworkMorph.h"
#include "NetworkState.h"

/*
 * The controller's role (recap)
engine (audio thread, queued actions)
      ^
      │
      NetworkController
      bridges them ──────────── > ValueTree (message thread, source of truth)

Rule for every mutator: ValueTree first, engine second, then doQueuedActions().
*/

namespace neurythmic {

class NetworkController {
public:
  enum class FocusType : char {
    RootNode,
    ChildNode,
    ParentChildEdge,
    InputEdge,
    Menu,
    None
  };
  enum class ActionState : char {
    AddChild,
    AddInput,
    SetConnection,
    DeleteNode,
    None
  };

  struct Focus {
    FocusType type = FocusType::None;
    int nodeId = -1;
    int connectionFromId = -1;
    int connectionToId = -1;
    juce::Point<float> cursorPos;
    ActionState action = ActionState::None;
  };

  NetworkController(MatsuokaEngine& engine,
                    ConfigManager& config,
                    double frameRate = 30.0);

  juce::ValueTree& getTree() { return _network; }
  const juce::ValueTree& getTree() const { return _network; }

  // Node lifecycle
  int createChild(int parentId);
  void deleteNode(int nodeId);
  void clear();

  // Connection lifecycle
  void addConnection(int from, int to);
  void removeConnection(int from, int to);
  void setConnectionScaleFactor(int from, int to, double scale);
  void updateConnectionPhase(int from, int to, double phase);
  double calcWeight(int from, int to, double scale) const;
  bool getIsConnected(int from, int to) const;
  // Shift+click: remove if already connected (and not the parent edge),
  // otherwise add with the default input-edge scale factor.
  void toggleConnection(int from, int to);

  // Canonical standalone root frequency (Hz). Host mode derives its own
  // effective bar rate and publishes it through PluginProcessor::getRootFreq().
  void setRootFrequency(double freq);
  double getRootFrequency() const;

  // Node parameter control (Phase 5 menus; ValueTree first, engine second)
  void setNodeFrequency(int nodeId, double freq, bool inherit);
  // Canonical tempo-independent form: a child's multiple of the root frequency.
  void setNodeFrequencyMultiple(int nodeId, double multiple);
  void setNodeSelfNoise(int nodeId, double amount);
  double getNodeSelfNoise(int nodeId) const;
  void setNodePhaseOffset(int nodeId, double phase);
  double getNodePhaseOffset(int nodeId) const;
  void setNodeSynchMode(int nodeId, MatsuNode::synchMode mode);
  MatsuNode::synchMode getNodeSynchMode(int nodeId) const;
  void setNodeQuantiseGrid(int nodeId, MatsuokaEngine::gridType grid);
  MatsuokaEngine::gridType getNodeQuantiseGrid(int nodeId) const;
  void setNodeQuantiseMultiple(int nodeId, float mult);
  float getNodeQuantiseMultiple(int nodeId) const;
  void setNodeQuantiseOffset(int nodeId, float off);
  float getNodeQuantiseOffset(int nodeId) const;
  void setNodeQuantiseAmount(int nodeId, float amount);
  float getNodeQuantiseAmount(int nodeId) const;

  // Phase 7: a node's grid can follow the host time signature. New nodes have no
  // grid; choosing an explicit grid (setNodeQuantiseGrid) also opts out.
  bool getNodeQuantiseGridFollowHost(int nodeId) const;
  void setNodeQuantiseGridFollowHost(int nodeId, bool follow);
  // Applies a host-derived grid to every "follow host" node (message thread).
  void applyHostGrid(MatsuokaEngine::gridType grid);

  // Per-node mixer / MIDI state (Phase 6). volume scales velocity; midiNote
  // overrides the routing-derived note; muted gates output. Solo is
  // UI-transient (never serialized) and recombines into `enabled`.
  void setNodeVolume(int nodeId, float volume);
  float getNodeVolume(int nodeId) const;
  void setNodeMidiNote(int nodeId, int note);
  int getNodeMidiNote(int nodeId) const;
  void setNodeMuted(int nodeId, bool muted);
  bool getNodeMuted(int nodeId) const;
  void setNodeSoloed(int nodeId, bool soloed);
  bool getNodeSoloed(int nodeId) const;
  void clearSolo();

  // Lock-free message->audio mirror of the per-node MIDI state.
  MixerSnapshot& getMixerSnapshot() { return _mixerSnapshot; }
  const MixerSnapshot& getMixerSnapshot() const { return _mixerSnapshot; }

  // Phase 7: notified on the message thread after any node parameter change so
  // the processor can mirror values into the APVTS automation facade. No-op
  // unless set, so headless controller tests are unaffected.
  void setOnNetworkChanged(std::function<void()> callback);

  // Connection menu getters
  double getConnectionWeight(int from, int to) const;
  double getConnectionPhase(int from, int to) const;
  double getConnectionScaleFactor(int from, int to) const;

  // Position + hit testing
  void moveNode(int nodeId, juce::Point<float> pos);
  int isNodeAtPoint(juce::Point<float> pos) const;
  bool canIDragHere(juce::Point<float> pos, int nodeId) const;
  // Connection hit test in pixel space (matches the rendered geometry). Returns
  // the (sourceId, targetId) pair, or {-1, -1} when nothing is hit.
  std::pair<int, int> connectionAtPoint(juce::Point<float> pixelPos,
                                        float minDim) const;

  // Selection (UI-transient; never serialized)
  bool isNodeSelected(int nodeId) const;
  void setNodeSelected(int nodeId, bool selected);
  bool toggleNodeSelected(int nodeId);
  void clearNodeSelection();
  void selectConnection(int from, int to);
  bool isConnectionSelected(int from, int to) const;
  bool getSelectedConnection(int& from, int& to) const;
  void clearSelection();

  // Phase 9: deletes the selected connection (unless it is a parent edge) and
  // every selected leaf node. Root/interior nodes are skipped. Clears the
  // selection afterwards and returns the number of objects deleted.
  int deleteSelection();

  // Drag (normalised coordinates)
  void setNodePositionOffsets(juce::Point<float> pos);
  void moveSelectedNodes(juce::Point<float> pos);
  void moveAllNodes(juce::Point<float> pos);
  void endMoveAllNodes();

  // Reset a node to its engine defaults (Alt+click).
  void resetNode(int nodeId);

  // Held for each audio block and for each edit of the engine.
  EngineLock& getEngineLock() { return _engineLock; }

  // Focus
  void setFocus(Focus newFocus);
  const Focus& getFocus() const { return _focus; };
  const Focus& getPrevFocus() const { return _prevFocus; };
  void clearFocus();

  // Per-frame sync
  void updateFromEngine();
  double getNodeIntensity(int nodeId) const;  // flash envelope 0..1

  // Queries
  std::vector<int> getNodeIds() const;
  int getNodeCount() const;
  juce::Point<float> getNodePosition(int nodeId) const;
  double getNodeFrequency(int nodeId) const;  // absolute engine frequency
  double getNodeFrequencyMultiple(int nodeId) const;  // tree value (children)
  int getNodeBarDivision(int nodeId) const;  // engine quantiser bar division
  int getNodeParent(int nodeId) const;       // reads the tree parentId property

  // Connection enumeration for the renderer (source of truth = ValueTree).
  struct ConnectionInfo {
    int sourceId = -1;
    int targetId = -1;
    double weight = 0.0;
    bool isParentEdge = false;
  };
  std::vector<ConnectionInfo> getConnections() const;

  // Replaces the whole network from a ValueTree (preset load):
  // clears the engine, re-adds nodes parent-before-child,
  // restores connections and parameters.
  void rebuild(const juce::ValueTree& newRoot);

  // A/B slider (see NetworkMorph.h). The tree always holds what plays now. An
  // edit is stored in A when the slider is at A and in B when it is at B; in
  // between it shifts both by the same amount. Until both ends have been
  // edited, the one that has not is a copy of the other.
  double getMorphPosition() const { return _morphPosition; }
  // Moves the tree along; returns whether anything changed. The audio thread
  // follows by itself through applyMorphToEngine(). Message thread.
  bool setMorphPosition(double s);
  bool hasMorphEnd(int end) const { return _endSet[end]; }  // 0: A, 1: B
  void copyMorphEnd(int from, int to);
  // Whether the slider moves this node's frequency or quantise amount.
  bool doesMorphMoveNodeParams(int nodeId) const;
  // <StateA> and <StateB> children of a preset: only the ends that are set.
  void appendMorphState(juce::ValueTree state) const;
  // Call after rebuild(). A missing end becomes a copy of the other one.
  void restoreMorphState(const juce::ValueTree& state, double s);

  // Audio thread, just before stepping: gives the engine the values for slider
  // position s if they changed since the last call. `refresh` repeats it for an
  // unchanged position (after a change of tempo). Does nothing while A and B
  // are the same.
  void applyMorphToEngine(double s, bool refresh);

private:
  MatsuokaEngine& _engine;
  ConfigManager& _config;
  EngineLock _engineLock;
  juce::ValueTree _network;
  std::vector<FlashEnvelope> _flashEnvelopes;
  Focus _focus;
  Focus _prevFocus;
  double _frameRate;

  std::set<int> _selectedNodes;
  int _selectedConnectionFrom = -1;
  int _selectedConnectionTo = -1;
  std::vector<juce::Point<float>> _clickOffsets;
  bool _draggingAll = false;

  MixerSnapshot _mixerSnapshot;
  std::set<int> _soloedNodes;
  std::function<void()> _onNetworkChanged;
  double _canonicalRootFreq = 2.0;

  // Last host-derived grid, applied immediately when a node opts in.
  MatsuokaEngine::gridType _lastHostGrid = MatsuokaEngine::gridType::_32nd;
  bool _lastHostGridValid = false;

  // A/B slider state. The lock covers host automation of node parameters, which
  // can arrive on another thread than the slider's own message-thread updates.
  NetworkMorph _morph;
  NetworkSettings _shadow;  // the tree's settings after the last known change
  std::array<bool, 2> _endSet{false, false};
  double _morphPosition = 0.0;
  juce::CriticalSection _morphLock;

  // Copy of _morph for the audio thread.
  juce::SpinLock _planLock;
  NetworkMorph _plan;
  bool _planActive = false;
  unsigned _planVersion = 0;
  // Audio thread only.
  unsigned _appliedVersion = 0;
  double _appliedPosition = -1.0;
  std::array<int, NetworkState::kMaxNodes> _appliedSynch{};

  void resetMorph(bool endASet);
  // Stores what an edit changed in the tree in A and/or B. Call it after a node
  // or connection was added to the engine, but before one is removed from it, so
  // that the audio thread never addresses something that is gone.
  void commitEdit();
  void publishPlan(bool active);

  int nextFreeNodeId() const;
  juce::Point<float> nodePosition(int nodeId) const;
  void setNodePosition(int nodeId, juce::Point<float> pos);
  void recomputeConnectionWeight(int from, int to);
  void setNodeParameterDefaults(juce::ValueTree node);
  void applyNodeQuantiserToEngine(int nodeId);
  void resetNodeQuantiserToDefaults(int nodeId);
  void publishMixerSnapshot();
  void notifyNetworkChanged();

  juce::Point<float> positionNewNode(int parentId);
  juce::Point<float> positionFirstNewNode(int parentId);
  juce::Point<float> positionOtherNewNode(int parentId);
  bool isLocationFree(juce::Point<float> pos) const;
};
}  // namespace neurythmic
