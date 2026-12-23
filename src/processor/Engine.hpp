#pragma once

#include "mitmegy/AudioEngine.hpp"
#include "mitmegy/Wasapi.hpp"
#include "mitmegy/Com.hpp"

#include <memory>
#include <atomic>
#include <thread>

namespace mitmegy
{

class Engine
{
public:
  Engine();
  ~Engine();

  void start();
  void stop();
  bool isRunning() const { return running_; }

  const std::vector<mitmegy::Endpoint>& getEndpoints();
  bool selectDevice(const std::wstring& endpoint_id,
                    const std::function<void()>& before_restart = {});

  // Prepare a new stream without stopping or replacing the current stream.
  std::unique_ptr<AudioEngine> prepareDevice(const std::wstring& endpoint_id) const;

  // Runs before_restart after the old stream is stopped and before restarting.
  void activateDevice(std::unique_ptr<AudioEngine> replacement,
                      const std::function<void()>& before_restart = {});

  const WAVEFORMATEX& getInputFormat() const;
  SampleFormat inputSampleFormat() const;
  size_t maxBlockSize() const;
  Endpoint getActiveOutput() const { return engine_->getActiveOutput(); }

  void setProcessCallback(ProcessCallback callback);
  void setMaintenanceCallback(MaintenanceCallback callback);
  void requestMaintenance() noexcept;

private:
  void log(const std::string& msg);
  void log(const std::wstring& msg);

  std::atomic<bool> running_;
  std::thread thread_;

  mitmegy::ComScope com_;

  std::vector<mitmegy::Endpoint> endpoints_;
  mitmegy::Endpoint* audio_sink_ = nullptr;
  std::unique_ptr<mitmegy::AudioEngine> engine_;

  ProcessCallback callback_;
  MaintenanceCallback maintenance_callback_;

}; // Engine

} // namespace mitmegy
