#include "domain/desktop_mapping.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace wd::domain {

RectF fitAspectRect(const RectF& bounds, float contentWidth, float contentHeight) {
  if (!bounds.valid() || !(contentWidth > 0.0f) || !(contentHeight > 0.0f)) {
    return {};
  }
  const float boundsAspect = bounds.width / bounds.height;
  const float contentAspect = contentWidth / contentHeight;
  if (contentAspect > boundsAspect) {
    const float w = bounds.width;
    const float h = w / contentAspect;
    return {bounds.x, bounds.y + 0.5f * (bounds.height - h), w, h};
  }
  const float h = bounds.height;
  const float w = h * contentAspect;
  return {bounds.x + 0.5f * (bounds.width - w), bounds.y, w, h};
}

static Vec2 applyInverseRotation(const Vec2& uv, DisplayRotation rot) {
  switch (rot) {
    case DisplayRotation::Deg90:
      return {uv.y, 1.0f - uv.x};
    case DisplayRotation::Deg180:
      return {1.0f - uv.x, 1.0f - uv.y};
    case DisplayRotation::Deg270:
      return {1.0f - uv.y, uv.x};
    case DisplayRotation::Deg0:
    default:
      return uv;
  }
}

std::optional<std::pair<std::int32_t, std::int32_t>> mapScreenPxToVirtualMouse(
    std::int32_t screenX,
    std::int32_t screenY,
    const RectI& virtualDesktopPx) {
  const std::int64_t vw = static_cast<std::int64_t>(virtualDesktopPx.right) - virtualDesktopPx.left;
  const std::int64_t vh = static_cast<std::int64_t>(virtualDesktopPx.bottom) - virtualDesktopPx.top;
  if (vw <= 1 || vh <= 1) return std::nullopt;

  const double nx = static_cast<double>(static_cast<std::int64_t>(screenX) - virtualDesktopPx.left) *
                    65535.0 / static_cast<double>(vw - 1);
  const double ny = static_cast<double>(static_cast<std::int64_t>(screenY) - virtualDesktopPx.top) *
                    65535.0 / static_cast<double>(vh - 1);

  const auto mx = static_cast<std::int32_t>(std::clamp(std::llround(nx), 0LL, 65535LL));
  const auto my = static_cast<std::int32_t>(std::clamp(std::llround(ny), 0LL, 65535LL));
  return std::make_pair(mx, my);
}

std::optional<MappedDesktopPoint> mapPanelUvToDesktop(
    const DesktopMapping& mapping,
    const Vec2& panelUv,
    bool clampToContent) {
  if (!mapping.valid || !isFinite(panelUv) || !mapping.contentRectLogical.valid()) {
    return std::nullopt;
  }
  const std::int64_t mw =
      static_cast<std::int64_t>(mapping.monitorBoundsPx.right) - mapping.monitorBoundsPx.left;
  const std::int64_t mh =
      static_cast<std::int64_t>(mapping.monitorBoundsPx.bottom) - mapping.monitorBoundsPx.top;
  if (mw <= 1 || mh <= 1) return std::nullopt;
  if (!(mapping.logicalPanelSize.x > 0.0f) || !(mapping.logicalPanelSize.y > 0.0f)) {
    return std::nullopt;
  }

  const double logicalX = static_cast<double>(panelUv.x) * mapping.logicalPanelSize.x;
  const double logicalY = static_cast<double>(panelUv.y) * mapping.logicalPanelSize.y;

  double cu = (logicalX - mapping.contentRectLogical.x) / mapping.contentRectLogical.width;
  double cv = (logicalY - mapping.contentRectLogical.y) / mapping.contentRectLogical.height;

  bool clamped = false;
  constexpr double kFloatEdgeEps = 1e-5;
  if (cu < -kFloatEdgeEps || cu > 1.0 + kFloatEdgeEps ||
      cv < -kFloatEdgeEps || cv > 1.0 + kFloatEdgeEps) {
    if (!clampToContent) {
      return std::nullopt;
    }
    clamped = true;
  }
  cu = std::clamp(cu, 0.0, 1.0);
  cv = std::clamp(cv, 0.0, 1.0);

  const Vec2 screenUv = applyInverseRotation(
      {static_cast<float>(cu), static_cast<float>(cv)}, mapping.inverseRotation);

  const double sxF = mapping.monitorBoundsPx.left +
                     static_cast<double>(screenUv.x) * static_cast<double>(mw - 1);
  const double syF = mapping.monitorBoundsPx.top +
                     static_cast<double>(screenUv.y) * static_cast<double>(mh - 1);

  const auto sx = static_cast<std::int32_t>(std::clamp(
      std::llround(sxF),
      static_cast<long long>(mapping.monitorBoundsPx.left),
      static_cast<long long>(mapping.monitorBoundsPx.right) - 1));
  const auto sy = static_cast<std::int32_t>(std::clamp(
      std::llround(syF),
      static_cast<long long>(mapping.monitorBoundsPx.top),
      static_cast<long long>(mapping.monitorBoundsPx.bottom) - 1));

  const auto mouseOpt = mapScreenPxToVirtualMouse(sx, sy, mapping.virtualDesktopPx);
  if (!mouseOpt) return std::nullopt;

  MappedDesktopPoint out{};
  out.screenX = sx;
  out.screenY = sy;
  out.mouseAbsX = mouseOpt->first;
  out.mouseAbsY = mouseOpt->second;
  out.contentUv = {static_cast<float>(cu), static_cast<float>(cv)};
  out.clamped = clamped;
  return out;
}

RectI computeVirtualDesktopRect(const std::vector<MonitorDescriptor>& monitors) {
  if (monitors.empty()) return {};
  bool first = true;
  RectI out{};
  for (const auto& m : monitors) {
    if (!m.boundsPx.valid()) continue;
    if (first) {
      out = m.boundsPx;
      first = false;
    } else {
      out.left = std::min(out.left, m.boundsPx.left);
      out.top = std::min(out.top, m.boundsPx.top);
      out.right = std::max(out.right, m.boundsPx.right);
      out.bottom = std::max(out.bottom, m.boundsPx.bottom);
    }
  }
  return out;
}

}  // namespace wd::domain
