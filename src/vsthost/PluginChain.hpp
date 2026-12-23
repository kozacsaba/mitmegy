#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include <atomic>
#include <cstddef>
#include <memory>
#include <vector>
#include <functional>

namespace mitmegy
{

class PluginChain
{
public:
  struct Plugin;
  using PluginID = size_t;

  enum class SwitchState
  {
    idle,       // audio thread must not touch
    pending,    // safe to begin switch or abort
    in_progress // worker thread does not touch
  }; // SwitchState

  PluginChain();
  ~PluginChain();

  PluginChain(PluginChain&&) = delete;
  PluginChain(const PluginChain&) = delete;
  PluginChain& operator=(PluginChain&&) = delete;
  PluginChain& operator=(const PluginChain&&) = delete;

  // DO NOT CALL LIVE. Stop the processing, configure, and start it again. 
  void configure(double sampleRate, int maxBlockSize);
  void processBlock(juce::AudioBuffer<float>& buffer);

  // Set before starting audio. The notifier wakes the audio thread.
  void setSwitchNotifier(std::function<void()> notifier);

  // Audio thread only, at a safe point between processing blocks.
  void applyPendingSwitch() noexcept;

  // Serialized worker thread only. The audio thread performs the actual switch.
  void add(int index, std::unique_ptr<juce::AudioPluginInstance>&& plugin);
  void remove(PluginID id);
  void move(PluginID id, size_t index);

  std::size_t size() const noexcept;
  std::shared_ptr<Plugin> plugin_at(size_t index);
  std::shared_ptr<const Plugin> plugin_at(size_t index) const;
  std::shared_ptr<Plugin> plugin_id(const PluginID& id);
  std::shared_ptr<const Plugin> plugin_id(const PluginID& id) const;

  std::vector<std::shared_ptr<Plugin>> getChain(){ return *live_; }
  // All plugins in new_chain must already be prepared for the current format.
  void swap_all(std::vector<std::shared_ptr<Plugin>> new_chain);

  // Only when the audio thread is stopped. The new plugins must already be
  // prepared for the supplied format.
  void swap_all_offline(std::vector<std::shared_ptr<Plugin>> new_chain,
                        double sampleRate, int maxBlockSize);

private:
  void commitStagedChain();

  std::function<void()> switch_notifier_;
  juce::MidiBuffer midi_{};
  double sampleRate_ = 0.0;
  int maxBlockSize_ = 0;

  std::atomic<SwitchState> switch_request_ = SwitchState::idle;
  using Chain = std::vector<std::shared_ptr<Plugin>>;

  Chain chain_a_;
  Chain chain_b_;

  std::atomic<Chain*> live_;
  std::atomic<Chain*> stage_;

}; // PluginChain

class PluginChain::Plugin
{
public:
  Plugin (std::unique_ptr<juce::AudioPluginInstance>&& instance,
          double sampleRate, int maxBlockSize);
  ~Plugin();

  std::unique_ptr<juce::AudioPluginInstance> instance_;
  const PluginID runtime_id_;
  const std::string display_name_;
  const juce::String IdentifierString_; // used for creating the same plugin in another session
  std::atomic<bool> bypassed_ = true;

  std::function<void()> beforeDestruction_; // this is for closing gui

private:
  inline static PluginID global_id_ = 0;
}; // Plugin

} // namespace mitmegy
