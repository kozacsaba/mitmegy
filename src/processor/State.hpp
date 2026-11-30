#pragma once

#include <mutex>
#include <string>
#include <vector>

#include "juce_core/juce_core.h"

namespace mitmegy
{

struct PluginSnapshot
{
  size_t runtime_id;
  juce::String identifier_string;
  juce::MemoryBlock instance_state;
  bool bypassed;
}; // PluginSnapshot

struct State
{
inline static const size_t VERSION = 0;
size_t version = VERSION;

std::string audio_device;
std::vector<PluginSnapshot> plugin_chain;
std::vector<std::string> plugin_search_paths;

std::mutex mut;

bool serialize(juce::OutputStream& os) const noexcept;
bool deserialize(juce::InputStream& is);

}; // State

} // namespace mitmegy
