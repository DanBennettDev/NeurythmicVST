#include "../include/Neurythmic/NetworkMorph.h"

#include <algorithm>
#include <cmath>

namespace neurythmic {

namespace {
constexpr int N = NetworkSettings::N;

bool same(const NodeSettings& p, const NodeSettings& q) {
  return p.exists == q.exists && p.x == q.x && p.y == q.y && p.freq == q.freq &&
         p.phase == q.phase && p.noise == q.noise &&
         p.quantAmount == q.quantAmount && p.synchMode == q.synchMode;
}

bool same(const ConnectionSettings& p, const ConnectionSettings& q) {
  return p.exists == q.exists && p.scale == q.scale && p.weight == q.weight &&
         p.phase == q.phase;
}

double lerp(double p, double q, double s) {
  return p == q ? p : p + s * (q - p);
}

double lerpPhase(double p, double q, double s) {
  return p == q ? p : Morph::wrapPhase(p + s * Morph::phaseDifference(p, q));
}

void setIfChanged(juce::ValueTree& t, const juce::Identifier& id, double v) {
  if (!t.hasProperty(id) || static_cast<double>(t.getProperty(id)) != v)
    t.setProperty(id, v, nullptr);
}

double number(const juce::ValueTree& t,
              const juce::Identifier& id,
              double fallback,
              double lo,
              double hi) {
  const double v = static_cast<double>(t.getProperty(id, fallback));
  return std::isfinite(v) ? std::clamp(v, lo, hi) : fallback;
}

int validId(const juce::ValueTree& t, const juce::Identifier& id) {
  const int v = static_cast<int>(t.getProperty(id, -1));
  return v >= 0 && v < N ? v : -1;
}
}  // namespace

double DistanceRule::weight(const NodeSettings& a,
                            const NodeSettings& b,
                            double scale) const {
  // Positions are floats in the network view: keep its precision.
  const double d = std::max(
      0.0, std::hypot(static_cast<float>(b.x) - static_cast<float>(a.x),
                      static_cast<float>(b.y) - static_cast<float>(a.y)) -
               start);
  return scale * std::pow(1.0 - (d > limit ? 1.0 : d / limit), exponent);
}

bool NetworkMorph::differs() const {
  for (int to = 0; to < N; ++to) {
    if (!same(a.nodes[to], b.nodes[to]))
      return true;
    for (int from = 0; from < N; ++from)
      if (!same(a.conns[to][from], b.conns[to][from]))
        return true;
  }
  return false;
}

NetworkSettings NetworkMorph::at(double s) const {
  s = Morph::clampPosition(s);
  if (s <= 0.0)
    return a;
  if (s >= 1.0)
    return b;

  NetworkSettings r = a;
  for (int i = 0; i < N; ++i) {
    const NodeSettings &p = a.nodes[i], &q = b.nodes[i];
    NodeSettings& n = r.nodes[i];
    n.x = lerp(p.x, q.x, s);
    n.y = lerp(p.y, q.y, s);
    n.freq = lerp(p.freq, q.freq, s);
    n.phase = lerpPhase(p.phase, q.phase, s);
    n.noise = lerp(p.noise, q.noise, s);
    n.quantAmount = lerp(p.quantAmount, q.quantAmount, s);
    n.synchMode = s < 0.5 ? p.synchMode : q.synchMode;
  }
  auto moved = [this](int i) {
    return a.nodes[i].x != b.nodes[i].x || a.nodes[i].y != b.nodes[i].y;
  };
  for (int to = 0; to < N; ++to)
    for (int from = 0; from < N; ++from) {
      const ConnectionSettings &p = a.conns[to][from], &q = b.conns[to][from];
      ConnectionSettings& c = r.conns[to][from];
      if (!c.exists)
        continue;
      c.scale = lerp(p.scale, q.scale, s);
      c.phase = lerpPhase(p.phase, q.phase, s);
      // As when the user drags the nodes: the weight follows from the distance.
      c.weight = moved(from) || moved(to) || p.scale != q.scale
                     ? rule.weight(r.nodes[from], r.nodes[to], c.scale)
                     : lerp(p.weight, q.weight, s);
    }
  return r;
}

namespace Morph {

double clampPosition(double s) {
  if (!(s > kEndTolerance))
    return 0.0;
  return s < 1.0 - kEndTolerance ? s : 1.0;
}

double phaseDifference(double from, double to) {
  double d = to - from;
  if (d > 0.5)
    d -= 1.0;
  else if (d < -0.5)
    d += 1.0;
  return d;
}

double wrapPhase(double phase) {
  if (phase < 0.0)
    return phase + 1.0;
  return phase > 1.0 ? phase - 1.0 : phase;
}

NetworkSettings readSettings(const juce::ValueTree& network) {
  using namespace NetworkState;
  NetworkSettings r;
  forEachNode(network, [&](juce::ValueTree t) {
    const int id = validId(t, Props::id);
    if (id < 0)
      return;
    NodeSettings& n = r.nodes[id];
    n.exists = true;
    n.x = static_cast<double>(t.getProperty(Props::positionX));
    n.y = static_cast<double>(t.getProperty(Props::positionY));
    // The root's own frequency is the tempo, which is not part of A or B.
    n.freq = id == kRootNodeId
                 ? 1.0
                 : static_cast<double>(t.getProperty(Props::freq));
    n.phase = static_cast<double>(t.getProperty(Props::phaseOffset));
    n.noise = static_cast<double>(t.getProperty(Props::noise));
    n.quantAmount = static_cast<double>(t.getProperty(Props::quantAmount, 1.0));
    n.synchMode = static_cast<int>(t.getProperty(Props::synchMode));
    forEachConnection(t, [&](juce::ValueTree u) {
      const int from = validId(u, Props::sourceId);
      if (from < 0)
        return;
      ConnectionSettings& c = r.conns[id][from];
      c.exists = true;
      c.scale = static_cast<double>(u.getProperty(Props::scaleFactor, 1.0));
      c.weight = static_cast<double>(u.getProperty(Props::weight));
      c.phase = static_cast<double>(u.getProperty(Props::phase));
    });
  });
  return r;
}

void writeSettings(juce::ValueTree network, const NetworkSettings& settings) {
  using namespace NetworkState;
  forEachNode(network, [&](juce::ValueTree t) {
    const int id = validId(t, Props::id);
    if (id < 0 || !settings.nodes[id].exists)
      return;
    const NodeSettings& n = settings.nodes[id];
    setIfChanged(t, Props::positionX, n.x);
    setIfChanged(t, Props::positionY, n.y);
    if (id != kRootNodeId)
      setIfChanged(t, Props::freq, n.freq);
    setIfChanged(t, Props::phaseOffset, n.phase);
    setIfChanged(t, Props::noise, n.noise);
    setIfChanged(t, Props::quantAmount, n.quantAmount);
    if (static_cast<int>(t.getProperty(Props::synchMode)) != n.synchMode)
      t.setProperty(Props::synchMode, n.synchMode, nullptr);
    forEachConnection(t, [&](juce::ValueTree u) {
      const int from = validId(u, Props::sourceId);
      if (from < 0 || !settings.conns[id][from].exists)
        return;
      const ConnectionSettings& c = settings.conns[id][from];
      setIfChanged(u, Props::scaleFactor, c.scale);
      setIfChanged(u, Props::weight, c.weight);
      setIfChanged(u, Props::phase, c.phase);
    });
  });
}

juce::ValueTree toTree(const NetworkSettings& settings, const char* type) {
  using namespace NetworkState;
  juce::ValueTree state{juce::Identifier(type)};
  for (int id = 0; id < N; ++id) {
    const NodeSettings& n = settings.nodes[id];
    if (!n.exists)
      continue;
    juce::ValueTree t(IDs::NODE);
    t.setProperty(Props::id, id, nullptr);
    t.setProperty(Props::positionX, n.x, nullptr);
    t.setProperty(Props::positionY, n.y, nullptr);
    if (id != kRootNodeId)
      t.setProperty(Props::freq, n.freq, nullptr);
    t.setProperty(Props::phaseOffset, n.phase, nullptr);
    t.setProperty(Props::noise, n.noise, nullptr);
    t.setProperty(Props::synchMode, n.synchMode, nullptr);
    t.setProperty(Props::quantAmount, n.quantAmount, nullptr);
    for (int from = 0; from < N; ++from) {
      const ConnectionSettings& c = settings.conns[id][from];
      if (!c.exists)
        continue;
      juce::ValueTree u(IDs::CONNECTION);
      u.setProperty(Props::sourceId, from, nullptr);
      u.setProperty(Props::weight, c.weight, nullptr);
      u.setProperty(Props::phase, c.phase, nullptr);
      u.setProperty(Props::scaleFactor, c.scale, nullptr);
      t.appendChild(u, nullptr);
    }
    state.appendChild(t, nullptr);
  }
  return state;
}

NetworkSettings fromTree(const juce::ValueTree& state,
                         const NetworkSettings& reference) {
  using namespace NetworkState;
  NetworkSettings r = reference;
  forEachNode(state, [&](juce::ValueTree t) {
    const int id = validId(t, Props::id);
    if (id < 0 || !r.nodes[id].exists)
      return;
    NodeSettings& n = r.nodes[id];
    n.x = number(t, Props::positionX, n.x, -10.0, 10.0);
    n.y = number(t, Props::positionY, n.y, -10.0, 10.0);
    if (id != kRootNodeId)
      n.freq = number(t, Props::freq, n.freq, 0.01, 100.0);
    n.phase = number(t, Props::phaseOffset, n.phase, 0.0, 1.0);
    n.noise = number(t, Props::noise, n.noise, 0.0, 1.0);
    n.quantAmount = number(t, Props::quantAmount, n.quantAmount, 0.0, 1.0);
    n.synchMode = std::clamp(
        static_cast<int>(t.getProperty(Props::synchMode, n.synchMode)), 0, 2);
    forEachConnection(t, [&](juce::ValueTree u) {
      const int from = validId(u, Props::sourceId);
      if (from < 0 || !r.conns[id][from].exists)
        return;
      ConnectionSettings& c = r.conns[id][from];
      c.scale = number(u, Props::scaleFactor, c.scale, 0.0, 1000.0);
      c.weight = number(u, Props::weight, c.weight, 0.0, 1000.0);
      c.phase = number(u, Props::phase, c.phase, 0.0, 1.0);
    });
  });
  return r;
}

}  // namespace Morph
}  // namespace neurythmic
