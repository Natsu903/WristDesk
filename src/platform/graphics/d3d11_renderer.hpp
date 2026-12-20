#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "application/ports.hpp"
#include "domain/types.hpp"
#include "ui/animator.hpp"
#include "ui/layout.hpp"

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11Texture2D;

namespace wd::platform {

struct RenderSurface {
  ID3D11Texture2D* texture{nullptr};
  std::uint32_t width{0};
  std::uint32_t height{0};
};

// D3D11 + Direct2D 1.1 + DirectWrite renderer and GPU desktop compositor (spec Ch. 11).
// Fixes B02: caches the last valid desktop frame texture tagged with (deviceEpoch, sourceEpoch)
// so toolbar/chrome-only redraws NEVER wipe a static desktop back to the loading placeholder.
class D3D11Renderer {
 public:
  D3D11Renderer();
  ~D3D11Renderer();

  D3D11Renderer(const D3D11Renderer&) = delete;
  D3D11Renderer& operator=(const D3D11Renderer&) = delete;

  domain::VoidResult initialize(std::optional<std::int32_t> adapterIndex);
  void shutdown();

  bool isHealthy() const;
  bool checkDeviceRemoved(std::int32_t& outReason) const;
  std::uint64_t adapterLuid() const;
  domain::DeviceEpoch deviceEpoch() const { return deviceEpoch_; }

  ID3D11Device* d3dDevice() const;
  ID3D11DeviceContext* d3dContext() const;

  void invalidateDesktopSourceCache();
  bool hasValidDesktopCache(domain::SourceEpoch expectedEpoch) const;
  std::uint64_t desktopCacheFrameId() const;

  domain::Result<RenderSurface, domain::Error> renderLayout(
      app::OverlaySlot slot,
      const ui::PanelLayout& layout,
      std::uint32_t targetWidthPx,
      std::uint32_t targetHeightPx,
      const std::string& preeditUtf8 = {},
      const ui::PanelAnimSnapshot* anim = nullptr);

  domain::Result<RenderSurface, domain::Error> renderTestCard(
      std::uint32_t widthPx, std::uint32_t heightPx, std::uint64_t frameIndex);

  // Separate cached hollow (idle) and solid (pressed) pointer ring textures (fixes M01).
  domain::Result<RenderSurface, domain::Error> renderPointerTexture(bool pressed);

  // Composites latestFrame (or retained GPU source cache matching sourceEpoch!) + desktop chrome.
  domain::Result<RenderSurface, domain::Error> composeDesktop(
      const app::FrameLease* latestFrame,
      domain::SourceEpoch expectedSourceEpoch,
      const ui::PanelLayout& layout,
      std::uint32_t outputWidthPx,
      std::uint32_t outputHeightPx,
      bool sourceLost,
      std::optional<double>& outGpuComposeMs,
      const ui::PanelAnimSnapshot* anim = nullptr);

  std::optional<double> pollLastGpuComposeMs();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
  domain::DeviceEpoch deviceEpoch_{};
  std::uint64_t nextEpoch_{1};
};

}  // namespace wd::platform
