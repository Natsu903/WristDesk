#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "application/settings_model.hpp"
#include "domain/anchor.hpp"
#include "domain/desktop_mapping.hpp"
#include "domain/input_state.hpp"
#include "domain/keyboard_state.hpp"
#include "domain/pose_math.hpp"
#include "domain/types.hpp"

namespace wd::app {

// Privacy-safe logging levels (spec 17.2).
// Never pass user input text, candidates, window titles, screenshots, or usernames.
enum class LogLevel : std::uint8_t {
  Debug = 0,
  Info,
  Warn,
  Error,
};

struct ILogger {
  virtual ~ILogger() = default;
  virtual void log(LogLevel level, const char* category, const std::string& message) = 0;
};

struct RuntimeEvent {
  enum class Kind : std::uint8_t {
    QuitRequested,
    DashboardActivated,
    DashboardDeactivated,
    DeviceActivated,
    DeviceDeactivated,
    TrackedDeviceRoleChanged,
    ActionBindingsChanged,
    ChaperoneChanged,
    RuntimeLost,
  } kind{Kind::QuitRequested};
  std::uint32_t deviceIndex{0};
};

struct PoseFrame {
  domain::RuntimeEpoch runtimeEpoch{};
  domain::TimePoint sampleTime{};
  bool hmdValid{false};
  domain::Pose hmdPose{domain::Pose::identity()};
  bool leftConnected{false};
  bool leftPoseValid{false};
  domain::Pose leftControllerPose{domain::Pose::identity()};
  std::string leftControllerType;
  bool rightConnected{false};
  bool rightPoseValid{false};
  domain::Pose rightControllerPose{domain::Pose::identity()};
  std::string rightControllerType;
  float hmdRefreshHz{90.0f};
};

struct IVrRuntime {
  virtual ~IVrRuntime() = default;
  virtual domain::VoidResult initialize() = 0;
  virtual void shutdown() = 0;
  virtual bool isReady() const = 0;
  virtual std::optional<std::int32_t> getRecommendedAdapterIndex() const = 0;
  virtual std::vector<RuntimeEvent> pollEvents(std::uint32_t maxEvents) = 0;
  virtual void acknowledgeQuitExiting() = 0;
  virtual PoseFrame samplePoses() = 0;
  virtual bool waitFrameSync(std::uint32_t timeoutMs) = 0;
  virtual domain::RuntimeEpoch runtimeEpoch() const = 0;
};

struct ActionFrame {
  domain::HandActionState left{};
  domain::HandActionState right{};
  bool recallHeldLeft{false};
  bool recallHeldRight{false};
  bool panelSetActive{false};
  bool actionsBound{false};
  bool leftReady{false};
  bool rightReady{false};
};

struct IActionSource {
  virtual ~IActionSource() = default;
  virtual domain::VoidResult loadManifest(const std::string& absoluteUtf8Path) = 0;
  virtual ActionFrame update(
      bool activatePanelSet,
      const PoseFrame& poses,
      bool blockSceneLeft = false,
      bool blockSceneRight = false,
      bool blockScrollRight = false) = 0;
  virtual void triggerHaptic(domain::Hand hand, float durationSec, float frequencyHz, float amplitude) = 0;
  virtual bool isBound() const = 0;
};

struct DashboardMouseEvent {
  enum class Kind : std::uint8_t {
    Move,
    Down,
    Up,
  } kind{Kind::Move};
  domain::Vec2 uv{};  // Converted from OpenVR bottom-left to WristDesk top-left origin!
};

enum class OverlaySlot : std::uint8_t {
  Desktop = 0,
  Watch,
  Keyboard,
  Settings,
  Pointer,
  Dashboard,
  VoiceIsland,
};

struct IOverlayHost {
  virtual ~IOverlayHost() = default;
  virtual domain::VoidResult createOverlays() = 0;
  virtual void destroyOverlays() = 0;
  virtual domain::VoidResult setVisible(OverlaySlot slot, bool visible) = 0;
  virtual domain::VoidResult setWidthMeters(OverlaySlot slot, float widthMeters) = 0;
  virtual domain::VoidResult setAlpha(OverlaySlot /*slot*/, float /*alpha*/) { return domain::okVoid(); }
  virtual domain::VoidResult setTransformAbsolute(OverlaySlot slot, const domain::Pose& worldFromPanel) = 0;
  virtual domain::VoidResult setTransformDeviceRelative(
      OverlaySlot slot, domain::Hand hand, const domain::Pose& handFromPanel) = 0;
  virtual domain::VoidResult setSortOrder(OverlaySlot slot, std::uint32_t sortOrder) = 0;
  virtual domain::VoidResult clearTexture(OverlaySlot slot) = 0;
  virtual std::vector<DashboardMouseEvent> pollDashboardEvents(std::uint32_t maxEvents) = 0;
  virtual void showDashboard() = 0;
};

struct IAppRegistration {
  virtual ~IAppRegistration() = default;
  virtual domain::VoidResult ensureRegistered(const std::string& manifestAbsPath, const std::string& appKey) = 0;
  virtual bool isRegistered(const std::string& appKey) const = 0;
  virtual bool isDashboardOverlayProperty(const std::string& appKey) const = 0;
  virtual bool hasBuiltinSource(const std::string& /*appKey*/) const { return true; }
  virtual bool getAutoLaunch(const std::string& appKey) const = 0;
  virtual domain::VoidResult setAutoLaunch(const std::string& appKey, bool enable) = 0;
  virtual domain::VoidResult removeRegistration(const std::string& manifestAbsPath) = 0;
  virtual std::string getRegisteredBinaryPath(const std::string& /*appKey*/) const { return {}; }
  virtual domain::VoidResult identifySessionApplication(
      const std::string& manifestAbsPath,
      const std::string& appKey,
      bool& outUsedTemporaryManifest) {
    outUsedTemporaryManifest = false;
    (void)manifestAbsPath;
    (void)appKey;
    return domain::okVoid();
  }
};

struct IMonitorCatalog {
  virtual ~IMonitorCatalog() = default;
  virtual std::vector<domain::MonitorDescriptor> enumerate() = 0;
  virtual std::optional<domain::MonitorDescriptor> findByDevicePath(const std::string& path) const = 0;
  virtual std::optional<domain::MonitorDescriptor> findPrimary() const = 0;
};

// Opaque handle holding an active capture frame lease (zero dangling raw pointers).
struct FrameLease {
  domain::FrameId frameId{};
  domain::SourceEpoch sourceEpoch{};
  domain::TimePoint systemRelativeTime{};
  std::uint32_t width{0};
  std::uint32_t height{0};
  bool isHdr{false};
  void* nativeSurface{nullptr};       // ID3D11Texture2D* borrowed while releaseFn is alive
  std::function<void()> releaseFn;    // Must be called (or destroyed) to return frame to pool.

  FrameLease() = default;
  FrameLease(const FrameLease&) = delete;
  FrameLease& operator=(const FrameLease&) = delete;
  FrameLease(FrameLease&& o) noexcept
      : frameId(o.frameId),
        sourceEpoch(o.sourceEpoch),
        systemRelativeTime(o.systemRelativeTime),
        width(o.width),
        height(o.height),
        isHdr(o.isHdr),
        nativeSurface(o.nativeSurface),
        releaseFn(std::move(o.releaseFn)) {
    o.nativeSurface = nullptr;
    o.releaseFn = nullptr;
  }
  FrameLease& operator=(FrameLease&& o) noexcept {
    if (this != &o) {
      reset();
      frameId = o.frameId;
      sourceEpoch = o.sourceEpoch;
      systemRelativeTime = o.systemRelativeTime;
      width = o.width;
      height = o.height;
      isHdr = o.isHdr;
      nativeSurface = o.nativeSurface;
      releaseFn = std::move(o.releaseFn);
      o.nativeSurface = nullptr;
      o.releaseFn = nullptr;
    }
    return *this;
  }
  ~FrameLease() { reset(); }

  void reset() {
    if (releaseFn) {
      auto fn = std::move(releaseFn);
      releaseFn = nullptr;
      nativeSurface = nullptr;
      fn();
    } else {
      nativeSurface = nullptr;
    }
  }

  explicit operator bool() const { return nativeSurface != nullptr || width > 0; }
};

struct CaptureStatus {
  enum class State : std::uint8_t {
    Stopped = 0,
    Starting,
    Live,
    Resizing,
    Lost,
    Blocked,
  } state{State::Stopped};
  domain::SourceEpoch sourceEpoch{};
  std::uint32_t contentWidth{0};
  std::uint32_t contentHeight{0};
  bool isHdr{false};
  std::uint64_t framesArrived{0};
  std::uint64_t framesReplaced{0};
  std::string lastErrorId;
};

struct ICaptureSource {
  virtual ~ICaptureSource() = default;
  virtual domain::VoidResult start(
      const domain::MonitorDescriptor& monitor,
      domain::SourceEpoch epoch,
      bool captureCursor,
      std::uint32_t minIntervalMs) = 0;
  virtual void stop() = 0;
  virtual void setCaptureCursor(bool captureCursor) = 0;
  virtual void setMinUpdateIntervalMs(std::uint32_t minIntervalMs) = 0;
  virtual std::optional<FrameLease> takeLatestFrame() = 0;
  virtual CaptureStatus status() const = 0;
};

struct IInputBackend {
  virtual ~IInputBackend() = default;
  virtual domain::InputMode mode() const = 0;
  virtual domain::VoidResult ensureInitialized() = 0;
  virtual domain::InputReceipt touchDown(std::int32_t screenX, std::int32_t screenY) = 0;
  virtual domain::InputReceipt touchMove(std::int32_t screenX, std::int32_t screenY) = 0;
  virtual domain::InputReceipt touchUp(std::int32_t screenX, std::int32_t screenY) = 0;
  virtual domain::InputReceipt touchCancel(std::int32_t screenX, std::int32_t screenY) = 0;
  virtual domain::InputReceipt mouseMove(std::int32_t absX, std::int32_t absY) = 0;
  virtual domain::InputReceipt mouseButtonDown(domain::MouseButton button) = 0;
  virtual domain::InputReceipt mouseButtonUp(domain::MouseButton button) = 0;
  virtual domain::InputReceipt mouseWheel(std::int32_t wheelDelta) = 0;
  virtual domain::InputReceipt tick(domain::TimePoint now) = 0;
  virtual domain::InputReceipt releaseAll(const std::string& reason) = 0;
  virtual bool isLedgerEmpty() const = 0;
};

struct IFocusProbe {
  virtual ~IFocusProbe() = default;
  virtual std::optional<domain::FocusTicket> probeCurrentFocus(domain::FocusEpoch epoch) = 0;
  virtual bool validateTicket(const domain::FocusTicket& ticket) const = 0;
  virtual bool hasHostModifierHeld() const = 0;
};

struct ITextCommitter {
  virtual ~ITextCommitter() = default;
  virtual domain::InputReceipt commit(const domain::TextDispatchCommand& cmd, const IFocusProbe& focus) = 0;
};

struct IPinyinEngine {
  virtual ~IPinyinEngine() = default;
  virtual domain::VoidResult initialize(
      const std::string& sharedDataDirUtf8,
      const std::string& userDataDirUtf8,
      const std::string& schemaId,
      bool enableUserDict) = 0;
  virtual void shutdown() = 0;
  virtual bool isAvailable() const = 0;
  virtual std::string engineVersion() const = 0;
  virtual domain::ImeResult processIntent(const domain::KeyIntent& intent) = 0;
  virtual void clearComposition() = 0;
  virtual domain::VoidResult clearUserData(const std::string& userDataDirUtf8) = 0;
};

struct ISettingsStore {
  virtual ~ISettingsStore() = default;
  virtual domain::Result<Settings, domain::Error> load() = 0;
  virtual domain::VoidResult save(const Settings& settings) = 0;
};

enum class VrcOscSendStatus : std::uint8_t {
  Sent = 0,
  RateLimited,
  SocketError,
};

struct VrcOscEndpointInfo {
  std::string host{"127.0.0.1"};
  std::uint16_t port{9000};
  bool discoveredViaDnsSd{false};
};

struct IVrcOscSender {
  virtual ~IVrcOscSender() = default;
  virtual void configure(const std::string& host, std::uint16_t port, bool autoDiscover) = 0;
  virtual void ensureStarted() = 0;
  virtual void shutdown() = 0;
  virtual bool canSendChatboxNow(domain::TimePoint now) const = 0;
  virtual VrcOscSendStatus sendChatboxInput(
      std::string_view textUtf8,
      bool sendImmediately,
      bool playNotificationSfx,
      domain::TimePoint now) = 0;
  virtual void setTypingIndicator(bool active, domain::TimePoint now) = 0;
  virtual void tick(domain::TimePoint now) = 0;
  virtual VrcOscEndpointInfo activeEndpoint() const = 0;
};

}  // namespace wd::app
