#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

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

  // processBlock does the actual switch for all three
  void add(int index, std::unique_ptr<juce::AudioPluginInstance>&& plugin);
  void remove(PluginID id);
  void move(PluginID id, size_t index);

  std::size_t size() const noexcept;
  std::shared_ptr<Plugin> plugin_at(size_t index);
  std::shared_ptr<const Plugin> plugin_at(size_t index) const;
  std::shared_ptr<Plugin> plugin_id(const PluginID& id);
  std::shared_ptr<const Plugin> plugin_id(const PluginID& id) const;

  std::vector<std::shared_ptr<Plugin>> getChain(){ return *live_; }
  void swap_all(std::vector<std::shared_ptr<Plugin>> new_chain);

private:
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
