#include "State.hpp"

#include "juce_data_structures/juce_data_structures.h"

#include <limits>
#include <utility>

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
id identifier = "identifier";
id plugin_state = "plugin_state";
id plugin_bypassed = "plugin_bypassed";

} // namespace prop

namespace
{

juce::ValueTree writePluginSnapshot(const mitmegy::PluginSnapshot& snapshot)
{
  juce::ValueTree plugin(tag::PluginInstance);
  plugin.setProperty(prop::identifier, snapshot.identifier_string, nullptr);
  plugin.setProperty(prop::plugin_state, snapshot.instance_state, nullptr);
  plugin.setProperty(prop::plugin_bypassed, snapshot.bypassed, nullptr);
  return plugin;
}

bool readPluginSnapshot(const juce::ValueTree& vt, mitmegy::PluginSnapshot& snapshot)
{
  if(vt.getType() != tag::PluginInstance)
    return false;

  const auto identifier = vt.getProperty(prop::identifier);
  const auto plugin_state = vt.getProperty(prop::plugin_state);
  const auto bypassed = vt.getProperty(prop::plugin_bypassed);
  const auto* data = plugin_state.getBinaryData();

  if(!identifier.isString() || identifier.toString().isEmpty()
     || !data || !bypassed.isBool()
     || data->getSize() > static_cast<size_t>((std::numeric_limits<int>::max)()))
    return false;

  snapshot.identifier_string = identifier.toString();
  snapshot.instance_state = *data;
  snapshot.bypassed = (bool)bypassed;

  return true;
}

} // namespace

namespace mitmegy
{

bool State::serialize(juce::OutputStream& os) const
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
    search_paths.addChild(path_node, -1, nullptr);
  }
  root.addChild(search_paths, -1, nullptr);

  // ValueTree::writeToStream does not report write failures.
  juce::MemoryOutputStream buffer;
  root.writeToStream(buffer);
  return os.write(buffer.getData(), buffer.getDataSize());
}

bool State::deserialize(juce::InputStream& is)
{
  const auto root = juce::ValueTree::readFromStream(is);
  if(!root.isValid() || root.getType() != tag::AppState)
    return false;

  const auto serialized_version = root.getProperty(prop::version);
  if(!serialized_version.isInt() || (int)serialized_version != (int)VERSION)
    return false;

  State restored;

  const auto audioDevice = root.getChildWithName(tag::AudioDevice);
  if(!audioDevice.isValid())
    return false;

  const auto device_id = audioDevice.getProperty(prop::audio_device_id);
  if(!device_id.isString() || device_id.toString().isEmpty())
    return false;

  restored.audio_device = device_id.toString().toStdString();

  const auto pluginChain = root.getChildWithName(tag::PluginChain);
  if(!pluginChain.isValid())
    return false;

  restored.plugin_chain.reserve(pluginChain.getNumChildren());
  for(const auto node : pluginChain)
  {
    PluginSnapshot snapshot;
    if(!readPluginSnapshot(node, snapshot))
      return false;

    restored.plugin_chain.push_back(std::move(snapshot));
  }

  const auto searchPaths = root.getChildWithName(tag::PluginSearchPaths);
  if(!searchPaths.isValid())
    return false;

  restored.plugin_search_paths.reserve(searchPaths.getNumChildren());
  for(const auto node : searchPaths)
  {
    const auto path = node.getProperty(prop::path);
    if(node.getType() != tag::Path || !path.isString())
      return false;

    restored.plugin_search_paths.push_back(path.toString().toStdString());
  }

  *this = std::move(restored);
  return true;
}

} // namespace mitmegy
