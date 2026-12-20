#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "application/ports.hpp"

struct ID3D11Device;

namespace wd::platform {

// Enumerates active monitors with stable device paths (QueryDisplayConfig) and signed physical rects.
class Win32MonitorCatalog final : public app::IMonitorCatalog {
 public:
  std::vector<domain::MonitorDescriptor> enumerate() override;
  std::optional<domain::MonitorDescriptor> findByDevicePath(const std::string& path) const override;
  std::optional<domain::MonitorDescriptor> findPrimary() const override;

 private:
  mutable std::mutex mutex_;
  mutable std::vector<domain::MonitorDescriptor> cached_;
};

// Depth-1 atomic latest-frame lease slot (spec 5.4: never queues stale video frames).
class LatestFrameSlot {
 public:
  void publish(app::FrameLease lease);
  std::optional<app::FrameLease> take();
  void clear();

  std::uint64_t arrivedCount() const { return arrived_.load(std::memory_order_relaxed); }
  std::uint64_t replacedCount() const { return replaced_.load(std::memory_order_relaxed); }
  void resetCounters();

 private:
  std::mutex mutex_;
  std::optional<app::FrameLease> slot_;
  std::atomic<std::uint64_t> arrived_{0};
  std::atomic<std::uint64_t> replaced_{0};
};

// Windows.Graphics.Capture CreateForMonitor + CreateFreeThreaded source (spec Ch. 10.1).
class WgcCaptureSource final : public app::ICaptureSource {
 public:
  explicit WgcCaptureSource(ID3D11Device* d3dDevice);
  ~WgcCaptureSource() override;

  WgcCaptureSource(const WgcCaptureSource&) = delete;
  WgcCaptureSource& operator=(const WgcCaptureSource&) = delete;

  void setD3DDevice(ID3D11Device* d3dDevice);
  static bool isSupported();

  domain::VoidResult start(
      const domain::MonitorDescriptor& monitor,
      domain::SourceEpoch epoch,
      bool captureCursor,
      std::uint32_t minIntervalMs) override;
  void stop() override;
  void setCaptureCursor(bool captureCursor) override;
  void setMinUpdateIntervalMs(std::uint32_t minIntervalMs) override;
  std::optional<app::FrameLease> takeLatestFrame() override;
  app::CaptureStatus status() const override;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace wd::platform
