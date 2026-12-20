#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "application/ports.hpp"

struct ID3D11Texture2D;

namespace wd::platform {

class OpenVrSession final : public app::IVrRuntime {
 public:
  OpenVrSession() = default;
  ~OpenVrSession() override;

  domain::VoidResult initialize() override;
  void shutdown() override;
  bool isReady() const override { return ready_; }
  std::optional<std::int32_t> getRecommendedAdapterIndex() const override;
  std::vector<app::RuntimeEvent> pollEvents(std::uint32_t maxEvents) override;
  void acknowledgeQuitExiting() override;
  app::PoseFrame samplePoses() override;
  bool waitFrameSync(std::uint32_t timeoutMs) override;
  domain::RuntimeEpoch runtimeEpoch() const override { return epoch_; }

 private:
  bool ready_{false};
  domain::RuntimeEpoch epoch_{};
  std::uint64_t nextEpoch_{1};
};

class OpenVrOverlayHost final : public app::IOverlayHost {
 public:
  explicit OpenVrOverlayHost(std::string keyPrefix = "org.wristdesk");
  ~OpenVrOverlayHost() override;

  domain::VoidResult createOverlays() override;
  void destroyOverlays() override;
  domain::VoidResult setVisible(app::OverlaySlot slot, bool visible) override;
  domain::VoidResult setWidthMeters(app::OverlaySlot slot, float widthMeters) override;
  domain::VoidResult setAlpha(app::OverlaySlot slot, float alpha) override;
  domain::VoidResult setTransformAbsolute(app::OverlaySlot slot, const domain::Pose& worldFromPanel) override;
  domain::VoidResult setTransformDeviceRelative(
      app::OverlaySlot slot, domain::Hand hand, const domain::Pose& handFromPanel) override;
  domain::VoidResult setSortOrder(app::OverlaySlot slot, std::uint32_t sortOrder) override;
  domain::VoidResult clearTexture(app::OverlaySlot slot) override;
  std::vector<app::DashboardMouseEvent> pollDashboardEvents(std::uint32_t maxEvents) override;
  void showDashboard() override;

  // Submits a D3D11 texture handle to the specified overlay slot.
  domain::VoidResult submitD3D11Texture(
      app::OverlaySlot slot, ID3D11Texture2D* texture, bool isLinearColor = false);
  domain::VoidResult setDashboardMouseScale(float width, float height);
  domain::VoidResult setDashboardThumbnailFromFile(const std::string& absUtf8Path);
  std::uint64_t rawHandle(app::OverlaySlot slot) const;
  float dashboardScaleX() const { return dashboardScaleX_; }
  float dashboardScaleY() const { return dashboardScaleY_; }

 private:
  std::string keyPrefix_;
  std::array<std::uint64_t, 6> handles_{};
  std::uint64_t dashboardThumbHandle_{0};
  float dashboardScaleX_{1.0f};
  float dashboardScaleY_{1.0f};
};

class SteamVrActions final : public app::IActionSource {
 public:
  SteamVrActions() = default;
  ~SteamVrActions() override = default;

  domain::VoidResult loadManifest(const std::string& absoluteUtf8Path) override;
  app::ActionFrame update(
      bool activatePanelSet,
      const app::PoseFrame& poses,
      bool blockSceneLeft = false,
      bool blockSceneRight = false,
      bool blockScrollRight = false) override;
  void triggerHaptic(domain::Hand hand, float durationSec, float frequencyHz, float amplitude) override;
  void resetBindingState();
  bool isBound() const override { return bound_; }

 private:
  bool loaded_{false};
  bool bound_{false};
  std::uint64_t setBase_{0};
  std::uint64_t setPanel_{0};
  std::uint64_t setScroll_{0};
  std::uint64_t setPanelAux_{0};
  std::uint64_t srcLeft_{0};
  std::uint64_t srcRight_{0};
  std::uint64_t actAim_{0};
  std::uint64_t actRecall_{0};
  std::uint64_t actSelect_{0};
  std::uint64_t actSelectValue_{0};
  std::uint64_t actGrab_{0};
  std::uint64_t actGrabValue_{0};
  std::uint64_t actSecondary_{0};
  std::uint64_t actAxis_{0};
  std::uint64_t actCancel_{0};
  std::uint64_t actTick_{0};
  bool prevAnalogDownLeft_{false};
  bool prevAnalogDownRight_{false};
  bool prevAnalogGrabLeft_{false};
  bool prevAnalogGrabRight_{false};
  bool prevBlockedPanelLeft_{false};
  bool prevBlockedPanelRight_{false};
  bool prevBlockedScrollLeft_{false};
  bool prevBlockedScrollRight_{false};
};

class OpenVrAppRegistration final : public app::IAppRegistration {
 public:
  domain::VoidResult ensureRegistered(const std::string& manifestAbsPath, const std::string& appKey) override;
  bool isRegistered(const std::string& appKey) const override;
  bool isDashboardOverlayProperty(const std::string& appKey) const override;
  bool getAutoLaunch(const std::string& appKey) const override;
  domain::VoidResult setAutoLaunch(const std::string& appKey, bool enable) override;
  domain::VoidResult removeRegistration(const std::string& manifestAbsPath) override;
  std::string getRegisteredBinaryPath(const std::string& appKey) const override;
  domain::VoidResult identifySessionApplication(
      const std::string& manifestAbsPath,
      const std::string& appKey,
      bool& outUsedTemporaryManifest) override;
};

}  // namespace wd::platform
