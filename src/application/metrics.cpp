#include "application/metrics.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace wd::app {

template <std::size_t Capacity>
LatencyStats RingLatencySampler<Capacity>::compute() const {
  LatencyStats st{};
  if (count_ == 0) return st;

  std::vector<double> sorted(samples_.begin(), samples_.begin() + static_cast<std::ptrdiff_t>(count_));
  std::sort(sorted.begin(), sorted.end());

  auto pct = [&](double p) {
    const double idx = p * static_cast<double>(sorted.size() - 1);
    const auto i = static_cast<std::size_t>(std::round(idx));
    return sorted[std::min(i, sorted.size() - 1)];
  };

  st.sampleCount = static_cast<std::uint32_t>(count_);
  st.p50Ms = pct(0.50);
  st.p95Ms = pct(0.95);
  st.p99Ms = pct(0.99);
  st.maxMs = sorted.back();
  return st;
}

template class RingLatencySampler<256>;

namespace {
constexpr std::array<std::uint32_t, 5> kFpsSteps = {15, 24, 30, 45, 60};
constexpr std::array<std::uint32_t, 4> kEdgeSteps = {1280, 1600, 1920, 2560};
}  // namespace

void AdaptiveQualityController::setUserPreset(PerformancePreset preset, bool adaptive) {
  preset_ = preset;
  adaptive_ = adaptive;
  const auto t = targetForPreset(preset);
  current_ = {t.activeFps, t.maxLongEdgePx};
  overloadStreak_ = 0;
  hasUnderBudget_ = false;
}

void AdaptiveQualityController::setCustomTarget(std::uint32_t fps, std::uint32_t maxLongEdgePx) {
  adaptive_ = false;
  current_ = {clampAllowedDesktopFps(fps), clampAllowedDesktopLongEdge(maxLongEdgePx)};
  overloadStreak_ = 0;
  hasUnderBudget_ = false;
}

void AdaptiveQualityController::reset() {
  setUserPreset(preset_, adaptive_);
  lastEval_ = {};
  lastChange_ = {};
}

bool AdaptiveQualityController::evaluate(
    domain::TimePoint now,
    double loopCpuP95Ms,
    double gpuComposeP95Ms,
    double frameAgeP95Ms) {
  if (!adaptive_) return false;
  if (lastEval_.count() != 0 && domain::toSeconds(now - lastEval_) < 2.0) {
    return false;
  }
  lastEval_ = now;

  const auto maxTarget = targetForPreset(preset_);
  // Budgets from spec 12.2: CPU p95 <= 1.0ms, GPU compose p95 <= 1.0ms, frame age p95 <= 45ms.
  const bool overloaded =
      (loopCpuP95Ms > 1.0) || (gpuComposeP95Ms > 1.0) || (frameAgeP95Ms > 45.0);
  const bool comfortablyUnder =
      (loopCpuP95Ms <= 0.7) && (gpuComposeP95Ms <= 0.7) && (frameAgeP95Ms <= 31.5);

  const bool cooldownPassed =
      (lastChange_.count() == 0) || (domain::toSeconds(now - lastChange_) >= 5.0);

  if (overloaded) {
    ++overloadStreak_;
    hasUnderBudget_ = false;
    if (overloadStreak_ >= 3 && cooldownPassed) {
      overloadStreak_ = 0;
      RuntimeQualityLevel next = current_;
      // Degrade FPS first: 60 -> 45 -> 30 -> 24 -> 15.
      auto fpsIt = std::lower_bound(kFpsSteps.begin(), kFpsSteps.end(), current_.fps);
      if (fpsIt != kFpsSteps.begin()) {
        next.fps = *(fpsIt - 1);
      } else {
        // Then degrade long edge: 2560 -> 1920 -> 1600 -> 1280.
        auto edgeIt = std::lower_bound(kEdgeSteps.begin(), kEdgeSteps.end(), current_.maxLongEdgePx);
        if (edgeIt != kEdgeSteps.begin()) {
          next.maxLongEdgePx = *(edgeIt - 1);
        }
      }
      if (next != current_) {
        current_ = next;
        lastChange_ = now;
        return true;
      }
    }
    return false;
  }

  overloadStreak_ = 0;
  if (comfortablyUnder) {
    if (!hasUnderBudget_) {
      hasUnderBudget_ = true;
      underBudgetSince_ = now;
    } else if (cooldownPassed && domain::toSeconds(now - underBudgetSince_) >= 15.0) {
      RuntimeQualityLevel next = current_;
      // Recover edge first up to preset, or FPS up to preset.
      if (current_.maxLongEdgePx < maxTarget.maxLongEdgePx) {
        auto edgeIt = std::upper_bound(kEdgeSteps.begin(), kEdgeSteps.end(), current_.maxLongEdgePx);
        if (edgeIt != kEdgeSteps.end()) {
          next.maxLongEdgePx = std::min(*edgeIt, maxTarget.maxLongEdgePx);
        }
      } else if (current_.fps < maxTarget.activeFps) {
        auto fpsIt = std::upper_bound(kFpsSteps.begin(), kFpsSteps.end(), current_.fps);
        if (fpsIt != kFpsSteps.end()) {
          next.fps = std::min(*fpsIt, maxTarget.activeFps);
        }
      }
      if (next != current_) {
        current_ = next;
        lastChange_ = now;
        hasUnderBudget_ = false;
        return true;
      }
    }
  } else {
    hasUnderBudget_ = false;
  }
  return false;
}

}  // namespace wd::app
