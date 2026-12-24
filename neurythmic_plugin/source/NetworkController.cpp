#include "../include/Neurythmic/NetworkController.h"

#include <cmath>
#include <algorithm>
#include <optional>
#include <stdexcept>

#include "../include/Neurythmic/GraphGeometry.h"

namespace neurythmic {

namespace {
constexpr double kPi = 3.14159265358979323846;

juce::Point<float> rotate(juce::Point<float> pt,
                          juce::Point<float> pivot,
                          double angleRad) {
  double s = std::sin(angleRad);
  double c = std::cos(angleRad);
  double dx = pt.getX() - pivot.getX();
  double dy = pt.getY() - pivot.getY();
  return {static_cast<float>(pivot.getX() + dx * c - dy * s),
          static_cast<float>(pivot.getY() + dx * s + dy * c)};
}
}  // namespace

// skeleton & ownership ------------------------------------------------
NetworkController::NetworkController(MatsuokaEngine& engine,
                                     ConfigManager& config,
                                     double frameRate)
    : _engine(engine),
      _config(config),
      _network(NetworkState::initEmptyNetwork()),
      _frameRate(frameRate) {
  _flashEnvelopes.reserve(NetworkState::kMaxNodes);
  for (int i = 0; i < NetworkState::kMaxNodes; ++i)
    _flashEnvelopes.emplace_back(frameRate);
  _clickOffsets.assign(NetworkState::kMaxNodes, juce::Point<float>{});

  // Root Props::freq is the canonical standalone root. The engine's
  // host-derived bar rate is display-only and must never be written back here.
  _canonicalRootFreq = _engine.getNodeFrequency(0);
  juce::ValueTree root =
      NetworkState::getNode(_network, NetworkState::kRootNodeId);
  root.setProperty(NetworkState::Props::freq, _canonicalRootFreq, nullptr);
  setNodeParameterDefaults(root);
  _appliedSynch.fill(-1);
  resetMorph(false);
  publishMixerSnapshot();
}

std::vector<int> NetworkController::getNodeIds() const {
  std::vector<int> ids;
  NetworkState::forEachNode(_network, [&](juce::ValueTree n) {
    ids.push_back(static_cast<int>(n.getProperty(NetworkState::Props::id)));
  });
  return ids;
}

int NetworkController::getNodeCount() const {
  return _network.getNumChildren();
}

juce::Point<float> NetworkController::getNodePosition(int nodeId) const {
  return nodePosition(nodeId);
}

double NetworkController::getNodeFrequency(int nodeId) const {
  if (!NetworkState::getNode(_network, nodeId).isValid())
    return 0.0;
  const EngineLock::ScopedEdit engineLock(_engineLock);
  return _engine.getNodeFrequency(static_cast<unsigned>(nodeId));
}

double NetworkController::getNodeFrequencyMultiple(int nodeId) const {
  juce::ValueTree n = NetworkState::getNode(_network, nodeId);
  if (!n.isValid())
    return 0.0;
  if (nodeId == NetworkState::kRootNodeId)
    return 1.0;
  return static_cast<double>(n.getProperty(NetworkState::Props::freq));
}

void NetworkController::setRootFrequency(double freq) {
  if (!(freq > 0.0))
    return;
  _canonicalRootFreq = freq;
  juce::ValueTree root =
      NetworkState::getNode(_network, NetworkState::kRootNodeId);
  if (root.isValid())
    root.setProperty(NetworkState::Props::freq, freq, nullptr);
}

double NetworkController::getRootFrequency() const {
  juce::ValueTree root =
      NetworkState::getNode(_network, NetworkState::kRootNodeId);
  if (!root.isValid())
    return _canonicalRootFreq;
  return static_cast<double>(root.getProperty(NetworkState::Props::freq));
}

int NetworkController::getNodeBarDivision(int nodeId) const {
  const EngineLock::ScopedEdit engineLock(_engineLock);
  return static_cast<int>(
      _engine.getNodeQuantiser_BarDivision(static_cast<unsigned>(nodeId)));
}

int NetworkController::getNodeParent(int nodeId) const {
  juce::ValueTree n = NetworkState::getNode(_network, nodeId);
  if (!n.isValid())
    return NetworkState::kNoParentId;
  return static_cast<int>(n.getProperty(NetworkState::Props::parentId));
}

std::vector<NetworkController::ConnectionInfo>
NetworkController::getConnections() const {
  std::vector<ConnectionInfo> result;
  NetworkState::forEachNode(_network, [&](juce::ValueTree n) {
    const int targetId =
        static_cast<int>(n.getProperty(NetworkState::Props::id));
    const int parentId =
        static_cast<int>(n.getProperty(NetworkState::Props::parentId));
    NetworkState::forEachConnection(n, [&](juce::ValueTree conn) {
      ConnectionInfo info;
      info.sourceId =
          static_cast<int>(conn.getProperty(NetworkState::Props::sourceId));
      info.targetId = targetId;
      info.weight =
          static_cast<double>(conn.getProperty(NetworkState::Props::weight));
      info.isParentEdge = info.sourceId == parentId;
      result.push_back(info);
    });
  });
  return result;
}

// node lifecycle CRUD operations
// -------------------------------------------------------
int NetworkController::createChild(int parentId) {
  if (!NetworkState::getNode(_network, parentId).isValid())
    throw std::runtime_error("createChild: parent does not exist");

  int newId = nextFreeNodeId();
  if (newId < 0)
    return -1;  // node limit (16) reached

  juce::Point<float> pos = positionNewNode(parentId);
  const double multiple = _config.newNodeFreqMultiple;
  const double rootFreq = getNodeFrequency(NetworkState::kRootNodeId);
  const double freq = (rootFreq > 0.0 ? rootFreq : 1.0) * multiple;

  // ValueTree first (canonical: the multiple of the root)
  juce::ValueTree node = NetworkState::createNode(_network, newId, parentId,
                                                  pos.getX(), pos.getY());
  node.setProperty(NetworkState::Props::freq, multiple, nullptr);
  setNodeParameterDefaults(node);
  // If the host grid is already known, apply it immediately rather than
  // waiting for the next 30 Hz service tick.
  if (_lastHostGridValid && getNodeQuantiseGridFollowHost(newId))
    node.setProperty(NetworkState::Props::quantGrid,
                     static_cast<int>(_lastHostGrid), nullptr);

  double weight =
      calcWeight(parentId, newId, _config.newParentChildConnWeightScale);
  juce::ValueTree pc =
      node.getChildWithProperty(NetworkState::Props::sourceId, parentId);
  if (pc.isValid()) {
    pc.setProperty(NetworkState::Props::weight, weight, nullptr);
    pc.setProperty(NetworkState::Props::scaleFactor,
                   static_cast<double>(_config.newParentChildConnWeightScale),
                   nullptr);
  }

  {
    const EngineLock::ScopedEdit engineLock(_engineLock);
    // Engine second
    _engine.addChild(parentId, newId);
    _engine.setNodeFrequency(newId, freq, false);
    _engine.setConnection(parentId, newId, weight);
    applyNodeQuantiserToEngine(newId);
    _engine.doQueuedActions();
    commitEdit();
  }
  publishMixerSnapshot();
  return newId;
}

void NetworkController::deleteNode(int nodeId) {
  if (nodeId == NetworkState::kRootNodeId)
    throw std::runtime_error("cannot delete root node");
  juce::ValueTree node = NetworkState::getNode(_network, nodeId);
  if (!node.isValid())
    return;

  bool hasChildren = false;
  NetworkState::forEachNode(_network, [&](juce::ValueTree n) {
    if (static_cast<int>(n.getProperty(NetworkState::Props::parentId)) ==
        nodeId)
      hasChildren = true;
  });
  if (hasChildren)
    throw std::runtime_error("cannot delete interior node");

  // Drop connections whose source is this node (they live on other targets).
  NetworkState::forEachNode(_network, [&](juce::ValueTree other) {
    if (static_cast<int>(other.getProperty(NetworkState::Props::id)) != nodeId)
      NetworkState::removeConnection(other, nodeId);
  });

  NetworkState::removeNode(_network, nodeId);  // ValueTree first
  commitEdit();
  {
    const EngineLock::ScopedEdit engineLock(_engineLock);
    _engine.deleteNode(nodeId);  // Engine second
    resetNodeQuantiserToDefaults(nodeId);
    _engine.doQueuedActions();
  }
  _soloedNodes.erase(nodeId);
  _selectedNodes.erase(nodeId);
  if (_selectedConnectionFrom == nodeId || _selectedConnectionTo == nodeId) {
    _selectedConnectionFrom = -1;
    _selectedConnectionTo = -1;
  }
  if (_focus.nodeId == nodeId)
    clearFocus();
  if (_prevFocus.nodeId == nodeId)
    _prevFocus = Focus{};
  publishMixerSnapshot();
}

void NetworkController::clear() {
  _canonicalRootFreq = getRootFrequency();
  _network = NetworkState::initEmptyNetwork();
  juce::ValueTree root =
      NetworkState::getNode(_network, NetworkState::kRootNodeId);
  root.setProperty(NetworkState::Props::freq, _canonicalRootFreq, nullptr);
  setNodeParameterDefaults(root);
  _soloedNodes.clear();
  resetMorph(false);
  {
    const EngineLock::ScopedEdit engineLock(_engineLock);
    _engine.clear();
    _engine.doQueuedActions();
  }
  publishMixerSnapshot();
}

// preset loading --------------------------------------------------------------
void NetworkController::rebuild(const juce::ValueTree& newRoot) {
  using namespace NetworkState;

  publishPlan(false);
  // Held until the whole network is there, so that no half-built one plays.
  std::optional<EngineLock::ScopedEdit> engineLock;
  engineLock.emplace(_engineLock);
  _engine.clear();  // back to single root (defaults)
  _engine.doQueuedActions();

  // Restore the canonical standalone root. Old presets may contain the
  // host-derived bar rate; clamp obviously invalid values instead of feeding
  // the engine a zero/negative frequency.
  juce::ValueTree root = getNode(newRoot, kRootNodeId);
  double rootFreq = static_cast<double>(root.getProperty(Props::freq));
  if (!(rootFreq > 0.0) || !std::isfinite(rootFreq))
    rootFreq = _canonicalRootFreq > 0.0 ? _canonicalRootFreq : 2.0;
  _canonicalRootFreq = rootFreq;
  _engine.setNodeFrequency(0, rootFreq, false);
  // Engine setters are queued: run them so that the root is read back
  // correctly.
  _engine.doQueuedActions();

  // Version-1 presets stored absolute child Hz; version 2 stores multiples.
  const int loadedVersion =
      static_cast<int>(newRoot.getProperty(Props::stateVersion, 1));
  const bool needsMigration = loadedVersion < kStateVersion;
  const double currentRoot = _engine.getNodeFrequency(0);

  // Topological add: parents before children (root already present).
  std::vector<juce::ValueTree> pending;
  forEachNode(newRoot, [&](juce::ValueTree n) {
    int id = static_cast<int>(n.getProperty(Props::id));
    if (id != kRootNodeId)
      pending.push_back(n);
  });

  std::vector<int> added{kRootNodeId};
  while (!pending.empty()) {
    bool progress = false;
    for (auto it = pending.begin(); it != pending.end();) {
      int parent = static_cast<int>(it->getProperty(Props::parentId));
      bool parentReady =
          std::find(added.begin(), added.end(), parent) != added.end();
      if (parentReady) {
        int id = static_cast<int>(it->getProperty(Props::id));
        double value = static_cast<double>(it->getProperty(Props::freq));
        double multiple =
            (needsMigration && rootFreq > 0.0) ? value / rootFreq : value;
        if (!(multiple > 0.0) || !std::isfinite(multiple))
          multiple = _config.newNodeFreqMultiple > 0.0
                         ? _config.newNodeFreqMultiple
                         : 1.0;
        it->setProperty(Props::freq, multiple, nullptr);
        const double freq = (currentRoot > 0.0 ? currentRoot : 1.0) * multiple;
        juce::ValueTree pc = it->getChildWithProperty(Props::sourceId, parent);
        double weight = pc.isValid()
                            ? static_cast<double>(pc.getProperty(Props::weight))
                            : _config.newParentChildConnWeightScale;
        _engine.addChild(parent, id);
        _engine.setNodeFrequency(id, freq, false);
        _engine.setConnection(parent, id, weight);
        if (pc.isValid())
          _engine.setConnectionPhaseOffset(
              parent, id, static_cast<double>(pc.getProperty(Props::phase)));
        added.push_back(id);
        it = pending.erase(it);
        progress = true;
      } else {
        ++it;
      }
    }
    if (!progress)
      throw std::runtime_error("preset has an orphaned node (missing parent)");
  }

  // Restore non-parent connections (the parent edge was handled above).
  forEachNode(newRoot, [&](juce::ValueTree n) {
    int id = static_cast<int>(n.getProperty(Props::id));
    int parent = static_cast<int>(n.getProperty(Props::parentId));
    forEachConnection(n, [&](juce::ValueTree conn) {
      int source = static_cast<int>(conn.getProperty(Props::sourceId));
      if (source == parent)
        return;
      double weight = static_cast<double>(conn.getProperty(Props::weight));
      double phase = static_cast<double>(conn.getProperty(Props::phase));
      _engine.setConnection(source, id, weight);
      _engine.setConnectionPhaseOffset(source, id, phase);
    });
  });

  // Restore per-node parameters.
  forEachNode(newRoot, [&](juce::ValueTree n) {
    int id = static_cast<int>(n.getProperty(Props::id));
    // An offset of 0 becomes a 2-sample delay in the engine, which reads the
    // still empty delay line and gives a false first hit. Leave it unset.
    const double phaseOffset =
        static_cast<double>(n.getProperty(Props::phaseOffset));
    if (phaseOffset > 0.0)
      _engine.setNodePhaseOffset(id, phaseOffset);
    _engine.setNodeSelfNoise(id,
                             static_cast<double>(n.getProperty(Props::noise)));
    _engine.setNodeSynchMode(
        id, static_cast<MatsuNode::synchMode>(
                static_cast<int>(n.getProperty(Props::synchMode))));
    _engine.setNodeQuantiser_Grid(
        id, static_cast<MatsuokaEngine::gridType>(
                static_cast<int>(n.getProperty(Props::quantGrid))));
    _engine.setNodeQuantiser_Multiple(
        id, static_cast<float>(n.getProperty(Props::quantMultiple)));
    _engine.setNodeQuantiser_Offset(
        id, static_cast<float>(n.getProperty(Props::quantOffset)));
    _engine.setQuantiseAmount(
        id, static_cast<float>(n.getProperty(Props::quantAmount)));
  });

  _engine.doQueuedActions();

  _network = newRoot.createCopy();  // controller owns a deep copy
  // Loading always upgrades the in-memory tree to the current schema version.
  _network.setProperty(Props::stateVersion, kStateVersion, nullptr);
  auto loadedRoot = getNode(_network, kRootNodeId);
  if (loadedRoot.isValid())
    loadedRoot.setProperty(Props::freq, rootFreq, nullptr);
  _soloedNodes.clear();
  // Before the audio thread plays again: the slider's old plan names nodes that
  // may be gone.
  resetMorph(true);
  engineLock.reset();
  publishMixerSnapshot();
}

// connection lifecycle -------------------------------------------------
double NetworkController::calcWeight(int from, int to, double scale) const {
  juce::Point<float> a = nodePosition(from);
  juce::Point<float> b = nodePosition(to);
  double dist = std::hypot(b.getX() - a.getX(), b.getY() - a.getY());
  dist -= _config.nodeDistWeightScalingStart;
  if (dist < 0.0)
    dist = 0.0;
  double limit = _config.nodeDistWeightScalingLimit;
  double scaled = dist > limit ? 1.0 : dist / limit;
  return scale * std::pow(1.0 - scaled, _config.nodeDistWeightScalingExp);
}

void NetworkController::addConnection(int from, int to) {
  const EngineLock::ScopedEdit engineLock(_engineLock);
  juce::ValueTree target = NetworkState::getNode(_network, to);
  if (!target.isValid() || !NetworkState::getNode(_network, from).isValid())
    throw std::runtime_error("addConnection: node does not exist");

  double weight = calcWeight(from, to, _config.newConnWeightScale);
  NetworkState::createConnection(
      target, from, weight, 0.0,
      _config.newConnWeightScale);          // ValueTree first
  _engine.setConnection(from, to, weight);  // Engine second
  _engine.doQueuedActions();
  commitEdit();
}

void NetworkController::removeConnection(int from, int to) {
  const EngineLock::ScopedEdit engineLock(_engineLock);
  juce::ValueTree target = NetworkState::getNode(_network, to);
  if (!target.isValid())
    return;

  if (static_cast<int>(target.getProperty(NetworkState::Props::parentId)) ==
      from)
    throw std::runtime_error("cannot remove connection to parent");

  NetworkState::removeConnection(target, from);
  commitEdit();
  _engine.removeConnection(from, to);
  _engine.doQueuedActions();
}

void NetworkController::setConnectionScaleFactor(int from,
                                                 int to,
                                                 double scale) {
  const EngineLock::ScopedEdit engineLock(_engineLock);
  juce::ValueTree target = NetworkState::getNode(_network, to);
  if (!target.isValid())
    return;
  juce::ValueTree conn =
      target.getChildWithProperty(NetworkState::Props::sourceId, from);
  if (!conn.isValid())
    return;
  conn.setProperty(NetworkState::Props::scaleFactor, scale, nullptr);
  recomputeConnectionWeight(from, to);
  _engine.doQueuedActions();
  commitEdit();
}

bool NetworkController::getIsConnected(int from, int to) const {
  juce::ValueTree target = NetworkState::getNode(_network, to);
  return target.isValid() &&
         target.getChildWithProperty(NetworkState::Props::sourceId, from)
             .isValid();
}

void NetworkController::toggleConnection(int from, int to) {
  juce::ValueTree target = NetworkState::getNode(_network, to);
  const bool isParent =
      target.isValid() &&
      static_cast<int>(target.getProperty(NetworkState::Props::parentId)) ==
          from;

  if (getIsConnected(from, to)) {
    if (!isParent)
      removeConnection(from, to);
    return;
  }
  addConnection(from, to);
}

void NetworkController::updateConnectionPhase(int from, int to, double phase) {
  const EngineLock::ScopedEdit engineLock(_engineLock);
  juce::ValueTree target = NetworkState::getNode(_network, to);
  if (!target.isValid())
    return;
  juce::ValueTree conn =
      target.getChildWithProperty(NetworkState::Props::sourceId, from);
  if (conn.isValid())
    conn.setProperty(NetworkState::Props::phase, phase, nullptr);
  _engine.setConnectionPhaseOffset(from, to, phase);
  _engine.doQueuedActions();
  commitEdit();
}

// node parameters (Phase 5 menus) ----------------------------------------
void NetworkController::setNodeFrequency(int nodeId,
                                         double freq,
                                         bool inherit) {
  juce::ValueTree node = NetworkState::getNode(_network, nodeId);
  if (!node.isValid())
    return;

  if (nodeId == NetworkState::kRootNodeId) {
    setRootFrequency(freq);
  } else {
    const double rootFreq = getNodeFrequency(NetworkState::kRootNodeId);
    node.setProperty(NetworkState::Props::freq,
                     rootFreq > 0.0 ? freq / rootFreq : freq, nullptr);
  }

  {
    const EngineLock::ScopedEdit engineLock(_engineLock);
    _engine.setNodeFrequency(static_cast<unsigned>(nodeId), freq, inherit);
    _engine.doQueuedActions();
    commitEdit();
  }
  notifyNetworkChanged();
}

void NetworkController::setNodeFrequencyMultiple(int nodeId, double multiple) {
  if (nodeId == NetworkState::kRootNodeId)
    return;  // root frequency is the host tempo / global rootFreq

  juce::ValueTree node = NetworkState::getNode(_network, nodeId);
  if (!node.isValid())
    return;

  node.setProperty(NetworkState::Props::freq, multiple, nullptr);

  const double rootFreq = getNodeFrequency(NetworkState::kRootNodeId);
  const double absolute = (rootFreq > 0.0 ? rootFreq : 1.0) * multiple;
  {
    const EngineLock::ScopedEdit engineLock(_engineLock);
    _engine.setNodeFrequency(static_cast<unsigned>(nodeId), absolute, false);
    _engine.doQueuedActions();
    commitEdit();
  }
  notifyNetworkChanged();
}

void NetworkController::setNodeSelfNoise(int nodeId, double amount) {
  const EngineLock::ScopedEdit engineLock(_engineLock);
  juce::ValueTree node = NetworkState::getNode(_network, nodeId);
  if (!node.isValid())
    return;
  node.setProperty(NetworkState::Props::noise, amount, nullptr);
  _engine.setNodeSelfNoise(static_cast<unsigned>(nodeId), amount);
  _engine.doQueuedActions();
  commitEdit();
}

double NetworkController::getNodeSelfNoise(int nodeId) const {
  juce::ValueTree node = NetworkState::getNode(_network, nodeId);
  if (!node.isValid())
    return 0.0;
  return static_cast<double>(node.getProperty(NetworkState::Props::noise));
}

void NetworkController::setNodePhaseOffset(int nodeId, double phase) {
  const EngineLock::ScopedEdit engineLock(_engineLock);
  juce::ValueTree node = NetworkState::getNode(_network, nodeId);
  if (!node.isValid())
    return;
  node.setProperty(NetworkState::Props::phaseOffset, phase, nullptr);
  _engine.setNodePhaseOffset(static_cast<unsigned>(nodeId), phase);
  _engine.doQueuedActions();
  commitEdit();
}

double NetworkController::getNodePhaseOffset(int nodeId) const {
  juce::ValueTree node = NetworkState::getNode(_network, nodeId);
  if (!node.isValid())
    return 0.0;
  return static_cast<double>(
      node.getProperty(NetworkState::Props::phaseOffset));
}

void NetworkController::setNodeSynchMode(int nodeId,
                                         MatsuNode::synchMode mode) {
  const EngineLock::ScopedEdit engineLock(_engineLock);
  juce::ValueTree node = NetworkState::getNode(_network, nodeId);
  if (!node.isValid())
    return;
  node.setProperty(NetworkState::Props::synchMode, static_cast<int>(mode),
                   nullptr);
  _engine.setNodeSynchMode(static_cast<unsigned>(nodeId), mode);
  _engine.doQueuedActions();
  commitEdit();
}

MatsuNode::synchMode NetworkController::getNodeSynchMode(int nodeId) const {
  juce::ValueTree node = NetworkState::getNode(_network, nodeId);
  if (!node.isValid())
    return MatsuNode::synchMode::free;
  return static_cast<MatsuNode::synchMode>(
      static_cast<int>(node.getProperty(NetworkState::Props::synchMode)));
}

void NetworkController::setNodeQuantiseGrid(int nodeId,
                                            MatsuokaEngine::gridType grid) {
  const EngineLock::ScopedEdit engineLock(_engineLock);
  juce::ValueTree node = NetworkState::getNode(_network, nodeId);
  if (!node.isValid())
    return;
  node.setProperty(NetworkState::Props::quantGrid, static_cast<int>(grid),
                   nullptr);
  // An explicit grid choice opts the node out of following the host.
  node.setProperty(NetworkState::Props::gridFollowHost, false, nullptr);
  _engine.setNodeQuantiser_Grid(static_cast<unsigned>(nodeId), grid);
  _engine.doQueuedActions();
}

MatsuokaEngine::gridType NetworkController::getNodeQuantiseGrid(
    int nodeId) const {
  juce::ValueTree node = NetworkState::getNode(_network, nodeId);
  if (!node.isValid())
    return MatsuokaEngine::gridType::unQuantised;
  return static_cast<MatsuokaEngine::gridType>(
      static_cast<int>(node.getProperty(NetworkState::Props::quantGrid)));
}

bool NetworkController::getNodeQuantiseGridFollowHost(int nodeId) const {
  juce::ValueTree node = NetworkState::getNode(_network, nodeId);
  if (!node.isValid())
    return false;
  return static_cast<bool>(
      node.getProperty(NetworkState::Props::gridFollowHost, true));
}

void NetworkController::setNodeQuantiseGridFollowHost(int nodeId, bool follow) {
  const EngineLock::ScopedEdit engineLock(_engineLock);
  juce::ValueTree node = NetworkState::getNode(_network, nodeId);
  if (!node.isValid())
    return;
  node.setProperty(NetworkState::Props::gridFollowHost, follow, nullptr);

  // Apply the current host grid straight away so the toggle has a visible
  // effect instead of waiting for the next time-signature change.
  if (follow && _lastHostGridValid && nodeId != NetworkState::kRootNodeId) {
    node.setProperty(NetworkState::Props::quantGrid,
                     static_cast<int>(_lastHostGrid), nullptr);
    _engine.setNodeQuantiser_Grid(static_cast<unsigned>(nodeId), _lastHostGrid);
    _engine.doQueuedActions();
  }
}

void NetworkController::applyHostGrid(MatsuokaEngine::gridType grid) {
  const EngineLock::ScopedEdit engineLock(_engineLock);
  _lastHostGrid = grid;
  _lastHostGridValid = true;

  bool changed = false;
  NetworkState::forEachNode(_network, [&](juce::ValueTree n) {
    const int id = static_cast<int>(n.getProperty(NetworkState::Props::id));
    // The root drives the tempo and must stay free-running (the engine rejects
    // a grid for node 0), so host grid applies to child nodes only.
    if (id == NetworkState::kRootNodeId)
      return;
    if (!getNodeQuantiseGridFollowHost(id))
      return;
    if (static_cast<MatsuokaEngine::gridType>(static_cast<int>(
            n.getProperty(NetworkState::Props::quantGrid))) == grid)
      return;
    n.setProperty(NetworkState::Props::quantGrid, static_cast<int>(grid),
                  nullptr);
    _engine.setNodeQuantiser_Grid(static_cast<unsigned>(id), grid);
    changed = true;
  });
  if (changed)
    _engine.doQueuedActions();
}

void NetworkController::setNodeQuantiseMultiple(int nodeId, float mult) {
  const EngineLock::ScopedEdit engineLock(_engineLock);
  juce::ValueTree node = NetworkState::getNode(_network, nodeId);
  if (!node.isValid())
    return;
  node.setProperty(NetworkState::Props::quantMultiple, mult, nullptr);
  _engine.setNodeQuantiser_Multiple(static_cast<unsigned>(nodeId), mult);
  _engine.doQueuedActions();
}

float NetworkController::getNodeQuantiseMultiple(int nodeId) const {
  juce::ValueTree node = NetworkState::getNode(_network, nodeId);
  if (!node.isValid())
    return 0.0f;
  return static_cast<float>(
      node.getProperty(NetworkState::Props::quantMultiple));
}

void NetworkController::setNodeQuantiseOffset(int nodeId, float off) {
  const EngineLock::ScopedEdit engineLock(_engineLock);
  juce::ValueTree node = NetworkState::getNode(_network, nodeId);
  if (!node.isValid())
    return;
  node.setProperty(NetworkState::Props::quantOffset, off, nullptr);
  _engine.setNodeQuantiser_Offset(static_cast<unsigned>(nodeId), off);
  _engine.doQueuedActions();
}

float NetworkController::getNodeQuantiseOffset(int nodeId) const {
  juce::ValueTree node = NetworkState::getNode(_network, nodeId);
  if (!node.isValid())
    return 0.0f;
  return static_cast<float>(node.getProperty(NetworkState::Props::quantOffset));
}

void NetworkController::setNodeQuantiseAmount(int nodeId, float amount) {
  juce::ValueTree node = NetworkState::getNode(_network, nodeId);
  if (!node.isValid())
    return;
  node.setProperty(NetworkState::Props::quantAmount, amount, nullptr);
  {
    const EngineLock::ScopedEdit engineLock(_engineLock);
    _engine.setQuantiseAmount(static_cast<unsigned>(nodeId), amount);
    _engine.doQueuedActions();
    commitEdit();
  }
  notifyNetworkChanged();
}

float NetworkController::getNodeQuantiseAmount(int nodeId) const {
  juce::ValueTree node = NetworkState::getNode(_network, nodeId);
  if (!node.isValid())
    return 0.0f;
  return static_cast<float>(node.getProperty(NetworkState::Props::quantAmount));
}

// per-node mixer / MIDI state (Phase 6) ---------------------------------
void NetworkController::setNodeVolume(int nodeId, float volume) {
  juce::ValueTree node = NetworkState::getNode(_network, nodeId);
  if (!node.isValid())
    return;
  node.setProperty(NetworkState::Props::volume, static_cast<double>(volume),
                   nullptr);
  publishMixerSnapshot();
}

float NetworkController::getNodeVolume(int nodeId) const {
  juce::ValueTree node = NetworkState::getNode(_network, nodeId);
  if (!node.isValid())
    return 0.0f;
  return static_cast<float>(node.getProperty(NetworkState::Props::volume));
}

void NetworkController::setNodeMidiNote(int nodeId, int note) {
  juce::ValueTree node = NetworkState::getNode(_network, nodeId);
  if (!node.isValid())
    return;
  node.setProperty(NetworkState::Props::midiNote, juce::jlimit(0, 127, note),
                   nullptr);
  publishMixerSnapshot();
}

int NetworkController::getNodeMidiNote(int nodeId) const {
  juce::ValueTree node = NetworkState::getNode(_network, nodeId);
  if (!node.isValid())
    return -1;
  return static_cast<int>(node.getProperty(NetworkState::Props::midiNote));
}

void NetworkController::setNodeMuted(int nodeId, bool muted) {
  juce::ValueTree node = NetworkState::getNode(_network, nodeId);
  if (!node.isValid())
    return;
  node.setProperty(NetworkState::Props::muted, muted, nullptr);
  publishMixerSnapshot();
}

bool NetworkController::getNodeMuted(int nodeId) const {
  juce::ValueTree node = NetworkState::getNode(_network, nodeId);
  if (!node.isValid())
    return false;
  return static_cast<bool>(node.getProperty(NetworkState::Props::muted));
}

void NetworkController::setNodeSoloed(int nodeId, bool soloed) {
  if (!NetworkState::getNode(_network, nodeId).isValid())
    return;
  if (soloed)
    _soloedNodes.insert(nodeId);
  else
    _soloedNodes.erase(nodeId);
  publishMixerSnapshot();
}

bool NetworkController::getNodeSoloed(int nodeId) const {
  return _soloedNodes.count(nodeId) != 0;
}

void NetworkController::clearSolo() {
  _soloedNodes.clear();
  publishMixerSnapshot();
}

double NetworkController::getConnectionWeight(int from, int to) const {
  juce::ValueTree target = NetworkState::getNode(_network, to);
  if (!target.isValid())
    return 0.0;
  juce::ValueTree conn =
      target.getChildWithProperty(NetworkState::Props::sourceId, from);
  if (!conn.isValid())
    return 0.0;
  return static_cast<double>(conn.getProperty(NetworkState::Props::weight));
}

double NetworkController::getConnectionPhase(int from, int to) const {
  juce::ValueTree target = NetworkState::getNode(_network, to);
  if (!target.isValid())
    return 0.0;
  juce::ValueTree conn =
      target.getChildWithProperty(NetworkState::Props::sourceId, from);
  if (!conn.isValid())
    return 0.0;
  return static_cast<double>(conn.getProperty(NetworkState::Props::phase));
}

// position + hit testing + focus ---------------------------------------
void NetworkController::moveNode(int nodeId, juce::Point<float> pos) {
  setNodePosition(nodeId, pos);
  commitEdit();
}

int NetworkController::isNodeAtPoint(juce::Point<float> pos) const {
  float r = _config.nodeClickableRadius;
  int hit = -1;
  NetworkState::forEachNode(_network, [&](juce::ValueTree n) {
    juce::Point<float> p =
        nodePosition(static_cast<int>(n.getProperty(NetworkState::Props::id)));
    if (p.getX() - r < pos.getX() && p.getX() + r > pos.getX() &&
        p.getY() - r < pos.getY() && p.getY() + r > pos.getY())
      hit = static_cast<int>(n.getProperty(NetworkState::Props::id));
  });
  return hit;
}

bool NetworkController::canIDragHere(juce::Point<float> pos, int nodeId) const {
  float d = _config.nodeCollideDistance;
  bool free = true;
  NetworkState::forEachNode(_network, [&](juce::ValueTree n) {
    int id = static_cast<int>(n.getProperty(NetworkState::Props::id));
    if (id == nodeId)
      return;
    juce::Point<float> p = nodePosition(id);
    if (p.getX() - d < pos.getX() && p.getX() + d > pos.getX() &&
        p.getY() - d < pos.getY() && p.getY() + d > pos.getY())
      free = false;
  });
  return free;
}

std::pair<int, int> NetworkController::connectionAtPoint(
    juce::Point<float> pixelPos,
    float minDim) const {
  if (minDim <= 0.0f)
    return {-1, -1};
  const float scaling = std::min(1.0f, minDim / 1000.0f);

  for (const auto& conn : getConnections()) {
    const juce::Point<float> from = nodePosition(conn.sourceId) * minDim;
    const juce::Point<float> to = nodePosition(conn.targetId) * minDim;
    const GraphGeometry::ConnectionGeometry geo =
        GraphGeometry::makeConnectionGeometry(from, to, conn.isParentEdge,
                                              scaling, _config);
    const bool hit =
        conn.isParentEdge
            ? GraphGeometry::isStraightConnectionAtPoint(
                  pixelPos, geo.start, geo.end,
                  _config.connectionClickableWidth)
            : GraphGeometry::isCurvedConnectionAtPoint(
                  pixelPos, geo.arcCentre, geo.radius, geo.startAngle,
                  geo.endAngle, _config.connectionClickableWidth);
    if (hit)
      return {conn.sourceId, conn.targetId};
  }
  return {-1, -1};
}

// selection -------------------------------------------------------------
bool NetworkController::isNodeSelected(int nodeId) const {
  return _selectedNodes.count(nodeId) != 0;
}

void NetworkController::setNodeSelected(int nodeId, bool selected) {
  if (selected)
    _selectedNodes.insert(nodeId);
  else
    _selectedNodes.erase(nodeId);
}

bool NetworkController::toggleNodeSelected(int nodeId) {
  if (_selectedNodes.count(nodeId) != 0) {
    _selectedNodes.erase(nodeId);
    return false;
  }
  _selectedNodes.insert(nodeId);
  return true;
}

void NetworkController::clearNodeSelection() {
  _selectedNodes.clear();
}

void NetworkController::selectConnection(int from, int to) {
  _selectedConnectionFrom = from;
  _selectedConnectionTo = to;
}

bool NetworkController::isConnectionSelected(int from, int to) const {
  return _selectedConnectionFrom == from && _selectedConnectionTo == to;
}

bool NetworkController::getSelectedConnection(int& from, int& to) const {
  if (_selectedConnectionFrom < 0 || _selectedConnectionTo < 0)
    return false;
  from = _selectedConnectionFrom;
  to = _selectedConnectionTo;
  return true;
}

int NetworkController::deleteSelection() {
  int deleted = 0;

  // Delete the selected connection first; it may reference a node that is also
  // selected. Parent edges are structural and cannot be removed.
  int from = -1;
  int to = -1;
  if (getSelectedConnection(from, to)) {
    const bool isParentEdge = getNodeParent(to) == from;
    const bool exists =
        NetworkState::getNode(_network, to)
            .getChildWithProperty(NetworkState::Props::sourceId, from)
            .isValid();
    if (exists && !isParentEdge) {
      removeConnection(from, to);
      ++deleted;
    }
  }

  // Snapshot the deletable set before mutating the tree: selecting a parent and
  // its child deletes only the leaf, matching the menu restrictions.
  std::vector<int> leaves;
  for (int id : getNodeIds()) {
    if (id == NetworkState::kRootNodeId || !isNodeSelected(id))
      continue;

    bool hasChildren = false;
    NetworkState::forEachNode(_network, [&](juce::ValueTree n) {
      if (static_cast<int>(n.getProperty(NetworkState::Props::parentId)) == id)
        hasChildren = true;
    });
    if (!hasChildren)
      leaves.push_back(id);
  }

  for (int id : leaves) {
    if (!NetworkState::getNode(_network, id).isValid())
      continue;
    deleteNode(id);
    ++deleted;
  }

  clearSelection();
  return deleted;
}

void NetworkController::clearSelection() {
  clearNodeSelection();
  _selectedConnectionFrom = -1;
  _selectedConnectionTo = -1;
}

// drag (normalised coordinates) ----------------------------------------
void NetworkController::setNodePositionOffsets(juce::Point<float> pos) {
  for (int id : getNodeIds())
    if (isNodeSelected(id))
      _clickOffsets[id] = nodePosition(id) - pos;
}

void NetworkController::moveSelectedNodes(juce::Point<float> pos) {
  const EngineLock::ScopedEdit engineLock(_engineLock);
  std::vector<int> selected;
  for (int id : getNodeIds())
    if (isNodeSelected(id))
      selected.push_back(id);

  for (int id : selected) {
    const juce::Point<float> newPos = _clickOffsets[id] + pos;
    setNodePosition(id, newPos);

    // Recompute incoming connection weights (including the parent edge).
    juce::ValueTree node = NetworkState::getNode(_network, id);
    NetworkState::forEachConnection(node, [&](juce::ValueTree conn) {
      const int source =
          static_cast<int>(conn.getProperty(NetworkState::Props::sourceId));
      recomputeConnectionWeight(source, id);
    });

    // Recompute outgoing connection weights (this node is the source).
    NetworkState::forEachNode(_network, [&](juce::ValueTree other) {
      const int target =
          static_cast<int>(other.getProperty(NetworkState::Props::id));
      if (target == id)
        return;
      if (other.getChildWithProperty(NetworkState::Props::sourceId, id)
              .isValid())
        recomputeConnectionWeight(id, target);
    });
  }
  _engine.doQueuedActions();
  if (!selected.empty())
    commitEdit();
}

void NetworkController::moveAllNodes(juce::Point<float> pos) {
  if (!_draggingAll) {
    _draggingAll = true;
    for (int id : getNodeIds())
      setNodeSelected(id, true);
    setNodePositionOffsets(pos);
  }
  moveSelectedNodes(pos);
}

void NetworkController::endMoveAllNodes() {
  if (_draggingAll) {
    clearNodeSelection();
    _draggingAll = false;
  }
}

void NetworkController::resetNode(int nodeId) {
  const EngineLock::ScopedEdit engineLock(_engineLock);
  // Reset the node's oscillator state to the engine's default initial values.
  _engine.reset(static_cast<unsigned>(nodeId));
  _engine.doQueuedActions();
}

void NetworkController::setFocus(Focus newFocus) {
  if (_focus.type != FocusType::Menu)
    _prevFocus = _focus;
  _focus = newFocus;
}

void NetworkController::clearFocus() {
  _focus = Focus{};
}

// per-frame engine sync ------------------------------------------------
void NetworkController::updateFromEngine() {
  auto events = _engine.getEvents();  // consumes + clears (mutex-protected)
  for (const auto& e : events) {
    if (e.nodeID < static_cast<unsigned>(NetworkState::kMaxNodes))
      _flashEnvelopes[e.nodeID].trigger(static_cast<double>(e.velocity));
  }

  for (auto& env : _flashEnvelopes)
    env.step();

  // Deliberately no frequency writeback. The tree stores canonical root Hz /
  // child multiples; engine frequencies are derived and may be host-tempo
  // dependent. Writing them here corrupts the tree while the editor is open.
}

double NetworkController::getNodeIntensity(int nodeId) const {
  if (nodeId < 0 || nodeId >= static_cast<int>(_flashEnvelopes.size()))
    return 0.0;
  return _flashEnvelopes[nodeId].getValue();
}

// A/B slider ------------------------------------------------------------------
namespace {

// Changes an end so that the value at s becomes `now`: both ends shift by the
// same amount, and if one meets its limit the other makes up for it.
void shiftBoth(double& a,
               double& b,
               double was,
               double now,
               double s,
               double lo,
               double hi) {
  const double d = now - was;
  if (a == b) {
    a = b = std::clamp(now, lo, hi);
    return;
  }
  a = std::clamp(a + d, lo, hi);
  b = std::clamp((now - (1.0 - s) * a) / s, lo, hi);
  a = std::clamp((now - s * b) / (1.0 - s), lo, hi);
}

void shiftBothPhases(double& a, double& b, double was, double now) {
  if (a == b) {
    a = b = now;
    return;
  }
  const double d = Morph::phaseDifference(was, now);
  a = Morph::wrapPhase(a + d);
  b = Morph::wrapPhase(b + d);
}

}  // namespace

void NetworkController::resetMorph(bool endASet) {
  const juce::ScopedLock lock(_morphLock);
  _shadow = Morph::readSettings(_network);
  _morph.a = _morph.b = _shadow;
  _morph.rule = {_config.nodeDistWeightScalingStart,
                 _config.nodeDistWeightScalingLimit,
                 _config.nodeDistWeightScalingExp};
  _endSet = {endASet, false};
  publishPlan(true);
}

void NetworkController::publishPlan(bool active) {
  const bool differs = active && _morph.differs();
  const juce::SpinLock::ScopedLockType lock(_planLock);
  _planActive = differs;
  _plan = _morph;
  ++_planVersion;
}

void NetworkController::commitEdit() {
  const juce::ScopedLock lock(_morphLock);
  constexpr int N = NetworkSettings::N;
  const NetworkSettings now = Morph::readSettings(_network);
  const NetworkSettings was = _shadow;
  const double s = _morphPosition;
  const bool atA = s <= 0.0, atB = s >= 1.0;

  if (!_endSet[0] && !_endSet[1])
    _endSet[s < 0.5 ? 0 : 1] = true;
  else if (atA)
    _endSet[0] = true;
  else if (atB)
    _endSet[1] = true;

  if (!(_endSet[0] && _endSet[1])) {
    _morph.a = _morph.b = now;  // one end only: the other is its copy
  } else {
    NetworkSettings &a = _morph.a, &b = _morph.b;
    const double maxWeight = _config.connectionWeightMax;

    for (int i = 0; i < N; ++i) {
      const NodeSettings &p = was.nodes[i], &q = now.nodes[i];
      if (p.exists != q.exists) {  // the nodes are shared by A and B
        a.nodes[i] = b.nodes[i] = q;
      } else if (atA) {
        a.nodes[i] = q;
      } else if (atB) {
        b.nodes[i] = q;
      } else if (q.exists) {
        NodeSettings &x = a.nodes[i], &y = b.nodes[i];
        if (p.x != q.x)
          shiftBoth(x.x, y.x, p.x, q.x, s, -10.0, 10.0);
        if (p.y != q.y)
          shiftBoth(x.y, y.y, p.y, q.y, s, -10.0, 10.0);
        if (p.freq != q.freq)
          shiftBoth(x.freq, y.freq, p.freq, q.freq, s, 0.01, 100.0);
        if (p.noise != q.noise)
          shiftBoth(x.noise, y.noise, p.noise, q.noise, s, 0.0, 1.0);
        if (p.quantAmount != q.quantAmount)
          shiftBoth(x.quantAmount, y.quantAmount, p.quantAmount, q.quantAmount,
                    s, 0.0, 1.0);
        if (p.phase != q.phase)
          shiftBothPhases(x.phase, y.phase, p.phase, q.phase);
        if (p.synchMode != q.synchMode)
          (s < 0.5 ? x : y).synchMode = q.synchMode;
      }
    }
    for (int to = 0; to < N; ++to)
      for (int from = 0; from < N; ++from) {
        const ConnectionSettings &p = was.conns[to][from],
                                 &q = now.conns[to][from];
        ConnectionSettings &x = a.conns[to][from], &y = b.conns[to][from];
        const bool isNew = p.exists != q.exists;
        if (isNew) {
          x = y = q;
        } else if (atA) {
          x = q;
        } else if (atB) {
          y = q;
        } else if (q.exists) {
          if (p.scale != q.scale)
            shiftBoth(x.scale, y.scale, p.scale, q.scale, s, 0.0,
                      std::max({maxWeight, x.scale, y.scale}));
          if (p.phase != q.phase)
            shiftBothPhases(x.phase, y.phase, p.phase, q.phase);
        }
        // Weights of an end that is not on screen follow from its own layout.
        if (q.exists && (isNew || (!atA && !atB && p.weight != q.weight))) {
          if (!atA)
            x.weight = _morph.rule.weight(a.nodes[from], a.nodes[to], x.scale);
          if (!atB)
            y.weight = _morph.rule.weight(b.nodes[from], b.nodes[to], y.scale);
        }
      }
    if (!atA && !atB)
      Morph::writeSettings(_network, _morph.at(s));
  }
  _shadow = Morph::readSettings(_network);
  publishPlan(true);
}

bool NetworkController::setMorphPosition(double s) {
  const juce::ScopedLock lock(_morphLock);
  s = Morph::clampPosition(s);
  if (s == _morphPosition)
    return false;
  _morphPosition = s;
  if (!_morph.differs())
    return false;
  Morph::writeSettings(_network, _morph.at(s));
  _shadow = Morph::readSettings(_network);
  return true;
}

void NetworkController::copyMorphEnd(int from, int to) {
  if (from == to)
    return;
  const juce::ScopedLock lock(_morphLock);
  (to == 0 ? _morph.a : _morph.b) = from == 0 ? _morph.a : _morph.b;
  _endSet = {from == 0, from == 1};
  Morph::writeSettings(_network, _morph.at(_morphPosition));
  _shadow = Morph::readSettings(_network);
  publishPlan(true);
}

bool NetworkController::doesMorphMoveNodeParams(int nodeId) const {
  if (nodeId < 0 || nodeId >= NetworkState::kMaxNodes)
    return false;
  const juce::ScopedLock lock(_morphLock);
  const NodeSettings &a = _morph.a.nodes[nodeId], &b = _morph.b.nodes[nodeId];
  return a.freq != b.freq || a.quantAmount != b.quantAmount;
}

void NetworkController::appendMorphState(juce::ValueTree state) const {
  const juce::ScopedLock lock(_morphLock);
  // A preset always has an A or a B.
  if (_endSet[0] || !_endSet[1])
    state.appendChild(Morph::toTree(_morph.a, "StateA"), nullptr);
  if (_endSet[1])
    state.appendChild(Morph::toTree(_morph.b, "StateB"), nullptr);
}

void NetworkController::restoreMorphState(const juce::ValueTree& state,
                                          double s) {
  const juce::ScopedLock lock(_morphLock);
  const juce::ValueTree a = state.getChildWithName("StateA");
  const juce::ValueTree b = state.getChildWithName("StateB");
  _morphPosition = Morph::clampPosition(s);
  if (a.isValid() || b.isValid()) {
    const NetworkSettings network = Morph::readSettings(_network);
    _morph.a = Morph::fromTree(a.isValid() ? a : b, network);
    _morph.b = Morph::fromTree(b.isValid() ? b : a, network);
    _endSet = {a.isValid(), b.isValid()};
  }
  Morph::writeSettings(_network, _morph.at(_morphPosition));
  _shadow = Morph::readSettings(_network);
  publishPlan(true);
}

void NetworkController::applyMorphToEngine(double s, bool refresh) {
  // Holding the lock while queueing keeps these actions ahead of any removal
  // that the message thread queues next. If it is taken, the next block does
  // it.
  const juce::SpinLock::ScopedTryLockType lock(_planLock);
  if (!lock.isLocked())
    return;
  s = Morph::clampPosition(s);
  const bool newPlan = _planVersion != _appliedVersion;
  if (!newPlan && s == _appliedPosition && !refresh)
    return;
  const bool wasActive = _appliedPosition >= 0.0;
  _appliedVersion = _planVersion;
  if (!_planActive) {
    // A and B are the same, so the tree and the engine already agree, unless
    // they have just become the same (A copied to B or the reverse).
    _appliedPosition = -1.0;
    if (!wasActive)
      return;
  } else {
    _appliedPosition = s;
  }

  constexpr int N = NetworkSettings::N;
  const NetworkSettings now = _plan.at(s);
  const double root = _engine.getNodeFrequency(0);
  const double rootFreq = root > 0.0 ? root : 1.0;
  for (int i = 1; i < N; ++i)
    if (now.nodes[i].exists)
      _engine.setNodeFrequency(static_cast<unsigned>(i),
                               rootFreq * now.nodes[i].freq, false);
  // After the frequencies, which the engine's weights and delays depend on.
  for (int i = 0; i < N; ++i) {
    const NodeSettings& n = now.nodes[i];
    if (!n.exists) {
      _appliedSynch[i] = -1;
      continue;
    }
    const unsigned id = static_cast<unsigned>(i);
    for (int from = 0; from < N; ++from) {
      const ConnectionSettings& c = now.conns[i][from];
      if (!c.exists)
        continue;
      _engine.setConnection(static_cast<unsigned>(from), id, c.weight);
      _engine.setConnectionPhaseOffset(static_cast<unsigned>(from), id,
                                       c.phase);
    }
    // A node that never had an offset must not get one of 0 (see rebuild()).
    if (n.phase > 0.0 || _engine.getNodePhaseOffset(id) > 0.0)
      _engine.setNodePhaseOffset(id, n.phase);
    _engine.setNodeSelfNoise(id, n.noise);
    if (i != NetworkState::kRootNodeId)
      _engine.setQuantiseAmount(id, static_cast<float>(n.quantAmount));
    // Setting the mode restarts "sync once", so only when it changes.
    if (_appliedSynch[i] != n.synchMode) {
      _appliedSynch[i] = n.synchMode;
      _engine.setNodeSynchMode(id,
                               static_cast<MatsuNode::synchMode>(n.synchMode));
    }
  }
}

// private helpers -------------------------------------------------------------
int NetworkController::nextFreeNodeId() const {
  for (int id = 1; id < NetworkState::kMaxNodes; ++id)
    if (!NetworkState::getNode(_network, id).isValid())
      return id;
  return -1;
}

juce::Point<float> NetworkController::nodePosition(int nodeId) const {
  juce::ValueTree n = NetworkState::getNode(_network, nodeId);
  if (!n.isValid())
    return {};
  return {static_cast<float>(n.getProperty(NetworkState::Props::positionX)),
          static_cast<float>(n.getProperty(NetworkState::Props::positionY))};
}

void NetworkController::setNodePosition(int nodeId, juce::Point<float> pos) {
  juce::ValueTree n = NetworkState::getNode(_network, nodeId);
  if (!n.isValid())
    return;
  n.setProperty(NetworkState::Props::positionX, pos.getX(), nullptr);
  n.setProperty(NetworkState::Props::positionY, pos.getY(), nullptr);
}

double NetworkController::getConnectionScaleFactor(int from, int to) const {
  juce::ValueTree target = NetworkState::getNode(_network, to);
  if (!target.isValid())
    return 0.0;
  juce::ValueTree conn =
      target.getChildWithProperty(NetworkState::Props::sourceId, from);
  if (!conn.isValid())
    return 0.0;
  return static_cast<double>(
      conn.getProperty(NetworkState::Props::scaleFactor));
}

void NetworkController::recomputeConnectionWeight(int from, int to) {
  juce::ValueTree target = NetworkState::getNode(_network, to);
  if (!target.isValid())
    return;
  juce::ValueTree conn =
      target.getChildWithProperty(NetworkState::Props::sourceId, from);
  if (!conn.isValid())
    return;
  const double scale = getConnectionScaleFactor(from, to);
  const double weight = calcWeight(from, to, scale);
  conn.setProperty(NetworkState::Props::weight, weight, nullptr);
  _engine.setConnection(from, to, weight);
}

void NetworkController::setNodeParameterDefaults(juce::ValueTree node) {
  node.setProperty(NetworkState::Props::noise, 0.0, nullptr);
  node.setProperty(NetworkState::Props::phaseOffset, 0.0, nullptr);
  node.setProperty(NetworkState::Props::synchMode, 0, nullptr);  // free
  node.setProperty(NetworkState::Props::quantGrid, 0, nullptr);  // unQuantised
  node.setProperty(NetworkState::Props::quantMultiple, 8.0, nullptr);
  node.setProperty(NetworkState::Props::quantOffset, 0.0, nullptr);
  node.setProperty(NetworkState::Props::quantAmount, 1.0, nullptr);
  // New nodes play freely until the user picks a grid or "Host".
  node.setProperty(NetworkState::Props::gridFollowHost, false, nullptr);

  const int id = static_cast<int>(node.getProperty(NetworkState::Props::id));
  node.setProperty(NetworkState::Props::volume,
                   static_cast<double>(_config.newNodeVolumeInit), nullptr);
  node.setProperty(NetworkState::Props::midiNote, _config.midiTriggerNote + id,
                   nullptr);
  node.setProperty(NetworkState::Props::muted, false, nullptr);
}

void NetworkController::applyNodeQuantiserToEngine(int nodeId) {
  if (nodeId == NetworkState::kRootNodeId)
    return;
  juce::ValueTree node = NetworkState::getNode(_network, nodeId);
  if (!node.isValid())
    return;
  _engine.setNodeQuantiser_Grid(
      static_cast<unsigned>(nodeId),
      static_cast<MatsuokaEngine::gridType>(
          static_cast<int>(node.getProperty(NetworkState::Props::quantGrid))));
  _engine.setNodeQuantiser_Multiple(
      static_cast<unsigned>(nodeId),
      static_cast<float>(node.getProperty(NetworkState::Props::quantMultiple)));
  _engine.setNodeQuantiser_Offset(
      static_cast<unsigned>(nodeId),
      static_cast<float>(node.getProperty(NetworkState::Props::quantOffset)));
  _engine.setQuantiseAmount(
      static_cast<unsigned>(nodeId),
      static_cast<float>(node.getProperty(NetworkState::Props::quantAmount)));
}

void NetworkController::resetNodeQuantiserToDefaults(int nodeId) {
  if (nodeId == NetworkState::kRootNodeId)
    return;
  _engine.setNodeQuantiser_Grid(static_cast<unsigned>(nodeId),
                                MatsuokaEngine::gridType::unQuantised);
  _engine.setNodeQuantiser_Multiple(static_cast<unsigned>(nodeId), 8.0f);
  _engine.setNodeQuantiser_Offset(static_cast<unsigned>(nodeId), 0.0f);
  _engine.setQuantiseAmount(static_cast<unsigned>(nodeId), 1.0f);
}

void NetworkController::publishMixerSnapshot() {
  // Disable every slot, then republish only the nodes that exist.
  for (int id = 0; id < NetworkState::kMaxNodes; ++id)
    _mixerSnapshot.setEnabled(id, false);

  const bool anySolo = !_soloedNodes.empty();
  NetworkState::forEachNode(_network, [&](juce::ValueTree n) {
    const int id = static_cast<int>(n.getProperty(NetworkState::Props::id));
    const bool muted =
        static_cast<bool>(n.getProperty(NetworkState::Props::muted));
    const bool soloed = _soloedNodes.count(id) != 0;
    const bool enabled = !muted && (!anySolo || soloed);

    _mixerSnapshot.setNote(
        id, static_cast<int>(n.getProperty(NetworkState::Props::midiNote)));
    _mixerSnapshot.setGain(
        id, static_cast<float>(n.getProperty(NetworkState::Props::volume)));
    _mixerSnapshot.setEnabled(id, enabled);
  });

  notifyNetworkChanged();
}

void NetworkController::setOnNetworkChanged(std::function<void()> callback) {
  _onNetworkChanged = std::move(callback);
}

void NetworkController::notifyNetworkChanged() {
  if (_onNetworkChanged)
    _onNetworkChanged();
}

juce::Point<float> NetworkController::positionNewNode(int parentId) {
  return getNodeCount() == 1 ? positionFirstNewNode(parentId)
                             : positionOtherNewNode(parentId);
}

juce::Point<float> NetworkController::positionFirstNewNode(int parentId) {
  juce::Point<float> parent = nodePosition(parentId);
  juce::Point<float> attempt =
      parent + juce::Point<float>(0.0f, _config.nodeSpawnDistance);
  for (int i = 0; i < 4; ++i) {
    if (isLocationFree(attempt))
      return attempt;
    attempt = rotate(attempt, parent, kPi / 2.0);
  }
  throw std::runtime_error("could not find free position for node");
}

juce::Point<float> NetworkController::positionOtherNewNode(int parentId) {
  juce::Point<float> parent = nodePosition(parentId);
  juce::Point<float> origin = nodePosition(NetworkState::kRootNodeId);
  double parentAngle =
      std::atan2(parent.getY() - origin.getY(), parent.getX() - origin.getX());
  double distance = _config.nodeSpawnDistance;

  juce::Point<float> attempt =
      parent + juce::Point<float>(0.0f, static_cast<float>(distance));
  attempt = rotate(attempt, parent, parentAngle);
  if (isLocationFree(attempt))
    return attempt;

  double rotateAngle = _config.nodeSpawnDistance / distance;
  double rotateOffset = 0.0;
  while (distance < 1.0) {
    unsigned rotateTries = static_cast<unsigned>(kPi / rotateAngle);
    juce::Point<float> fwd = attempt;
    juce::Point<float> back = rotate(fwd, parent, -rotateAngle);
    while (rotateTries-- > 0) {
      fwd = rotate(fwd, parent, rotateAngle);
      if (isLocationFree(fwd))
        return fwd;
      back = rotate(back, parent, -rotateAngle);
      if (isLocationFree(back))
        return back;
    }
    distance += _config.nodeSpawnDistance;
    rotateAngle = _config.nodeSpawnDistance / distance;
    rotateOffset = rotateAngle / 2.0;
    juce::Point<float> raw =
        parent + juce::Point<float>(0.0f, static_cast<float>(distance));
    attempt = rotate(raw, parent, rotateOffset + parentAngle);
    if (isLocationFree(attempt))
      return attempt;
  }
  throw std::runtime_error("could not find free position for node");
}

bool NetworkController::isLocationFree(juce::Point<float> pos) const {
  return isNodeAtPoint(pos) == -1;
}

}  // namespace neurythmic
