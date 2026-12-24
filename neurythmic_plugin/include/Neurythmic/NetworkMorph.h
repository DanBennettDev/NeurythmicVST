#pragma once

#include <array>

#include <juce_data_structures/juce_data_structures.h>

#include "NetworkState.h"

/*
 * A/B slider. A preset holds two settings, A and B, of one network. They share
 * the nodes, the connections, the MIDI settings and the quantiser grids; every
 * other node and connection setting has a value in A and a value in B, and the
 * slider moves between the two.
 *
 * Plain fixed-size structs, so that the audio thread can work out the values
 * for a slider position without touching a ValueTree or allocating.
 */
namespace neurythmic {

struct NodeSettings {
  bool exists = false;
  double x = 0.0;
  double y = 0.0;
  double freq = 1.0;  // multiple of the root; always 1 for the root itself
  double phase = 0.0;
  double noise = 0.0;
  double quantAmount = 1.0;  // the menu shows this as Freedom (1 - amount)
  int synchMode = 0;
};

struct ConnectionSettings {
  bool exists = false;
  double scale = 1.0;   // the menu's Weight, before the distance rule
  double weight = 0.0;  // after the distance rule: what the engine gets
  double phase = 0.0;
};

struct NetworkSettings {
  static constexpr int N = NetworkState::kMaxNodes;
  std::array<NodeSettings, N> nodes;
  std::array<std::array<ConnectionSettings, N>, N> conns;  // [to][from]
};

// The rule that turns the distance between two nodes into a weight.
struct DistanceRule {
  double start = 0.0;
  double limit = 1.0;
  double exponent = 1.0;
  double weight(const NodeSettings& a,
                const NodeSettings& b,
                double scale) const;
};

struct NetworkMorph {
  NetworkSettings a;
  NetworkSettings b;
  DistanceRule rule;

  bool differs() const;
  // Settings at slider position s: exactly A at 0 and exactly B at 1.
  NetworkSettings at(double s) const;
};

namespace Morph {
// Positions this close to an end count as the end.
constexpr double kEndTolerance = 1e-4;
double clampPosition(double s);

// Shortest way round the cycle, since a phase of 1 is a whole cycle.
double phaseDifference(double from, double to);
double wrapPhase(double phase);

NetworkSettings readSettings(const juce::ValueTree& network);
// Writes only what differs; ignores nodes and connections not in the tree.
void writeSettings(juce::ValueTree network, const NetworkSettings& settings);

// <StateA>/<StateB> child of a preset, and back. `reference` supplies whatever
// the preset leaves out and decides which nodes and connections exist.
juce::ValueTree toTree(const NetworkSettings& settings, const char* type);
NetworkSettings fromTree(const juce::ValueTree& state,
                         const NetworkSettings& reference);
}  // namespace Morph

}  // namespace neurythmic
