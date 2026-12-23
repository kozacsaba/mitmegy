#include "Engine.hpp"
#include "MessageHandler.hpp"
#include "GuiManager.hpp"

#include "vsthost/PluginChain.hpp"
#include "vsthost/PluginRegistry.hpp"

#include <windows.h>

#include <array>
#include <atomic>
#include <exception>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <utility>

namespace
{

std::atomic<HWND> g_shutdown_window{nullptr};
std::atomic_bool g_shutdown_complete{false};

BOOL WINAPI consoleHandler(DWORD event)
{
  const bool closing = event == CTRL_CLOSE_EVENT
                    || event == CTRL_LOGOFF_EVENT
                    || event == CTRL_SHUTDOWN_EVENT;

  if(event != CTRL_C_EVENT && event != CTRL_BREAK_EVENT && !closing)
    return FALSE;

  const auto window = g_shutdown_window.load(std::memory_order_acquire);
  if(!window || !PostMessageW(window, WM_CLOSE, 0, 0))
    return FALSE;

  // For a console close, returning immediately could terminate the process
  // before the snapshot has been saved.
  if(closing)
    g_shutdown_complete.wait(false, std::memory_order_acquire);

  return TRUE;
}

struct ShutdownContext
{
  std::function<void()> shutdown;
  bool completed = false;
  std::exception_ptr error;

  void finish() noexcept
  {
    if(completed)
      return;

    completed = true;
    try
    {
      shutdown();
    }
    catch(...)
    {
      error = std::current_exception();
    }

    g_shutdown_complete.store(true, std::memory_order_release);
    g_shutdown_complete.notify_all();
  }
};

LRESULT CALLBACK shutdownWindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
  if(message == WM_NCCREATE)
  {
    auto* creation = reinterpret_cast<const CREATESTRUCTW*>(lParam);
    SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(creation->lpCreateParams));
    return TRUE;
  }

  if(message == WM_QUERYENDSESSION)
    return TRUE;

  if(message == WM_CLOSE || (message == WM_ENDSESSION && wParam))
  {
    auto* context = reinterpret_cast<ShutdownContext*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if(context)
      context->finish();

    PostQuitMessage(0);
    return 0;
  }

  if(message == WM_ENDSESSION)
    return 0; // Shutdown was cancelled.

  return DefWindowProcW(window, message, wParam, lParam);
}

void runUntilShutdown(std::function<void()> shutdown)
{
  ShutdownContext context{std::move(shutdown)};
  const auto instance = GetModuleHandleW(nullptr);

  WNDCLASSW window_class{};
  window_class.lpfnWndProc = shutdownWindowProc;
  window_class.hInstance = instance;
  window_class.lpszClassName = L"WormHoleProcessorShutdown";

  if(!RegisterClassW(&window_class))
    throw std::runtime_error("Could not register the shutdown window class");

  // A hidden top-level window receives Windows logoff/shutdown broadcasts.
  // A message-only window would not receive them.
  const auto window = CreateWindowExW(
    0, window_class.lpszClassName, L"WormHole Processor",
    WS_OVERLAPPED, 0, 0, 0, 0, nullptr, nullptr, instance, &context);

  if(!window)
  {
    UnregisterClassW(window_class.lpszClassName, instance);
    throw std::runtime_error("Could not create the shutdown window");
  }

  g_shutdown_window.store(window, std::memory_order_release);
  const bool console_handler_registered = SetConsoleCtrlHandler(consoleHandler, TRUE);

  MSG message{};
  BOOL result;
  while((result = GetMessageW(&message, nullptr, 0, 0)) > 0)
  {
    TranslateMessage(&message);
    DispatchMessageW(&message);
  }

  // Also handle an unexpected WM_QUIT or message-loop failure.
  context.finish();

  g_shutdown_window.store(nullptr, std::memory_order_release);
  if(console_handler_registered)
    SetConsoleCtrlHandler(consoleHandler, FALSE);

  DestroyWindow(window);
  UnregisterClassW(window_class.lpszClassName, instance);

  if(context.error)
    std::rethrow_exception(context.error);

  if(result == -1)
    throw std::runtime_error("Processor shutdown message loop failed");
}

} // namespace

int wmain(int argc, wchar_t* argv[])
{
  try
  {
    // Construct the GUI manager first so it outlives the plugin chain.
    mitmegy::GuiManager gui_manager;
    gui_manager.start();

    mitmegy::Engine engine{};
    mitmegy::PluginRegistry registry;
    mitmegy::PluginChain plugin_chain;

    auto process = [&](mitmegy::AudioFifo::ReadView& view, size_t frames)
    {
      std::array<float*, 8> channels{};

      for (size_t channel = 0; channel < view.channels(); ++channel)
        channels[channel] = view.channel(channel).data();

      juce::AudioBuffer<float> buffer(
        channels.data(),
        static_cast<int>(view.channels()),
        static_cast<int>(frames));

      plugin_chain.processBlock(buffer);
    };

    engine.setProcessCallback(std::move(process));

    const auto sample_rate = engine.getInputFormat().nSamplesPerSec;
    const auto block_size = engine.maxBlockSize();
    plugin_chain.configure(sample_rate, static_cast<int>(block_size));

    mitmegy::MessageHandler handler(engine, plugin_chain, registry, gui_manager);

    if(!handler.loadScannedPlugins())
      handler.scanPlugins();

    const bool restored = handler.loadLastSession();
    if(!restored)
      std::cerr << "Could not restore the last session; the saved snapshot will be preserved."
                << std::endl;

    // The restored audio output may have a different processing configuration.
    const auto restored_sample_rate = engine.getInputFormat().nSamplesPerSec;
    const auto restored_block_size = engine.maxBlockSize();
    if(restored_sample_rate != sample_rate || restored_block_size != block_size)
      plugin_chain.configure(restored_sample_rate, static_cast<int>(restored_block_size));

    try
    {
      engine.start();
      handler.start();

      runUntilShutdown([&]
      {
        handler.stop();
        engine.stop();

        // Avoid overwriting an existing session that failed to restore.
        if(restored && !handler.saveLastSession())
          std::cerr << "Could not save the last session" << std::endl;
      });
    }
    catch(...)
    {
      // The audio callback must be stopped before the chain is destroyed.
      handler.stop();
      engine.stop();
      throw;
    }

    // The handler and plugin chain are destroyed before the GUI manager.
    // Plugin destruction closes any remaining editors on the GUI thread.
    return 0;
  }
  catch(const std::exception& e)
  {
    std::cerr << e.what() << std::endl;
    return 1;
  }
}
