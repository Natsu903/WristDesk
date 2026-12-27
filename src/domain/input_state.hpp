#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "domain/anchor.hpp"
#include "domain/pose_math.hpp"
#include "domain/types.hpp"

namespace wd::domain {

enum class InputMode : std::uint8_t {
  Touch = 0,
  Mouse,
};

enum class PanelKind : std::uint8_t {
  None = 0,
  Desktop,
  Watch,
  Keyboard,
  Settings,
  ConfirmDialog,
  VoiceIsland,
};

enum class ControlKind : std::uint8_t {
  None = 0,
  Button,
  GrabHandle,
  DesktopContent,
  KeyButton,
  CandidateItem,
};

enum class ActionId : std::uint32_t {
  None = 0,

  // Global / Watch
  WatchToggleDesktop,
  WatchToggleKeyboard,
  WatchTogglePreview,
  WatchRecallAll,
  WatchToggleSettings,
  WatchSwapHand,

  // Desktop toolbar
  DesktopSwitchMonitor,
  DesktopToggleInputMode,
  DesktopToggleKeyboard,
  DesktopCollapse,
  DesktopPullOut,
  DesktopBackToWatch,
  DesktopTogglePreviewInput,
  DesktopOnceRightClick,
  DesktopZoomIn,
  DesktopZoomOut,
  DesktopPushFurther,
  DesktopPullCloser,

  // Settings
  SettingsTabWear,
  SettingsTabDesktop,
  SettingsTabKeyboard,
  SettingsTabSystem,
  SettingsClose,
  SettingsHandLeft,
  SettingsHandRight,
  SettingsCalibrateWrist,
  SettingsResetHand,
  SettingsToggleDetach,
  SettingsRecallAll,
  SettingsInputTouch,
  SettingsInputMouse,
  SettingsTogglePreviewInput,
  SettingsResetDesktopPose,
  SettingsToggleLang,
  SettingsToggleLearn,
  SettingsClearLearnData,
  SettingsPresetSaver,
  SettingsPresetBalanced,
  SettingsPresetClear,
  SettingsDesktopFpsDown,
  SettingsDesktopFpsUp,
  SettingsDesktopResDown,
  SettingsDesktopResUp,
  SettingsToggleAutoLaunch,
  SettingsLocaleZhCn,
  SettingsLocaleZhTw,
  SettingsLocaleEnUs,
  SettingsPauseAll,
  SettingsQuit,

  // Confirm / mode switch prompts
  ConfirmOk,
  ConfirmCancel,
  ConfirmKeepAndCommit,
  ConfirmDiscardAndSwitch,
  ConfirmContinuePinyin,
  KbCommitRawPreedit,

  // Keyboard
  KbClose,
  KbPrevPage,
  KbNextPage,
  KbCandidate0,
  KbCandidate1,
  KbCandidate2,
  KbCandidate3,
  KbCandidate4,
  KbKey,  // parameter carries key payload index
  KbToggleOutputTarget,
  KbVrcSend,
  KbVrcClear,
  KbCtrlToggle,
  KbVoiceToggle,

  // Voice Dynamic Island
  VoiceToggleListen,
  VoiceToggleMicList,
  VoiceBackspace,
  VoiceClose,
  VoiceDownloadModel,
  VoiceSelectMic0,
  VoiceSelectMic1,
  VoiceSelectMic2,
  VoiceSelectMic3,
  VoiceSelectMic4,
  VoiceSelectMic5,
};

enum class HitOutcome : std::uint8_t {
  Miss = 0,
  Occluded,
  Actionable,
};

struct Hit {
  HitOutcome outcome{HitOutcome::Miss};
  PanelKind panel{PanelKind::None};
  ControlKind controlKind{ControlKind::None};
  ActionId actionId{ActionId::None};
  std::uint32_t controlParam{0};  // e.g. key index or candidate index
  float distance{0.0f};
  Vec2 panelUv{};
  Vec2 logicalPos{};
  LayoutRevision layoutRevision{};
  bool valid() const { return outcome == HitOutcome::Actionable && panel != PanelKind::None; }
  bool occludes() const { return outcome != HitOutcome::Miss && panel != PanelKind::None; }
};

enum class PointerPhase : std::uint8_t {
  Idle = 0,
  Hover,
  PressUi,
  GrabPanel,
  TouchContact,
  MouseDrag,
  Releasing,
  Fault,
};

struct HandActionState {
  Hand hand{Hand::None};
  bool connected{false};
  bool poseValid{false};
  bool neutralSampleValid{false};  // True only when action set is active & buttons read from runtime (fixes D07/H10).
  bool aimBound{false};
  bool selectBound{false};
  bool grabBound{false};
  Ray aimRay{};
  Pose handPose{Pose::identity()};
  bool selectDown{false};
  bool selectJustPressed{false};
  bool selectJustReleased{false};
  bool grabDown{false};
  bool grabJustPressed{false};
  bool grabJustReleased{false};
  bool secondaryDown{false};
  bool secondaryJustPressed{false};
  bool secondaryJustReleased{false};
  bool cancelJustPressed{false};
  bool textSelectDown{false};
  Vec2 axis{};  // x: scale / horizontal, y: scroll / distance
};

enum class InputCommandKind : std::uint8_t {
  None = 0,
  UiPress,
  UiRelease,
  UiCancel,
  GrabBegin,
  GrabUpdate,
  GrabEnd,
  GrabCancel,
  TouchDown,
  TouchMove,
  TouchUp,
  TouchCancel,
  MouseMove,
  MouseButtonDown,
  MouseButtonUp,
  MouseWheel,
  PasteShortcut,
  ReleaseAll,
};

enum class MouseButton : std::uint8_t {
  Primary = 0,
  Secondary,
};

struct InputCommand {
  InputCommandKind kind{InputCommandKind::None};
  std::uint64_t transactionId{0};  // Links Move+Down of the same physical action (fixes Z02).
  Hand hand{Hand::None};
  PanelKind panel{PanelKind::None};
  ActionId actionId{ActionId::None};
  std::uint32_t controlParam{0};
  Vec2 panelUv{};
  Vec2 axis{};
  MouseButton mouseButton{MouseButton::Primary};
  bool textSelectCopy{false};
  bool insideControl{true};
  bool emitHaptic{false};
  SourceEpoch sourceEpoch{};
  LayoutRevision layoutRevision{};
  std::string reason;
};

struct InputReceipt {
  std::uint32_t requested{0};
  std::uint32_t succeeded{0};
  ErrorDomain errorDomain{ErrorDomain::None};
  std::int32_t nativeError{0};
  bool fatalFault{false};
  std::string operation;
};

// Tracks all pressed OS inputs sent by WristDesk so releaseAll is exact and idempotent (spec 4.3).
class InputLedger {
 public:
  void recordTouchDown(std::uint32_t pointerId, std::int32_t x, std::int32_t y);
  void recordTouchUpdate(std::int32_t x, std::int32_t y);
  void clearTouch();

  void recordMouseDown(MouseButton btn);
  void clearMouse(MouseButton btn);

  void recordVkDown(std::uint16_t vk);
  void clearVk(std::uint16_t vk);

  bool touchActive() const { return touchActive_; }
  std::uint32_t touchPointerId() const { return touchPointerId_; }
  std::int32_t lastTouchX() const { return lastTouchX_; }
  std::int32_t lastTouchY() const { return lastTouchY_; }
  bool hasTouchUpdate() const { return hasTouchUpdate_; }

  bool mousePrimaryDown() const { return mousePrimaryDown_; }
  bool mouseSecondaryDown() const { return mouseSecondaryDown_; }
  const std::vector<std::uint16_t>& activeVks() const { return activeVks_; }

  bool isEmpty() const {
    return !touchActive_ && !mousePrimaryDown_ && !mouseSecondaryDown_ && activeVks_.empty();
  }

  void clearAll();

 private:
  bool touchActive_{false};
  bool hasTouchUpdate_{false};
  std::uint32_t touchPointerId_{0};
  std::int32_t lastTouchX_{0};
  std::int32_t lastTouchY_{0};

  bool mousePrimaryDown_{false};
  bool mouseSecondaryDown_{false};
  std::vector<std::uint16_t> activeVks_;
};

// Single authoritative pointer ownership state machine (spec 4.1, 4.3, 8.1).
// Guarantees:
// - At most one physical press owns interaction at a time across both hands.
// - Ownership is locked at Down until Release/Cancel (never changes target mid-press).
// - Mode switch, Dashboard open, pause, hand loss, source change all force release first.
// - Held triggers when entering/resuming NEVER turn into clicks (requireSeeingRelease).
class PointerRouter {
 public:
  struct Context {
    bool interactiveAllowed{true};
    bool viewOnly{false};
    bool desktopFrameReady{false};
    bool allowPreviewInput{false};
    bool desktopIsPreview{false};
    Hand watchHand{Hand::Left};
    InputMode inputMode{InputMode::Touch};
    SourceEpoch currentSourceEpoch{};
    bool dashboardActive{false};
    bool suspended{false};
  };

  struct StepResult {
    std::vector<InputCommand> commands;
    PointerPhase phase{PointerPhase::Idle};
    Hand ownerHand{Hand::None};
    Hand hoverHand{Hand::None};
    std::optional<Hit> hoverHit;
    std::optional<Hit> activeHit;
  };

  StepResult step(
      const Context& ctx,
      const HandActionState& left,
      const HandActionState& right,
      const std::optional<Hit>& leftHit,
      const std::optional<Hit>& rightHit);

  // Immediately cancels active ownership and requires fresh release before next press.
  std::vector<InputCommand> releaseAll(const std::string& reason);

  // Marks fault state until explicitly cleared by user/recovery.
  void enterFault(const std::string& reason);
  void clearFault();

  // Require both hands to release triggers before accepting new presses (e.g., after Dashboard).
  void requireFreshRelease();

  PointerPhase phase() const { return phase_; }
  Hand ownerHand() const { return ownerHand_; }
  Hand lastActiveHand() const { return lastActiveHand_; }
  const std::string& faultReason() const { return faultReason_; }

 private:
  bool canHandActivate(Hand hand, const std::optional<Hit>& hit, const Context& ctx) const;
  bool canHandGrab(Hand hand, const std::optional<Hit>& hit, const Context& ctx) const;

  PointerPhase phase_{PointerPhase::Idle};
  Hand ownerHand_{Hand::None};
  Hand lastActiveHand_{Hand::None};
  PanelKind ownerPanel_{PanelKind::None};
  ControlKind ownerControlKind_{ControlKind::None};
  ActionId ownerAction_{ActionId::None};
  std::uint32_t ownerParam_{0};
  MouseButton ownerMouseButton_{MouseButton::Primary};
  bool ownerTextSelectCopy_{false};
  SourceEpoch ownerSourceEpoch{};
  LayoutRevision ownerLayoutRev{};
  std::uint64_t nextTransactionId_{1};
  Vec2 lastValidUv{};
  bool waitReleaseLeft_{false};
  bool waitReleaseRight_{false};
  std::string faultReason_;
};

// Per-hand scene input suppression decision passed to OpenVR action set priorities.
struct SceneInputBlockDecision {
  bool blockLeft{false};         // Blocks /actions/panel + /actions/scroll on Left hand
  bool blockRight{false};        // Blocks /actions/panel + /actions/scroll on Right hand
  bool blockScrollRight{false};  // Blocks ONLY /actions/scroll (joystick) on Right hand
  bool keepPanelSetActive() const { return blockLeft || blockRight || blockScrollRight; }
};

// Stateful per-hand input blocker with button-release hold and 100ms tail hysteresis
// so clicking or closing a WristDesk panel never leaks presses/releases to VRChat.
class SceneInputBlockGate {
 public:
  struct Input {
    TimePoint now{};
    bool runtimeActive{true};  // false when dashboardActive || suspended || !hmdValid
    bool panelVisible{false};
    bool leftHovering{false};
    bool rightHovering{false};
    bool hoveringDesktopContent{false};  // right stick scrolls desktop -> block right scroll only
    bool grabActive{false};
    Hand ownerHand{Hand::None};
    bool leftButtonsHeld{false};
    bool rightButtonsHeld{false};
  };

  SceneInputBlockDecision update(const Input& in);
  void reset();

 private:
  static constexpr double kReleaseTailMs = 100.0;
  static constexpr double kMaxPostCloseHoldMs = 350.0;
  bool blockedLeft_{false};
  bool blockedRight_{false};
  bool blockedScrollRight_{false};
  TimePoint lastDirectLeft_{};
  TimePoint lastDirectRight_{};
  TimePoint lastDirectScrollRight_{};
  bool hasDirectLeft_{false};
  bool hasDirectRight_{false};
  bool hasDirectScrollRight_{false};
};

}  // namespace wd::domain
