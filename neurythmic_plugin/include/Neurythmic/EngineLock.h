#pragma once

#include <juce_core/juce_core.h>

namespace neurythmic {

// Lets edits and audio blocks take turns on the engine: adding, removing or
// loading reallocates what a step reads. An edit that waits gets the next turn.
// With a plain lock, a host that renders faster than real time asks for it
// again so soon after each block that an edit could wait for the whole render.
//
// Never hold it while the host is notified: the host may be holding a lock of
// its own that the audio thread needs.
class EngineLock {
public:
  // For an edit: juce::GenericScopedLock<EngineLock>.
  void enter() const noexcept {
    _gate.enter();
    _engine.enter();
  }
  void exit() const noexcept {
    _engine.exit();
    _gate.exit();
  }
  bool tryEnter() const noexcept {
    if (!_gate.tryEnter())
      return false;
    if (_engine.tryEnter())
      return true;
    _gate.exit();
    return false;
  }

  using ScopedEdit = juce::GenericScopedLock<EngineLock>;

  // For an audio block: passes the gate without keeping it, so that an edit can
  // wait there for the end of the block.
  class ScopedBlock {
  public:
    explicit ScopedBlock(const EngineLock& lock) noexcept : _lock(lock) {
      _lock._gate.enter();
      _lock._engine.enter();
      _lock._gate.exit();
    }
    ~ScopedBlock() noexcept { _lock._engine.exit(); }

  private:
    const EngineLock& _lock;
    JUCE_DECLARE_NON_COPYABLE(ScopedBlock)
  };

private:
  juce::CriticalSection _gate;
  juce::CriticalSection _engine;
};

}  // namespace neurythmic
