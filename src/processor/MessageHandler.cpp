#include "MessageHandler.hpp"
#include "Engine.hpp"
#include "State.hpp"

#include "vsthost/PluginChain.hpp"
#include "vsthost/PluginRegistry.hpp"
#include "protocol/messages.hpp"

#ifndef WIN32_LEAN_AND_MEAN
  #define WIN32_LEAN_AND_MEAN
#endif

#ifndef NOMINMAX
  #define NOMINMAX
#endif

#include <windows.h>

#include <algorithm>
#include <stdexcept>
#include <type_traits>

static_assert(std::is_same_v<mitmegy::msg::plugin_runtime_id, mitmegy::PluginChain::PluginID>);
static_assert(std::is_same_v<mitmegy::msg::plugin_static_id, size_t>);

namespace
{

std::string narrow(std::wstring_view str)
{
  if (str.empty())
    return {};

  const int size = WideCharToMultiByte(
    CP_UTF8,
    0,
    str.data(),
    static_cast<int>(str.size()),
    nullptr,
    0,
    nullptr,
    nullptr);

  std::string result(size, '\0');

  WideCharToMultiByte(
    CP_UTF8,
    0,
    str.data(),
    static_cast<int>(str.size()),
    result.data(),
    size,
    nullptr,
    nullptr);

  return result;
}

std::wstring widen(std::string_view str)
{
  if (str.empty())
    return {};

  const int size = MultiByteToWideChar(
    CP_UTF8,
    0,
    str.data(),
    static_cast<int>(str.size()),
    nullptr,
    0);

  std::wstring result(size, L'\0');

  MultiByteToWideChar(
    CP_UTF8,
    0,
    str.data(),
    static_cast<int>(str.size()),
    result.data(),
    size);

  return result;
}

juce::File getAppDataDirectory()
{
  auto directory = juce::File::getSpecialLocation(
    juce::File::userApplicationDataDirectory
  ).getChildFile("WormHole");

  directory.createDirectory();
  return directory;
}

juce::File getScannedPluginListFile()
{
  return getAppDataDirectory().getChildFile("plugins.xml");
}

juce::File getStateSnapshotFile()
{
  return getAppDataDirectory().getChildFile("state.bin");
}

std::shared_ptr<mitmegy::PluginChain::Plugin>
  restorePlugin(std::unique_ptr<juce::AudioPluginInstance> instance,
                const mitmegy::PluginSnapshot& snapshot,
                double sample_rate, int block_size)
{
  auto plugin = std::make_shared<mitmegy::PluginChain::Plugin>
    (std::move(instance), sample_rate, block_size);

  plugin->bypassed_ = snapshot.bypassed;
  plugin->instance_->setStateInformation(
    snapshot.instance_state.getData(),
    static_cast<int>(snapshot.instance_state.getSize()));

  return plugin;
}

mitmegy::PluginSnapshot takeSnapshot(
  const std::shared_ptr<mitmegy::PluginChain::Plugin>& plugin)
{
  mitmegy::PluginSnapshot snapshot;
  snapshot.identifier_string = plugin->IdentifierString_;
  plugin->instance_->getStateInformation(snapshot.instance_state);
  snapshot.bypassed = plugin->bypassed_;

  return snapshot;
}

} // namespace

namespace mitmegy
{

MessageHandler::MessageHandler(Engine& engine, PluginChain& chain, PluginRegistry& registry, GuiManager& gui_manager)
  : engine_(engine)
  , chain_(chain)
  , registry_(registry)
  , gui_manager_(gui_manager)
  , server_(PIPENAME)
  , running_(false)
{}

MessageHandler::~MessageHandler()
{
  stop();
}

void MessageHandler::start()
{
  if(running_.exchange(true))
    return;

  thread_ = std::thread(&MessageHandler::worker, this);
}

void MessageHandler::stop()
{
  if(!running_.exchange(false))
    return;

  server_.cancel();
  { // lock connection
    std::scoped_lock lock(connection_mut_);
    if(connection_)
      connection_->cancel();
  } // lock connetionc

  if(thread_.joinable())
    thread_.join();
}

juce::StringArray MessageHandler::scanPlugins()
{
  const auto& failures = registry_.scan();

  const auto& scanned = registry_.plugins().getTypes();
  const size_t num_plugins = scanned.size();
  { // lock scanned plugins
    scannedPlugins_.clear();
    scannedPlugins_.reserve(num_plugins);
    for(size_t i = 0; i < num_plugins; i++)
      scannedPlugins_.emplace(global_plugin_id_++, scanned[i]);
  } // lock scanned plugins

  saveScannedPlugins();
  return failures;
}

bool MessageHandler::saveScannedPlugins() const
{
  std::unique_ptr<juce::XmlElement> xml = registry_.plugins().createXml();
  if(!xml) return false;
  juce::File output = getScannedPluginListFile();
  return xml->writeToFile(output, "");
}

bool MessageHandler::loadScannedPlugins()
{
  juce::File input = getScannedPluginListFile();
  if(!input.existsAsFile())
    return false;
  auto xml = juce::parseXML(input);
  if(!xml || !xml->hasTagName("KNOWNPLUGINS"))
    return false;

  registry_.loadPluginList(*xml);
  const auto& list = registry_.plugins();
  if(list.getNumTypes() == 0)
    return false;

  { // lock scanned plugins
    std::scoped_lock lock(scanned_plugins_mut_);
    scannedPlugins_.clear();
    global_plugin_id_ = 0;

    for(const auto& plugin : list.getTypes())
      scannedPlugins_.emplace(global_plugin_id_++, plugin);
  } // lock scanned plugins

  return true;
}

bool MessageHandler::saveLastSession()
{
  return saveSnapshot(getStateSnapshotFile());
}

bool MessageHandler::loadLastSession()
{
  const auto file = getStateSnapshotFile();
  // A first launch has no saved session and is not a restore failure.
  return !file.exists() || loadSnapshot(file);
}

bool MessageHandler::saveSnapshot(juce::File file)
{
  try
  {
    State state;
    const auto chain = chain_.getChain();
    state.plugin_chain.reserve(chain.size());
    for(const auto& plugin : chain)
      state.plugin_chain.push_back(takeSnapshot(plugin));

    state.audio_device = narrow(engine_.getActiveOutput().id);

    // Keep an existing snapshot intact if writing the replacement fails.
    juce::TemporaryFile temporary(file);
    {
      auto output = temporary.getFile().createOutputStream();
      if(!output || !output->openedOk())
        return false;

      if(!state.serialize(*output))
        return false;

      output->flush();
      if(output->getStatus().failed())
        return false;
    }

    return temporary.overwriteTargetFileWithTemporary();
  }
  catch(const std::exception& e)
  {
    log("Snapshot save failed: " + std::string(e.what()));
    return false;
  }
}

bool MessageHandler::loadSnapshot(juce::File file)
{
  try
  {
    auto input = file.createInputStream();
    if(!input || !input->openedOk())
      return false;

    State state;
    if(!state.deserialize(*input))
      return false;

    const auto device_id = widen(state.audio_device);
    const auto& endpoints = engine_.getEndpoints();
    if(std::none_of(endpoints.begin(), endpoints.end(), [&](const Endpoint& endpoint)
    {
      return endpoint.id == device_id;
    }))
    {
      log("Snapshot output device is unavailable");
      return false;
    }

    // Create available instances before modifying the active audio device or chain.
    // Keep indices aligned with the snapshot, leaving missing plugins empty.
    std::vector<std::unique_ptr<juce::AudioPluginInstance>> instances(state.plugin_chain.size());
    for(size_t i = 0; i < state.plugin_chain.size(); ++i)
    {
      const auto& plugin = state.plugin_chain[i];
      auto desc = registry_.plugins().getTypeForIdentifierString(plugin.identifier_string);
      if(!desc)
      {
        log("Skipping unavailable snapshot plugin: " + plugin.identifier_string.toStdString());
        continue;
      }

      try
      {
        instances[i] = registry_.createInstance(*desc);
      }
      catch(const std::runtime_error& e)
      {
        // The cached description may refer to a plugin that is no longer installed.
        log("Skipping snapshot plugin: " + plugin.identifier_string.toStdString()
            + " (" + e.what() + ")");
      }
    }

    std::unique_ptr<AudioEngine> replacement;
    if(engine_.getActiveOutput().id != device_id)
    {
      replacement = engine_.prepareDevice(device_id);
      if(!replacement)
        return false;
    }

    const auto sample_rate = replacement ? replacement->inputFormat().nSamplesPerSec
                                         : engine_.getInputFormat().nSamplesPerSec;
    const auto block_size = static_cast<int>(replacement ? replacement->maxBlockSize()
                                                         : engine_.maxBlockSize());

    std::vector<std::shared_ptr<PluginChain::Plugin>> restored_chain;
    restored_chain.reserve(state.plugin_chain.size());
    for(size_t i = 0; i < state.plugin_chain.size(); ++i)
    {
      if(!instances[i])
        continue;

      restored_chain.push_back(restorePlugin(
        std::move(instances[i]), state.plugin_chain[i], sample_rate, block_size));
    }

    if(replacement)
    {
      // The new engine and all plugins are prepared. Stop the old engine,
      // install the chain offline, then start the new engine if needed.
      engine_.activateDevice(std::move(replacement), [&]
      {
        chain_.swap_all_offline(std::move(restored_chain), sample_rate, block_size);
      });
    }
    else if(engine_.isRunning())
      chain_.swap_all(std::move(restored_chain));
    else
      chain_.swap_all_offline(std::move(restored_chain), sample_rate, block_size);

    return true;
  }
  catch(const std::exception& e)
  {
    log("Snapshot load failed: " + std::string(e.what()));
    return false;
  }
}

void MessageHandler::worker()
{
  ComScope com;
  if(!com.ok())
  {
    log("Could not initialize COM on the IPC thread");
    return;
  }

  std::vector<uint8_t> buffer;
  buffer.resize(4096);
  std::optional<size_t> bytes_received = 0;

  while(running_)
  {
    { // lock connection
      std::scoped_lock lock(connection_mut_);
      connection_ = server_.accept();
      if(!connection_)
        continue;
    } // lock connection

    while(running_ && (bytes_received = connection_->readSome(buffer)).has_value())
    {
      const size_t received = bytes_received.value();
      if(received == 0)
        continue;

      framer_.pushBytes({buffer.data(), received});

      std::optional<Frame> frame;
      while(running_ && (frame = framer_.getFrame()).has_value())
        processFrame(frame.value());
    }

    { // lock connection
      std::scoped_lock lock(connection_mut_);
      connection_ = std::nullopt;
    } // lock connection
  }
}

void MessageHandler::processFrame(const Frame& frame)
{
  size_t id = (size_t)(-1);

  try
  {
    if(frame.header.version != VERSION)
      throw std::runtime_error(
        "Version mismatch: " + std::to_string(frame.header.version)
        + " vs " + std::to_string(VERSION));

    const auto type = (msg::Type)(frame.header.msg_type);
    id = frame.header.id;

    switch(type)
    {
      case msg::Type::noop:
        handle_noop(id, frame.payload); break;
      case msg::Type::req_query:
        handle_query(id, frame.payload); break;
      case msg::Type::req_add_plugin:
        handle_add_plugin(id, frame.payload); break;
      case msg::Type::req_bypass_plugin:
        handle_bypass_plugin(id, frame.payload); break;
      case msg::Type::req_remove_plugin:
        handle_remove_plugin(id, frame.payload); break;
      case msg::Type::req_move_plugin:
        handle_move_plugin(id, frame.payload); break;
      case msg::Type::req_open_gui:
        handle_open_gui(id, frame.payload); break;
      case msg::Type::req_rescan:
        handle_rescan(id, frame.payload); break;
      case msg::Type::req_add_path:
        handle_add_path(id, frame.payload); break;
      case msg::Type::req_remove_path:
        handle_remove_path(id, frame.payload); break;
      case msg::Type::req_select_device:
        handle_select_device(id, frame.payload); break;
      case msg::Type::req_save_snapshot:
        handle_save_snapshot(id, frame.payload); break;
      case msg::Type::req_load_snapshot:
        handle_load_snapshot(id, frame.payload); break;
      default:
        sendError(id, "Unrecognized message type: " 
                      + std::to_string((size_t)type));
    }
  }
  catch(const std::exception& e)
  {
    log("Error in processing a frame: " + std::string(e.what()));
    sendError(id, e.what());
  }
}

void MessageHandler::log(const std::string& msg) const
{
  std::cout << msg << std::endl;
}

// MARK: Handlers

void MessageHandler::handle_noop(size_t id, const std::vector<uint8_t>& pl)
{
  (void) pl;
  sendSuccess(id);
}

void MessageHandler::handle_query(size_t id, const std::vector<uint8_t>& pl)
{
  using namespace msg;
  const Query request = from_bytes<Query>(pl);

  switch(request.subject)
  {
    case query_subject::active_chain:
    {
      const auto active_chain = chain_.getChain();

      ListChain response {};
      response.plugins.reserve(active_chain.size());
      for(const auto& plugin : active_chain)
      {
        plugin_runtime_desc desc;
        desc.id = plugin->runtime_id_;
        desc.display_name = plugin->display_name_;
        desc.bypassed = plugin->bypassed_;
        response.plugins.push_back(std::move(desc));
      }

      auto payload = to_bytes(response);
      sendMessage(std::move(payload), (size_t)Type::res_query_chain, id);
      break;
    }
    case query_subject::audio_devices:
    {
      const auto& endpoints = engine_.getEndpoints();

      ListDevices message {};
      message.devices.reserve(endpoints.size());
      for(const auto& ep : endpoints)
      {
        audio_device_desc device;
        device.id = narrow(ep.id);
        device.name = narrow(ep.name);
        message.devices.push_back(std::move(device));
      }

      auto payload = to_bytes(message);
      sendMessage(std::move(payload), (size_t)Type::res_query_devices, id);
      break;
    }
    case query_subject::plugin_list:
    {
      ListPlugins response {};
      response.plugins.reserve(scannedPlugins_.size());
      for(const auto& [static_id, desc] : scannedPlugins_)
      {
        plugin_full_desc full_desc;
        full_desc.id = static_id;
        full_desc.plugin_name = desc.name.toStdString();
        full_desc.category = desc.category.toStdString();
        full_desc.manufacturer = desc.manufacturerName.toStdString();
        response.plugins.push_back(std::move(full_desc));
      }

      auto payload = to_bytes(response);
      sendMessage(std::move(payload), (size_t)Type::res_query_plugins, id);
      break;
    }
    case query_subject::search_paths:
    {
      // TODO: search paths
      break;
    }
    case query_subject::null:
    default:
      sendError(id, "Invalid query subject: " 
                    + std::to_string((size_t)request.subject));
  }
}

void MessageHandler::handle_add_plugin(size_t id, const std::vector<uint8_t>& pl)
{
  using namespace msg;
  const AddPlugin request = from_bytes<AddPlugin>(pl);

  const plugin_static_id plugin_id = request.id;
  if(!scannedPlugins_.contains(plugin_id))
  {
    sendError(id, "No scanned plugin with static id " + std::to_string(plugin_id));
    return;
  }

  const juce::PluginDescription& desc = scannedPlugins_[plugin_id];
  std::unique_ptr<juce::AudioPluginInstance> instance = registry_.createInstance(desc);
  chain_.add(request.index, std::move(instance)); // throws on failure
  sendSuccess(id);
}

void MessageHandler::handle_bypass_plugin(size_t id, const std::vector<uint8_t>& pl)
{
  using namespace msg;
  const BypassPlugin request = from_bytes<BypassPlugin>(pl);

  auto ptr = chain_.plugin_id(request.id);
  if(ptr == nullptr)
  {
    sendError(id, "Plugin with given id does not exist");
    return;
  }

  ptr->bypassed_ = request.bypass;
  sendSuccess(id);
}

void MessageHandler::handle_remove_plugin(size_t id, const std::vector<uint8_t>& pl)
{
  using namespace msg;
  const RemovePlugin request = from_bytes<RemovePlugin>(pl);

  chain_.remove(request.id);
  sendSuccess(id);
}

void MessageHandler::handle_move_plugin(size_t id, const std::vector<uint8_t>& pl)
{
  using namespace msg;
  const MovePlugin request = from_bytes<MovePlugin>(pl);

  chain_.move(request.id, request.index);
  sendSuccess(id);
}

void MessageHandler::handle_open_gui(size_t id, const std::vector<uint8_t>& pl)
{
  using namespace msg;
  const OpenGui request = from_bytes<OpenGui>(pl);

  auto plugin = chain_.plugin_id(request.id);
  if(plugin == nullptr)
    throw std::runtime_error("Invalid plugin id");

  plugin->beforeDestruction_ = [gui_manager = &gui_manager_, plugin_ptr = plugin.get()]()
  { gui_manager->close(plugin_ptr); };
  
  gui_manager_.open(plugin.get());

  sendSuccess(id);
}

void MessageHandler::handle_rescan(size_t id, const std::vector<uint8_t>& pl)
{
  auto failures = scanPlugins();

  using namespace msg;
  FailedScans response;
  for(const auto& err_message : failures)
    response.plugins.push_back(err_message.toStdString());

  auto payload = to_bytes(response);
  sendMessage(std::move(payload), (size_t)Type::res_failed_plugins, id);
}

void MessageHandler::handle_add_path(size_t id, const std::vector<uint8_t>& pl)
{
  // TODO: no search paths just yet
}

void MessageHandler::handle_remove_path(size_t id, const std::vector<uint8_t>& pl)
{
  // TODO: no search paths just yet
}

void MessageHandler::handle_select_device(size_t id, const std::vector<uint8_t>& pl)
{
  using namespace msg;
  const SelectDevice request = from_bytes<SelectDevice>(pl);

  const auto& endpoints = engine_.getEndpoints();
  auto it = std::find_if(
    endpoints.begin(), endpoints.end(), 
    [&](const Endpoint& ep)
    {
      return request.id == narrow(ep.id);
    });

  if(it == endpoints.end())
  {
    sendError(id, "Device with id is not available");
    return;
  }

  if(engine_.getActiveOutput().id != it->id)
  {
    const auto sample_rate = engine_.getInputFormat().nSamplesPerSec;
    const auto block_size = engine_.maxBlockSize();

    if(!engine_.selectDevice(it->id, [&]
    {
      const auto new_sample_rate = engine_.getInputFormat().nSamplesPerSec;
      const auto new_block_size = engine_.maxBlockSize();
      if(new_sample_rate != sample_rate || new_block_size != block_size)
        chain_.configure(new_sample_rate, static_cast<int>(new_block_size));
    }))
    {
      sendError(id, "Could not select the audio device");
      return;
    }
  }

  sendSuccess(id);
}

void MessageHandler::handle_save_snapshot(size_t id, const std::vector<uint8_t>& pl)
{
  using namespace msg;
  const SaveSnapshot request = from_bytes<SaveSnapshot>(pl);

  const bool saved = saveSnapshot(juce::File(request.path));
  if(saved)
    sendSuccess(id);
  else
    sendError(id, "Snapshot could not be saved");
}

void MessageHandler::handle_load_snapshot(size_t id, const std::vector<uint8_t>& pl)
{
  using namespace msg;
  const LoadSnapshot request = from_bytes<LoadSnapshot>(pl);

  const bool loaded = loadSnapshot(juce::File(request.path));
  if(loaded)
    sendSuccess(id);
  else
    sendError(id, "Snapshot could not be restored");
}

void MessageHandler::sendError(size_t id, const std::string& msg)
{
  using namespace msg;
  Error response;
  response.message = msg;
  auto payload = msg::to_bytes(response);
  sendMessage(std::move(payload), (size_t)Type::res_error, id);
}

void MessageHandler::sendSuccess(size_t id)
{
  using namespace msg; 
  Completed response;
  auto payload = to_bytes(response);
  sendMessage(std::move(payload), (size_t)Type::res_completed, id);
}

void MessageHandler::sendMessage(std::vector<uint8_t>&& payload, size_t type, size_t id)
{
  Frame frame;
  frame.payload = std::move(payload);
  frame.header.id = id;
  frame.header.length = frame.payload.size();
  frame.header.msg_type = type;
  frame.header.version = VERSION;

  const auto packet = serializeFrame(frame);
  connection_->writeAll(packet);
}

} // namespace mitmegy
