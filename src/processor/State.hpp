#pragma once

#include <string>
#include <vector>

#include "juce_core/juce_core.h"

namespace mitmegy
{

struct PluginSnapshot
{
  juce::String identifier_string;
  juce::MemoryBlock instance_state;
  bool bypassed = false;
}; // PluginSnapshot

struct State
{
inline static const size_t VERSION = 0;
size_t version = VERSION;

std::string audio_device;
std::vector<PluginSnapshot> plugin_chain;
std::vector<std::string> plugin_search_paths;

bool serialize(juce::OutputStream& os) const;
bool deserialize(juce::InputStream& is);

}; // State

} // namespace mitmegy
