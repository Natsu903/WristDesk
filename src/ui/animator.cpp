#include "ui/animator.hpp"

#include <algorithm>
#include <cmath>

namespace wd::ui {

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kSettleEps = 1e-3f;

float cubicBezierComponent(float u, float p1, float p2) {
  const float inv = 1.0f - u;
  return 3.0f * inv * inv * u * p1 + 3.0f * inv * u * u * p2 + u * u * u;
}

float cubicBezierDerivative(float u, float p1, float p2) {
  const float inv = 1.0f - u;
  return 3.0f * inv * inv * p1 + 6.0f * inv * u * (p2 - p1) + 3.0f * u * u * (1.0f - p2);
}

bool stepScalar(float& value, float target, double dtSec, double durationSec) {
  const float diff = target - value;
  if (std::fabs(diff) <= kSettleEps) {
    if (value != target) {
      value = target;
      return true;
    }
    return false;
  }
  if (durationSec <= 0.0 || dtSec <= 0.0) {
    return false;
  }
  const float step = static_cast<float>(dtSec / durationSec);
  const float prev = value;
  if (std::fabs(diff) <= step) {
    value = target;
  } else {
    value += (diff > 0.0f ? step : -step);
  }
  value = std::clamp(value, 0.0f, 1.0f);
  if (std::fabs(target - value) <= kSettleEps) {
    value = target;
  }
  return value != prev;
}

// Analytical critically damped spring step for a scalar offset x(t) = value - target.
void stepCriticallyDamped(float& x, float& v, float omega, float dt) {
  const float expTerm = std::exp(-omega * dt);
  const float c1 = x;
  const float c2 = v + omega * x;
  x = (c1 + c2 * dt) * expTerm;
  v = (v - omega * c2 * dt) * expTerm;
}

domain::Quat slerpQuat(const domain::Quat& aIn, const domain::Quat& bIn, float t) {
  const domain::Quat a = domain::normalize(aIn).value_or(domain::Quat::identity());
  domain::Quat b = domain::normalize(bIn).value_or(domain::Quat::identity());
  float d = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
  if (d < 0.0f) {
    d = -d;
    b = {-b.x, -b.y, -b.z, -b.w};
  }
  t = std::clamp(t, 0.0f, 1.0f);
  if (d > 0.9995f) {
    const domain::Quat lin{
        a.x + (b.x - a.x) * t,
        a.y + (b.y - a.y) * t,
        a.z + (b.z - a.z) * t,
        a.w + (b.w - a.w) * t,
    };
    return domain::normalize(lin).value_or(b);
  }
  const float theta0 = std::acos(std::clamp(d, -1.0f, 1.0f));
  const float theta = theta0 * t;
  const float sinTheta0 = std::sin(theta0);
  const float s0 = std::cos(theta) - d * std::sin(theta) / sinTheta0;
  const float s1 = std::sin(theta) / sinTheta0;
  const domain::Quat out{
      a.x * s0 + b.x * s1,
      a.y * s0 + b.y * s1,
      a.z * s0 + b.z * s1,
      a.w * s0 + b.w * s1,
  };
  return domain::normalize(out).value_or(b);
}

}  // namespace

float evalEaseOutCubicBezier(float t) {
  // cubic-bezier(0.2, 0.8, 0.2, 1.0)
  constexpr float kP1x = 0.2f;
  constexpr float kP1y = 0.8f;
  constexpr float kP2x = 0.2f;
  constexpr float kP2y = 1.0f;

  if (t <= 0.0f) return 0.0f;
  if (t >= 1.0f) return 1.0f;

  float lo = 0.0f;
  float hi = 1.0f;
  float u = t;

  for (int i = 0; i < 6; ++i) {
    const float x = cubicBezierComponent(u, kP1x, kP2x) - t;
    if (std::fabs(x) < 1e-5f) break;
    if (x < 0.0f) {
      lo = u;
    } else {
      hi = u;
    }
    const float dx = cubicBezierDerivative(u, kP1x, kP2x);
    if (std::fabs(dx) < 1e-5f) {
      u = 0.5f * (lo + hi);
    } else {
      const float next = u - x / dx;
      if (next <= lo || next >= hi) {
        u = 0.5f * (lo + hi);
      } else {
        u = next;
      }
    }
  }

  // Bisection fallback to guarantee tight convergence.
  if (std::fabs(cubicBezierComponent(u, kP1x, kP2x) - t) > 1e-4f) {
    for (int i = 0; i < 10; ++i) {
      const float mid = 0.5f * (lo + hi);
      const float x = cubicBezierComponent(mid, kP1x, kP2x) - t;
      if (x < 0.0f) {
        lo = mid;
      } else {
        hi = mid;
      }
      u = mid;
    }
  }

  return std::clamp(cubicBezierComponent(u, kP1y, kP2y), 0.0f, 1.0f);
}

ControlAnimValue PanelAnimSnapshot::lookup(const LayoutItem& item) const {
  if (item.style == ItemStyle::Grabber || item.kind == domain::ControlKind::GrabHandle) {
    const ControlAnimKey key{domain::ActionId::None, 0u, true};
    if (const auto it = controls.find(key); it != controls.end()) {
      return it->second;
    }
    return {item.hovered ? 1.0f : 0.0f, item.active ? 1.0f : 0.0f, 1.0f};
  }

  const ControlAnimKey key{
      item.actionId,
      (item.actionId == domain::ActionId::KbKey) ? item.param : 0u,
      false,
  };
  if (const auto it = controls.find(key); it != controls.end()) {
    return it->second;
  }
  const float fallbackScale = (!degraded && item.enabled)
                                  ? (item.pressed ? 0.97f : (item.hovered ? 1.03f : 1.0f))
                                  : 1.0f;
  return {item.hovered ? 1.0f : 0.0f, item.pressed ? 1.0f : 0.0f, fallbackScale};
}

float PanelAnimator::computeScale(float hoverT, float pressT, bool degraded) {
  if (degraded) return 1.0f;
  const float baseScale = 1.0f + 0.03f * hoverT;
  return baseScale * (1.0f - pressT) + 0.97f * pressT;
}

void PanelAnimator::setTargets(
    const ControlAnimKey* hoveredKey,
    const ControlAnimKey* pressedKey,
    bool grabberHovered,
    bool grabbing,
    bool draggableHover) {
  for (auto& [_, tr] : tracks_) {
    tr.targetHover = 0.0f;
    tr.targetPress = 0.0f;
  }

  if (hoveredKey && !hoveredKey->isGrabber && hoveredKey->actionId != domain::ActionId::None) {
    tracks_[*hoveredKey].targetHover = 1.0f;
  }
  if (pressedKey && !pressedKey->isGrabber && pressedKey->actionId != domain::ActionId::None) {
    tracks_[*pressedKey].targetPress = 1.0f;
  }
  if (grabberHovered || grabbing) {
    const ControlAnimKey gk{domain::ActionId::None, 0u, true};
    auto& tr = tracks_[gk];
    tr.targetHover = grabberHovered ? 1.0f : tr.targetHover;
    tr.targetPress = grabbing ? 1.0f : 0.0f;
  }
  setDragGlowTarget(grabbing ? 1.0f : (draggableHover ? kDragGlowHoverLevel : 0.0f));
}

void PanelAnimator::setDragGlowTarget(float target) {
  const float clamped = std::clamp(target, 0.0f, 1.0f);
  if (std::fabs(clamped - dragGlowTarget_) <= kSettleEps) {
    return;
  }
  dragGlowStart_ = dragGlowT_;
  dragGlowTarget_ = clamped;
  dragGlowProgress_ = 0.0f;
  dragGlowDurationSec_ = (dragGlowTarget_ > dragGlowStart_) ? kDragGlowEnterSec : kDragGlowLeaveSec;
}

void PanelAnimator::setDegraded(bool degraded) {
  degraded_ = degraded;
}

void PanelAnimator::resetImmediate() {
  tracks_.clear();
  dragGlowT_ = 0.0f;
  dragGlowStart_ = 0.0f;
  dragGlowTarget_ = 0.0f;
  dragGlowProgress_ = 1.0f;
}

bool PanelAnimator::advance(double dtSec) {
  const double dt = std::clamp(dtSec, 0.0, 0.1);
  bool changed = false;

  for (auto it = tracks_.begin(); it != tracks_.end();) {
    auto& tr = it->second;
    const double hoverDur = (tr.targetHover > tr.hoverT) ? kHoverEnterSec : kHoverLeaveSec;
    const double pressDur = (tr.targetPress > tr.pressT) ? kPressDownSec : kReleaseReboundSec;

    const bool hChanged = stepScalar(tr.hoverT, tr.targetHover, dt, hoverDur);
    const bool pChanged = stepScalar(tr.pressT, tr.targetPress, dt, pressDur);
    if (hChanged || pChanged) {
      changed = true;
    }

    if (tr.hoverT == 0.0f && tr.pressT == 0.0f && tr.targetHover == 0.0f && tr.targetPress == 0.0f) {
      it = tracks_.erase(it);
    } else {
      ++it;
    }
  }

  if (dragGlowProgress_ < 1.0f) {
    const float prev = dragGlowT_;
    if (dragGlowDurationSec_ > 0.0 && dt > 0.0) {
      dragGlowProgress_ = std::clamp(
          dragGlowProgress_ + static_cast<float>(dt / dragGlowDurationSec_), 0.0f, 1.0f);
      const float eased = evalEaseOutCubicBezier(dragGlowProgress_);
      dragGlowT_ = dragGlowStart_ + (dragGlowTarget_ - dragGlowStart_) * eased;
      if (dragGlowProgress_ >= 1.0f - kSettleEps || std::fabs(dragGlowTarget_ - dragGlowT_) <= kSettleEps) {
        dragGlowProgress_ = 1.0f;
        dragGlowT_ = dragGlowTarget_;
      }
      if (dragGlowT_ != prev) {
        changed = true;
      }
    }
  } else if (std::fabs(dragGlowTarget_ - dragGlowT_) > kSettleEps) {
    dragGlowT_ = dragGlowTarget_;
    changed = true;
  }

  return changed;
}

bool PanelAnimator::hasActive() const {
  if (dragGlowProgress_ < 1.0f || std::fabs(dragGlowTarget_ - dragGlowT_) > kSettleEps) {
    return true;
  }
  for (const auto& [_, tr] : tracks_) {
    if (std::fabs(tr.targetHover - tr.hoverT) > kSettleEps ||
        std::fabs(tr.targetPress - tr.pressT) > kSettleEps) {
      return true;
    }
  }
  return false;
}

PanelAnimSnapshot PanelAnimator::snapshot() const {
  PanelAnimSnapshot snap{};
  snap.degraded = degraded_;
  snap.dragGlowT = dragGlowT_;
  for (const auto& [key, tr] : tracks_) {
    const float eh = evalEaseOutCubicBezier(tr.hoverT);
    const float ep = evalEaseOutCubicBezier(tr.pressT);
    snap.controls.emplace(key, ControlAnimValue{eh, ep, computeScale(eh, ep, degraded_)});
  }
  return snap;
}

void PanelFadeTrack::show() {
  if (mode_ == Mode::Visible || mode_ == Mode::Showing) return;
  startAlpha_ = alpha_;
  startScale_ = (mode_ == Mode::Hidden) ? 0.96f : scale_;
  progress_ = 0.0f;
  mode_ = Mode::Showing;
}

void PanelFadeTrack::hideAnimated() {
  if (mode_ == Mode::Hidden || mode_ == Mode::Hiding) return;
  startAlpha_ = alpha_;
  startScale_ = scale_;
  progress_ = 0.0f;
  mode_ = Mode::Hiding;
}

void PanelFadeTrack::hideImmediate() {
  mode_ = Mode::Hidden;
  progress_ = 0.0f;
  startAlpha_ = 0.0f;
  startScale_ = 1.0f;
  alpha_ = 0.0f;
  scale_ = 1.0f;
}

bool PanelFadeTrack::advance(double dtSec) {
  const double dt = std::clamp(dtSec, 0.0, 0.1);
  if (mode_ != Mode::Showing && mode_ != Mode::Hiding) return false;
  if (dt <= 0.0) return false;

  const float prevAlpha = alpha_;
  const float prevScale = scale_;

  const double dur = (mode_ == Mode::Showing) ? kAppearSec : kDisappearSec;
  progress_ = std::clamp(progress_ + static_cast<float>(dt / dur), 0.0f, 1.0f);
  const float eased = evalEaseOutCubicBezier(progress_);

  if (mode_ == Mode::Showing) {
    alpha_ = startAlpha_ + (1.0f - startAlpha_) * eased;
    scale_ = startScale_ + (1.0f - startScale_) * eased;
    if (progress_ >= 1.0f - kSettleEps) {
      progress_ = 1.0f;
      alpha_ = 1.0f;
      scale_ = 1.0f;
      mode_ = Mode::Visible;
    }
  } else {
    alpha_ = startAlpha_ * (1.0f - eased);
    scale_ = startScale_ + (0.98f - startScale_) * eased;
    if (progress_ >= 1.0f - kSettleEps) {
      progress_ = 1.0f;
      alpha_ = 0.0f;
      scale_ = 1.0f;
      mode_ = Mode::Hidden;
    }
  }

  return (alpha_ != prevAlpha) || (scale_ != prevScale);
}

bool PanelFadeTrack::isOverlayVisible() const {
  return mode_ == Mode::Showing || mode_ == Mode::Visible || (mode_ == Mode::Hiding && alpha_ > 0.001f);
}

bool PanelFadeTrack::isActive() const {
  return mode_ == Mode::Showing || mode_ == Mode::Hiding;
}

void PoseSpringTrack::start(const domain::Pose& from, const domain::Pose& to, float responseSec) {
  const float clampedResp = std::max(0.05f, responseSec);
  omega_ = (2.0f * kPi) / clampedResp;
  targetPose_ = domain::normalizePose(to);
  startRot_ = domain::normalize(from.rotation).value_or(domain::Quat::identity());
  pos_ = from.position;
  vel_ = {};
  rotProgress_ = 0.0f;
  rotVel_ = 0.0f;
  active_ = true;
}

void PoseSpringTrack::cancel() {
  active_ = false;
  vel_ = {};
  rotVel_ = 0.0f;
}

bool PoseSpringTrack::advance(double dtSec, domain::Pose& outPose) {
  if (!active_) return false;
  const float dt = static_cast<float>(std::clamp(dtSec, 0.0, 0.1));
  if (dt <= 0.0f) return false;

  float dx = pos_.x - targetPose_.position.x;
  float dy = pos_.y - targetPose_.position.y;
  float dz = pos_.z - targetPose_.position.z;
  stepCriticallyDamped(dx, vel_.x, omega_, dt);
  stepCriticallyDamped(dy, vel_.y, omega_, dt);
  stepCriticallyDamped(dz, vel_.z, omega_, dt);
  pos_ = {
      targetPose_.position.x + dx,
      targetPose_.position.y + dy,
      targetPose_.position.z + dz,
  };

  float dr = rotProgress_ - 1.0f;
  stepCriticallyDamped(dr, rotVel_, omega_, dt);
  rotProgress_ = 1.0f + dr;

  const float posErr = domain::length(pos_ - targetPose_.position);
  const float rotErr = std::fabs(rotProgress_ - 1.0f);
  const float velErr = domain::length(vel_);
  if (posErr < 0.0005f && rotErr < 0.001f && velErr < 0.005f && std::fabs(rotVel_) < 0.005f) {
    pos_ = targetPose_.position;
    vel_ = {};
    rotProgress_ = 1.0f;
    rotVel_ = 0.0f;
    active_ = false;
    outPose = targetPose_;
    return true;
  }

  outPose = {pos_, slerpQuat(startRot_, targetPose_.rotation, rotProgress_)};
  return true;
}

void DynamicIslandTrack::open() {
  if (mode_ == Mode::Open || mode_ == Mode::Opening) return;
  if (mode_ == Mode::Closed) {
    progress_ = 0.0f;
    vel_ = 0.0f;
  } else {
    progress_ = std::clamp(progress_, 0.0f, 1.0f);
    vel_ = 0.0f;
  }
  mode_ = Mode::Opening;
}

void DynamicIslandTrack::close() {
  if (mode_ == Mode::Closed || mode_ == Mode::Closing) return;
  closeStartT_ = std::clamp(progress_, 0.0f, 1.06f);
  closeProgress_ = 0.0f;
  vel_ = 0.0f;
  mode_ = Mode::Closing;
}

void DynamicIslandTrack::closeImmediate() {
  mode_ = Mode::Closed;
  progress_ = 0.0f;
  vel_ = 0.0f;
  closeStartT_ = 0.0f;
  closeProgress_ = 1.0f;
}

bool DynamicIslandTrack::advance(double dtSec) {
  const float dt = static_cast<float>(std::clamp(dtSec, 0.0, 0.1));
  if (dt <= 0.0f || (mode_ != Mode::Opening && mode_ != Mode::Closing)) return false;

  const float prevProgress = progress_;
  const float prevAlpha = alpha();

  if (mode_ == Mode::Opening) {
    // Analytical slightly-underdamped spring (zeta=0.82, omega=24.0) for crisp Apple-like settle.
    const float x0 = progress_ - 1.0f;
    const float decay = kOpenZeta * kOpenOmega;
    const float omegaD = kOpenOmega * std::sqrt(std::max(0.0f, 1.0f - kOpenZeta * kOpenZeta));
    const float expTerm = std::exp(-decay * dt);
    const float c1 = x0;
    const float c2 = (omegaD > 1e-4f) ? ((vel_ + decay * x0) / omegaD) : 0.0f;
    const float cosT = std::cos(omegaD * dt);
    const float sinT = std::sin(omegaD * dt);
    const float x1 = expTerm * (c1 * cosT + c2 * sinT);
    const float v1 = expTerm * ((-decay * c1 + omegaD * c2) * cosT + (-decay * c2 - omegaD * c1) * sinT);

    progress_ = std::clamp(1.0f + x1, 0.0f, 1.06f);
    vel_ = v1;

    if (std::fabs(progress_ - 1.0f) < kSettleEps && std::fabs(vel_) < 0.005f) {
      progress_ = 1.0f;
      vel_ = 0.0f;
      mode_ = Mode::Open;
    }
  } else {
    closeProgress_ = std::clamp(closeProgress_ + static_cast<float>(dt / kCloseSec), 0.0f, 1.0f);
    const float eased = evalEaseOutCubicBezier(closeProgress_);
    progress_ = closeStartT_ * (1.0f - eased);
    if (closeProgress_ >= 1.0f - kSettleEps || progress_ <= kSettleEps) {
      progress_ = 0.0f;
      closeProgress_ = 1.0f;
      mode_ = Mode::Closed;
    }
  }

  return (std::fabs(progress_ - prevProgress) > 1e-5f) ||
         (std::fabs(alpha() - prevAlpha) > 1e-5f);
}

bool DynamicIslandTrack::isVisible() const {
  return mode_ != Mode::Closed;
}

bool DynamicIslandTrack::isActive() const {
  return mode_ == Mode::Opening || mode_ == Mode::Closing;
}

float DynamicIslandTrack::progress() const {
  return std::clamp(progress_, 0.0f, 1.06f);
}

float DynamicIslandTrack::alpha() const {
  if (mode_ == Mode::Closed) return 0.0f;
  if (mode_ == Mode::Open) return 1.0f;
  if (mode_ == Mode::Closing) {
    return std::clamp(1.0f - evalEaseOutCubicBezier(closeProgress_), 0.0f, 1.0f);
  }
  return std::clamp(progress_ * 1.45f, 0.0f, 1.0f);
}

}  // namespace wd::ui
