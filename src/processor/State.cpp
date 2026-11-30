#include "State.hpp"

#include "juce_data_structures/juce_data_structures.h"

namespace tag
{
  using tag = juce::Identifier;

  tag AppState = "AppState";
  tag AudioDevice = "AudioDevice";

  tag PluginSearchPaths = "PluginSearchPaths";
  tag Path = "Path";

  tag PluginChain = "PluginChain";
  tag PluginInstance = "PluginInstance";
} // namespace tag

namespace prop
{
using id = juce::Identifier;

// AppState
id version = "version";

// AudioDevice
id audio_device_id = "audio_device_id";

// SearchPaths
id path = "path";

// Plugin
id runtime_id = "runtime_id";
id identifier = "identifier";
id plugin_state = "plugin_state";
id plugin_bypassed = "plugin_bypassed";

} // namespace prop

namespace
{

juce::ValueTree writePluginSnapshot(const mitmegy::PluginSnapshot& snapshot)
{
  juce::ValueTree plugin(tag::PluginInstance);
  plugin.setProperty(prop::runtime_id, (int)snapshot.runtime_id, nullptr);
  plugin.setProperty(prop::identifier, snapshot.identifier_string, nullptr);
  plugin.setProperty(prop::plugin_state, snapshot.instance_state, nullptr);
  plugin.setProperty(prop::plugin_bypassed, snapshot.bypassed, nullptr);
  return plugin;
}

mitmegy::PluginSnapshot readPluginSnapshot(juce::ValueTree vt)
{
  mitmegy::PluginSnapshot snapshot;
  snapshot.runtime_id = (int)vt.getProperty(prop::runtime_id);
  snapshot.identifier_string = vt.getProperty(prop::identifier);
  juce::var plugin_state = vt.getProperty(prop::plugin_state);
  if(auto* data = plugin_state.getBinaryData())
    snapshot.instance_state = *data;

  snapshot.bypassed = vt.getProperty(prop::plugin_bypassed);

  return snapshot;
}

} // namespace

namespace mitmegy
{

bool State::serialize(juce::OutputStream& os) const noexcept
{
  juce::ValueTree root(tag::AppState);
  root.setProperty(prop::version, (int)version, nullptr);

  juce::ValueTree audioDevice(tag::AudioDevice);
  audioDevice.setProperty(prop::audio_device_id, juce::String(audio_device), nullptr);
  root.addChild(audioDevice, -1, nullptr);

  juce::ValueTree pluginChain(tag::PluginChain);
  for(const auto& plugin : plugin_chain)
  {
    juce::ValueTree node = writePluginSnapshot(plugin);
    pluginChain.addChild(node, -1, nullptr);
  }
  root.addChild(pluginChain, -1, nullptr);

  juce::ValueTree search_paths(tag::PluginSearchPaths);
  for(const auto& str : plugin_search_paths)
  {
    juce::ValueTree path_node(tag::Path);
    path_node.setProperty(prop::path, juce::String(str), nullptr);
  }
  root.addChild(search_paths, -1, nullptr);

  root.writeToStream(os);
}

bool State::deserialize(juce::InputStream& is)
{
  auto root = juce::ValueTree::readFromStream(is);
  if(!root.isValid() || root.getType() != tag::AppState)
    return false;

  version = (int)root.getProperty(prop::version);

  auto audioDevice = root.getChildWithName(tag::AudioDevice);
  audio_device = audioDevice.getProperty(prop::audio_device_id).toString().toStdString();

  auto pluginChain = root.getChildWithName(tag::PluginChain);
  size_t num_plugins = pluginChain.getNumChildren();
  plugin_chain.reserve(num_plugins);
  for(const auto node : pluginChain)
  {
    if(node.getType() != tag::PluginInstance)
      continue;
    plugin_chain.push_back(readPluginSnapshot(node));
  }

  auto searchPaths = root.getChildWithName(tag::PluginSearchPaths);
  size_t num_search_paths = searchPaths.getNumChildren();
  plugin_search_paths.reserve(num_search_paths);
  for(const auto node : searchPaths)
    plugin_search_paths.push_back(node.getProperty(prop::path).toString().toStdString());

  return true;
}

} // namespace mitmegy
