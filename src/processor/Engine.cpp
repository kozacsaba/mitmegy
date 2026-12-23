#include "Engine.hpp"

#include <stdexcept>
#include <format>
#include <algorithm>
#include <cwctype>
#include <iostream>
#include <utility>

namespace
{

#define MITMEGY_WIDEN_IMPL(value) L##value
#define MITMEGY_WIDEN(value) MITMEGY_WIDEN_IMPL(value)

constexpr std::wstring_view kAudioSinkName =
  MITMEGY_WIDEN(MITMEGY_AUDIO_SINK_NAME);

bool containsInsensitive(std::wstring_view text, std::wstring_view substring)
{
  if (substring.empty())
    return true;

  return std::search(
    text.begin(), text.end(),
    substring.begin(), substring.end(),
    [](wchar_t lhs, wchar_t rhs)
    {
      return std::towlower(lhs) == std::towlower(rhs);
    }) != text.end();
}

bool isAudioSink(const mitmegy::Endpoint& endpoint)
{
  return containsInsensitive(endpoint.name, kAudioSinkName);
}

mitmegy::Endpoint* findAudioSink(std::vector<mitmegy::Endpoint>& endpoints)
{
  const auto it = std::find_if(
    endpoints.begin(), endpoints.end(),
    isAudioSink);

  return it == endpoints.end()
    ? nullptr
    : &*it;
}

} // namespace

namespace mitmegy
{

Engine::Engine()
  : com_()
{
  if (!com_.ok()) 
    throw std::runtime_error(
      "CoInitializeEx failed: 0x" + 
      std::format("{:x}", (unsigned long)com_.result()));

  mitmegy::enumerateRenderEndpoints(endpoints_);

  audio_sink_ = findAudioSink(endpoints_);
  if (audio_sink_ == nullptr)
    throw std::runtime_error("ERROR: AudioSink endpoint is not available.");

  // temporarily select idx 0 as default.
  // TODO: save current state / snapshot
  if(&endpoints_[0] == audio_sink_)
    selectDevice(endpoints_[1].id);
  else
    selectDevice(endpoints_[0].id);
}

Engine::~Engine()
{
  stop();
}

void Engine::start()
{
  if(!engine_ || running_.exchange(true))
    return;

  try
  {
    thread_ = std::thread([this](){ engine_->run(); });
  }
  catch(...)
  {
    running_ = false;
    throw;
  }
}

void Engine::stop()
{
  if(!running_.exchange(false))
    return;

  engine_->requestStop();

  if(thread_.joinable())
    thread_.join();
}

const std::vector<mitmegy::Endpoint>& Engine::getEndpoints()
{
  return endpoints_;
}

std::unique_ptr<AudioEngine> Engine::prepareDevice(const std::wstring& endpoint_id) const
{
  const auto it = std::find_if(
    endpoints_.begin(), endpoints_.end(),
    [&](const Endpoint& elem)
    {
      return elem.id == endpoint_id;
    });

  if(it == endpoints_.end())
    return nullptr;

  return std::make_unique<AudioEngine>(*audio_sink_, *it);
}

void Engine::activateDevice(std::unique_ptr<AudioEngine> replacement,
                            const std::function<void()>& before_restart)
{
  if(!replacement)
    throw std::invalid_argument("Cannot activate a null audio engine");

  // Callback assignment may allocate. Do it before stopping the current stream.
  replacement->process_ = callback_;
  replacement->maintenance_ = maintenance_callback_;

  const bool was_running = isRunning();
  stop();
  engine_ = std::move(replacement);

  if(before_restart)
    before_restart();

  if(was_running)
    start();

  const auto output = engine_->getActiveOutput();

  log(
    L"Selected output endpoint:\n"
    L"    " + output.name + L'\n'
    + L"    ID: " + output.id + L"\n\n"
    + L"Forwarding:\n"
    + L"    " + audio_sink_->name + L"\n"
    + L"        -> " + output.name + L"\n"
  );
}

bool Engine::selectDevice(const std::wstring& endpoint_id,
                          const std::function<void()>& before_restart)
{
  auto replacement = prepareDevice(endpoint_id);
  if(!replacement)
    return false;

  activateDevice(std::move(replacement), before_restart);
  return true;
}

const WAVEFORMATEX& Engine::getInputFormat() const
{
  if(!engine_)
    throw std::runtime_error("No active engine");

  return engine_->inputFormat();
}

SampleFormat Engine::inputSampleFormat() const
{
  if(!engine_)
    throw std::runtime_error("No active engine");

  return engine_->inputSampleFormat();
}

size_t Engine::maxBlockSize() const
{
  if(!engine_)
    throw std::runtime_error("No active engine");

  return engine_->maxBlockSize();
}

void Engine::setProcessCallback(ProcessCallback callback)
{
  callback_ = std::move(callback);
  if(engine_)
    engine_->process_ = callback;
}

void Engine::setMaintenanceCallback(MaintenanceCallback callback)
{
  maintenance_callback_ = std::move(callback);
  if(engine_)
    engine_->maintenance_ = maintenance_callback_;
}

void Engine::requestMaintenance() noexcept
{
  if(engine_)
    engine_->requestMaintenance();
}

void Engine::log(const std::string& msg)
{
  std::cout << msg << std::endl;
}

void Engine::log(const std::wstring& msg)
{
  std::wcout << msg << std::endl;
}

} // namespace mitmegy
