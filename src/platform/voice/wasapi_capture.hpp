#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "domain/types.hpp"

namespace wd::platform {

struct MicDeviceInfo {
  std::string idUtf8;      // Empty string "" represents Windows System Default Capture Endpoint
  std::string nameUtf8;    // Friendly device name (UTF-8); for default entry, friendly name of current default mic (or empty if none)
  bool isDefault{false};
};

class WasapiMicCapture {
 public:
  using AudioChunkCallback = std::function<void(const float* samples16kMono, std::size_t sampleCount, float rmsLevel)>;
  using ErrorCallback = std::function<void(const std::string& errorId)>;

  WasapiMicCapture();
  ~WasapiMicCapture();

  WasapiMicCapture(const WasapiMicCapture&) = delete;
  WasapiMicCapture& operator=(const WasapiMicCapture&) = delete;

  // Enumerates active capture endpoints. First entry is always the system default wrapper (idUtf8="", isDefault=true)
  // if at least one capture device exists, followed by each concrete active endpoint with its MMDevice ID.
  static std::vector<MicDeviceInfo> enumerateDevices();

  domain::VoidResult start(
      const std::string& deviceIdUtf8,
      AudioChunkCallback onChunk,
      ErrorCallback onError = {});

  void stop();
  bool isRunning() const;
  std::string activeDeviceId() const;
  std::string activeDeviceName() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace wd::platform
