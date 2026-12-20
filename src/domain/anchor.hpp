#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>

#include "domain/pose_math.hpp"
#include "domain/types.hpp"

namespace wd::domain {

enum class Hand : std::uint8_t {
  None = 0,
  Left,
  Right,
};

inline Hand otherHand(Hand h) {
  if (h == Hand::Left) return Hand::Right;
  if (h == Hand::Right) return Hand::Left;
  return Hand::None;
}

enum class WatchAnchorMode : std::uint8_t {
  AttachedLeft = 0,
  AttachedRight,
  Floating,
  Calibrating,
};

enum class DesktopPlacement : std::uint8_t {
  Hidden = 0,
  WristPreview,
  World,
};

struct CalibrationEntry {
  Pose wristFromPanel{Pose::identity()};
  std::uint32_t modelVersion{1};
};

// Validates calibration entry bounds (spec 8.4 & Ch. 16):
// rejects excessive translations (>0.45m), zero/invalid quaternions, or non-finite values.
bool isValidCalibrationPose(const Pose& p);

// Clamps a watch pose in wearing-hand local space to the hand/wrist/forearm envelope (default 0.45m)
// while preserving exact user-chosen orientation. Returns std::nullopt if input pose is invalid.
std::optional<Pose> clampWatchArmOffset(const Pose& localFromHand, float maxRadiusMeters = 0.45f);

struct GrabSession {
  bool active{false};
  Hand hand{Hand::None};
  Pose handFromPanel{Pose::identity()};
  Pose originalPanelPose{Pose::identity()};
  float originalWidthMeters{1.0f};
  Vec2 grabLocalUv{0.5f, 0.5f};  // Normalized panel UV where the grab started.
  float aspectHeightOverWidth{0.5625f};
  WatchAnchorMode originalAnchorMode{WatchAnchorMode::Floating};
  DesktopPlacement originalDesktopPlacement{DesktopPlacement::World};
};

struct PanelSizeLimits {
  float minWidth{0.35f};
  float maxWidth{2.50f};
  float minDistanceFromEye{0.25f};
  float maxDistanceFromEye{3.50f};
};

class GrabManipulator {
 public:
  void begin(
      Hand hand,
      const Pose& worldFromHand,
      const Pose& worldFromPanel,
      float currentWidthMeters,
      float aspectHeightOverWidth,
      const Vec2& grabUv,
      WatchAnchorMode anchorMode = WatchAnchorMode::Floating,
      DesktopPlacement desktopPlacement = DesktopPlacement::World);

  // Updates panel world pose and width. Returns std::nullopt if not active or pose invalid.
  struct UpdateResult {
    Pose worldFromPanel{};
    float widthMeters{1.0f};
  };

  std::optional<UpdateResult> update(
      const Pose& worldFromHandNow,
      const Vec2& axisInput,  // x: scale, y: distance push/pull
      float dtSeconds,
      const Vec3& eyePosition,
      const PanelSizeLimits& limits,
      float currentWidthMeters);

  // Cancel restores original state from before grab began.
  struct CancelResult {
    Pose worldFromPanel{};
    float widthMeters{1.0f};
    WatchAnchorMode anchorMode{WatchAnchorMode::Floating};
    DesktopPlacement desktopPlacement{DesktopPlacement::World};
  };

  std::optional<CancelResult> cancel();
  void end();

  bool active() const { return session_.active; }
  const GrabSession& session() const { return session_; }

 private:
  GrabSession session_{};
};

// Wrist facing hysteresis (spec 8.4.3):
// show when facing >= 0.70 for >= 120ms, hide when facing <= 0.45 for >= 250ms.
class WristFacingGate {
 public:
  struct Params {
    float showThreshold{0.70f};
    float hideThreshold{0.45f};
    double showHoldMs{120.0};
    double hideHoldMs{250.0};
    float minDistanceMeters{0.18f};
    float maxDistanceMeters{1.00f};
    float minEyeForwardDot{0.35f};
  };

  WristFacingGate() = default;
  explicit WristFacingGate(Params p) : params_(p) {}

  bool update(
      const Pose& worldFromWatch,
      const Pose& worldFromHmd,
      TimePoint now,
      bool forceKeepVisible);

  void reset(bool visible = false);
  bool visible() const { return visible_; }

 private:
  Params params_{};
  bool visible_{false};
  std::optional<TimePoint> showCandidateSince_{};
  std::optional<TimePoint> hideCandidateSince_{};
};

// Snap hysteresis around calibrated wrist anchor (spec 8.4.4):
// enter radius 8 cm, exit radius 13 cm.
class WristSnapGate {
 public:
  explicit WristSnapGate(float enterMeters = 0.08f, float exitMeters = 0.13f)
      : enterMeters_(enterMeters), exitMeters_(exitMeters) {}

  bool update(const Vec3& panelPos, const Vec3& targetAnchorPos);
  void reset() { snapped_ = false; }
  bool snapped() const { return snapped_; }

 private:
  float enterMeters_{0.08f};
  float exitMeters_{0.13f};
  bool snapped_{false};
};

// Computes default factory-like local wrist offset for left/right hand (spec 8.4.1).
// Returns reasonable initial offset; user calibration overrides per controller_type x hand.
Pose defaultWristFromWatchPose(Hand hand);
Pose defaultWristFromPreviewPose(Hand hand);

// Computes keyboard default pose placed below and slightly tilted toward the eye (spec 3.2, 8.3).
Pose makeDefaultKeyboardPose(
    const Pose& worldFromDesktop,
    float desktopHeightMeters,
    float keyboardHeightMeters,
    float gapMeters = 0.045f);

}  // namespace wd::domain
