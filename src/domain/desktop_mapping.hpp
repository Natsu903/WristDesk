#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "domain/pose_math.hpp"
#include "domain/types.hpp"

namespace wd::domain {

struct RectI {
  std::int32_t left{0};
  std::int32_t top{0};
  std::int32_t right{0};   // exclusive
  std::int32_t bottom{0};  // exclusive

  constexpr std::int32_t width() const { return right - left; }
  constexpr std::int32_t height() const { return bottom - top; }
  constexpr bool valid() const { return width() > 0 && height() > 0; }
};

struct RectF {
  float x{0.0f};
  float y{0.0f};
  float width{0.0f};
  float height{0.0f};

  constexpr float right() const { return x + width; }
  constexpr float bottom() const { return y + height; }
  constexpr bool valid() const { return width > 0.0f && height > 0.0f; }

  constexpr bool contains(float px, float py) const {
    return px >= x && px <= right() && py >= y && py <= bottom();
  }
};

enum class DisplayRotation : std::uint8_t {
  Deg0 = 0,
  Deg90,
  Deg180,
  Deg270,
};

struct MonitorDescriptor {
  std::string devicePath;  // Stable OS device path (never index or HMONITOR).
  std::string friendlyName;
  RectI boundsPx{};        // Signed physical pixel rect, right/bottom exclusive.
  std::uint32_t dpiX{96};
  std::uint32_t dpiY{96};
  bool isPrimary{false};
  bool isHdr{false};
  DisplayRotation rotation{DisplayRotation::Deg0};
  std::uint64_t adapterLuid{0};
  std::uint64_t sessionHandle{0};  // Opaque HMONITOR cast; never persisted.
};

struct DesktopMapping {
  SourceEpoch sourceEpoch{};
  RectI monitorBoundsPx{};
  RectI virtualDesktopPx{};
  Vec2 logicalPanelSize{1.0f, 1.0f};
  RectF contentRectLogical{0.0f, 0.0f, 1.0f, 1.0f};
  DisplayRotation inverseRotation{DisplayRotation::Deg0};
  bool valid{false};
};

struct MappedDesktopPoint {
  std::int32_t screenX{0};
  std::int32_t screenY{0};
  std::int32_t mouseAbsX{0};
  std::int32_t mouseAbsY{0};
  Vec2 contentUv{};
  bool clamped{false};
};

// Computes aspect-preserving content rect inside available area (spec 3.2).
RectF fitAspectRect(const RectF& bounds, float contentWidth, float contentHeight);

// Computes reversible panel UV -> physical monitor px -> virtual desktop mouse coords (spec 9.1).
// Returns std::nullopt if mapping invalid or (when !clampToContent) point outside content rect.
std::optional<MappedDesktopPoint> mapPanelUvToDesktop(
    const DesktopMapping& mapping,
    const Vec2& panelUv,
    bool clampToContent = false);

// Helper to map a monitor physical pixel to Win32 MOUSEEVENTF_ABSOLUTE|VIRTUALDESK [0..65535].
std::optional<std::pair<std::int32_t, std::int32_t>> mapScreenPxToVirtualMouse(
    std::int32_t screenX,
    std::int32_t screenY,
    const RectI& virtualDesktopPx);

// Computes union virtual desktop rectangle from monitor descriptors.
RectI computeVirtualDesktopRect(const std::vector<MonitorDescriptor>& monitors);

}  // namespace wd::domain
