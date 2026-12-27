#pragma once

#include <cstdint>
#include <map>

#include "domain/input_state.hpp"
#include "domain/pose_math.hpp"
#include "ui/layout.hpp"

namespace wd::ui {

// Evaluates cubic-bezier(0.2, 0.8, 0.2, 1.0) clamped to [0, 1].
float evalEaseOutCubicBezier(float t);

struct ControlAnimKey {
  domain::ActionId actionId{domain::ActionId::None};
  std::uint32_t param{0};
  bool isGrabber{false};
  auto operator<=>(const ControlAnimKey&) const = default;
};

struct ControlAnimValue {
  float hoverT{0.0f};  // 0..1
  float pressT{0.0f};  // 0..1
  float scale{1.0f};   // 0.97..1.03 (pinned to 1.0f when degraded)
};

struct PanelAnimSnapshot {
  bool degraded{false};
  float dragGlowT{0.0f};  // 0.0 idle, 0.65 hover-ready-to-grab, 1.0 actively gripping
  std::map<ControlAnimKey, ControlAnimValue> controls;

  ControlAnimValue lookup(const LayoutItem& item) const;
};

class PanelAnimator {
 public:
  static constexpr double kHoverEnterSec = 0.120;
  static constexpr double kHoverLeaveSec = 0.180;
  static constexpr double kPressDownSec = 0.080;
  static constexpr double kReleaseReboundSec = 0.220;
  static constexpr double kDragGlowEnterSec = 0.160;
  static constexpr double kDragGlowLeaveSec = 0.220;
  static constexpr float kDragGlowHoverLevel = 0.65f;

  void setTargets(
      const ControlAnimKey* hoveredKey,
      const ControlAnimKey* pressedKey,
      bool grabberHovered,
      bool grabbing,
      bool draggableHover = false);

  void setDragGlowTarget(float target);

  void setDegraded(bool degraded);
  void resetImmediate();

  // Clamps dtSec to [0.0, 0.1]. Returns true ONLY if any value changed during this step.
  bool advance(double dtSec);

  bool hasActive() const;
  PanelAnimSnapshot snapshot() const;

 private:
  struct Track {
    float hoverT{0.0f};
    float pressT{0.0f};
    float targetHover{0.0f};
    float targetPress{0.0f};
  };

  static float computeScale(float hoverT, float pressT, bool degraded);

  std::map<ControlAnimKey, Track> tracks_;
  float dragGlowT_{0.0f};
  float dragGlowStart_{0.0f};
  float dragGlowTarget_{0.0f};
  float dragGlowProgress_{1.0f};
  double dragGlowDurationSec_{kDragGlowEnterSec};
  bool degraded_{false};
};

class PanelFadeTrack {
 public:
  static constexpr double kAppearSec = 0.200;
  static constexpr double kDisappearSec = 0.140;

  void show();
  void hideAnimated();
  void hideImmediate();

  // Returns true if alpha or scale changed during this step.
  bool advance(double dtSec);

  bool isOverlayVisible() const;
  bool isActive() const;
  float alpha() const { return alpha_; }
  float scale() const { return scale_; }

 private:
  enum class Mode : std::uint8_t {
    Hidden = 0,
    Showing,
    Visible,
    Hiding,
  };

  Mode mode_{Mode::Hidden};
  float progress_{0.0f};
  float startAlpha_{0.0f};
  float startScale_{0.96f};
  float alpha_{0.0f};
  float scale_{1.0f};
};

class PoseSpringTrack {
 public:
  void start(const domain::Pose& from, const domain::Pose& to, float responseSec = 0.35f);
  void cancel();

  // Advances critically damped spring; returns true while active/updated, false once settled.
  bool advance(double dtSec, domain::Pose& outPose);

  bool isActive() const { return active_; }

 private:
  bool active_{false};
  float omega_{17.951958f};  // 2*pi / 0.35
  domain::Pose targetPose_{domain::Pose::identity()};
  domain::Quat startRot_{domain::Quat::identity()};
  domain::Vec3 pos_{};
  domain::Vec3 vel_{};
  float rotProgress_{1.0f};
  float rotVel_{0.0f};
};

// Spring-damped Apple Dynamic Island morph track (0.0 collapsed -> 1.0 expanded).
class DynamicIslandTrack {
 public:
  static constexpr float kOpenZeta = 0.82f;
  static constexpr float kOpenOmega = 24.0f;
  static constexpr double kCloseSec = 0.150;

  void open();
  void close();
  void closeImmediate();

  // Returns true if progress or alpha changed during this step.
  bool advance(double dtSec);

  bool isVisible() const;
  bool isActive() const;
  float progress() const;
  float alpha() const;

 private:
  enum class Mode : std::uint8_t {
    Closed = 0,
    Opening,
    Open,
    Closing,
  };

  Mode mode_{Mode::Closed};
  float progress_{0.0f};
  float vel_{0.0f};
  float closeStartT_{0.0f};
  float closeProgress_{1.0f};
};

}  // namespace wd::ui
