// Loading, adding and deleting while another thread plays.
#include <gtest/gtest.h>

#include <atomic>
#include <thread>

#include <juce_audio_processors/juce_audio_processors.h>

#include "Neurythmic/Neurythmic.h"

TEST(EditWhilePlaying, LoadsAndEditsDoNotDisturbTheAudioThread) {
  neurythmic::FakeTempoSource tempo;
  neurythmic::PluginProcessor p;
  tempo.info.hasHost = tempo.info.isPlaying = tempo.info.hasPpq = true;
  tempo.info.bpm = 120.0;
  p.setTempoSource(&tempo);
  p.setRateAndBufferSizeDetails(44100.0, 256);
  p.prepareToPlay(44100.0, 256);
  auto& c = p.getController();
  for (int i = 0; i < 8; ++i)
    c.createChild(i / 2);
  const auto preset = p.createStateTree();

  std::atomic<bool> stop{false};
  std::atomic<int> errors{0};
  std::thread audio([&] {
    juce::AudioBuffer<float> buffer(2, 256);
    for (long k = 0; !stop; ++k) {
      juce::MidiBuffer midi;
      tempo.info.ppqPosition = static_cast<double>(k) * 256 / 44100.0 * 2.0;
      try {
        p.processBlock(buffer, midi);
      } catch (const std::exception&) {
        ++errors;
      }
    }
  });
  for (int i = 0; i < 300; ++i) {
    p.restoreStateTree(preset.createCopy());
    const int id = c.createChild(1);
    c.addConnection(2, id);
    c.setNodeFrequencyMultiple(id, 0.5 + i % 4);
    c.setNodePhaseOffset(id, 0.9);
    c.deleteNode(id);
    juce::Thread::sleep(1);
  }
  stop = true;
  audio.join();
  EXPECT_EQ(errors.load(), 0);
}

TEST(EditWhilePlaying, ALoadedPresetDoesNotGetTheOldNetworksSliderSettings) {
  neurythmic::FakeTempoSource tempo;
  neurythmic::PluginProcessor p;
  tempo.info.hasHost = tempo.info.isPlaying = tempo.info.hasPpq = true;
  tempo.info.bpm = 120.0;
  p.setTempoSource(&tempo);
  p.setRateAndBufferSizeDetails(44100.0, 32);
  p.prepareToPlay(44100.0, 32);
  auto& c = p.getController();
  auto* slider = p.getAPVTS().getParameter("abMorph");
  const auto small = p.createStateTree();
  for (int i = 0; i < 12; ++i)
    c.createChild(0);
  slider->setValueNotifyingHost(1.0f);
  p.serviceMessageThread();
  for (int i = 1; i <= 12; ++i)
    c.setNodeSelfNoise(i, 0.5);
  const auto large = p.createStateTree();

  std::atomic<bool> stop{false};
  std::atomic<int> errors{0};
  std::thread audio([&] {
    juce::AudioBuffer<float> buffer(2, 32);
    for (long k = 0; !stop; ++k) {
      juce::MidiBuffer midi;
      tempo.info.ppqPosition = static_cast<double>(k) * 32 / 44100.0 * 2.0;
      try {
        p.processBlock(buffer, midi);
      } catch (const std::exception&) {
        ++errors;
      }
    }
  });
  for (int i = 0; i < 200; ++i) {
    p.restoreStateTree(large);
    juce::Thread::sleep(2);
    p.restoreStateTree(small);
    juce::Thread::sleep(1);
  }
  stop = true;
  audio.join();
  EXPECT_EQ(errors.load(), 0);
}

TEST(EditWhilePlaying, TheHostIsNotNotifiedWithTheEngineLocked) {
  // Otherwise a host that takes a lock of its own could block the audio thread.
  neurythmic::PluginProcessor p;
  auto& c = p.getController();
  int calls = 0;
  int locked = 0;
  c.setOnNetworkChanged([&] {
    ++calls;
    std::thread([&] {
      if (c.getEngineLock().tryEnter())
        c.getEngineLock().exit();
      else
        ++locked;
    }).join();
  });
  const int id = c.createChild(0);
  c.setNodeFrequency(id, 3.0, false);
  c.setNodeFrequencyMultiple(id, 3.0);
  c.setNodeQuantiseAmount(id, 0.5f);
  c.setNodeVolume(id, 0.5f);
  const auto state = p.createStateTree();
  c.deleteNode(id);
  p.restoreStateTree(state);
  c.clear();
  EXPECT_GE(calls, 7);
  EXPECT_EQ(locked, 0);
}
