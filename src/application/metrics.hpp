#pragma once

#include <array>
#include <cstdint>
#include <string>

#include "application/settings_model.hpp"
#include "domain/types.hpp"

namespace wd::app {

struct LatencyStats {
  double p50Ms{0.0};
  double p95Ms{0.0};
  double p99Ms{0.0};
  double maxMs{0.0};
  std::uint32_t sampleCount{0};
};

template <std::size_t Capacity = 256>
class RingLatencySampler {
 public:
  void pushMs(double ms) {
    if (!std::isfinite(ms) || ms < 0.0) return;
    samples_[writeIdx_] = ms;
    writeIdx_ = (writeIdx_ + 1) % Capacity;
    if (count_ < Capacity) ++count_;
  }

  void clear() {
    writeIdx_ = 0;
    count_ = 0;
  }

  LatencyStats compute() const;

 private:
  std::array<double, Capacity> samples_{};
  std::size_t writeIdx_{0};
  std::size_t count_{0};
};

extern template class RingLatencySampler<256>;

struct MetricsSnapshot {
  std::uint64_t framesArrived{0};
  std::uint64_t framesReplaced{0};
  std::uint64_t framesComposed{0};
  std::uint64_t framesSubmitted{0};
  std::uint64_t deviceRebuilds{0};
  std::uint32_t inputQueueHighWatermark{0};
  LatencyStats vrLoopActiveCpu{};
  LatencyStats gpuCompose{};
  LatencyStats frameAge{};
  LatencyStats imeResponse{};
};

// Adaptive degradation policy (spec 12.3):
// - Evaluate every 2 seconds.
// - 3 consecutive overloaded windows -> degrade one step (FPS first, then long edge).
// - 15 seconds below 70% of budget -> upgrade one step (if allowed by user preset).
// - Minimum 5s cooldown between changes.
struct RuntimeQualityLevel {
  std::uint32_t fps{45};
  std::uint32_t maxLongEdgePx{1600};
  bool operator==(const RuntimeQualityLevel&) const = default;
};

class AdaptiveQualityController {
 public:
  void setUserPreset(PerformancePreset preset, bool adaptive);
  void setCustomTarget(std::uint32_t fps, std::uint32_t maxLongEdgePx);
  void reset();

  // Check window expiry BEFORE sorting/computing percentiles (fixes M05 & Q03!).
  bool shouldEvaluate(domain::TimePoint now) const {
    if (!adaptive_) return false;
    return lastEval_.count() == 0 || domain::toSeconds(now - lastEval_) >= 2.0;
  }

  // Returns true if currentLevel changed.
  bool evaluate(
      domain::TimePoint now,
      double loopCpuP95Ms,
      double gpuComposeP95Ms,
      double frameAgeP95Ms);

  RuntimeQualityLevel currentLevel() const { return current_; }
  std::uint32_t overloadStreak() const { return overloadStreak_; }

 private:
  PerformancePreset preset_{PerformancePreset::Balanced};
  bool adaptive_{true};
  RuntimeQualityLevel current_{45, 1600};
  domain::TimePoint lastEval_{};
  domain::TimePoint lastChange_{};
  domain::TimePoint underBudgetSince_{};
  bool hasUnderBudget_{false};
  std::uint32_t overloadStreak_{0};
};

}  // namespace wd::app
