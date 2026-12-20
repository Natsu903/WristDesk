#include "domain/pose_math.hpp"

#include <algorithm>

namespace wd::domain {

Matrix34 poseToMatrix34(const Pose& raw) {
  const Pose p = normalizePose(raw);
  const float x = p.rotation.x;
  const float y = p.rotation.y;
  const float z = p.rotation.z;
  const float w = p.rotation.w;

  const float xx = x * x;
  const float yy = y * y;
  const float zz = z * z;
  const float xy = x * y;
  const float xz = x * z;
  const float yz = y * z;
  const float wx = w * x;
  const float wy = w * y;
  const float wz = w * z;

  Matrix34 out{};
  out.m[0][0] = 1.0f - 2.0f * (yy + zz);
  out.m[0][1] = 2.0f * (xy - wz);
  out.m[0][2] = 2.0f * (xz + wy);
  out.m[0][3] = p.position.x;

  out.m[1][0] = 2.0f * (xy + wz);
  out.m[1][1] = 1.0f - 2.0f * (xx + zz);
  out.m[1][2] = 2.0f * (yz - wx);
  out.m[1][3] = p.position.y;

  out.m[2][0] = 2.0f * (xz - wy);
  out.m[2][1] = 2.0f * (yz + wx);
  out.m[2][2] = 1.0f - 2.0f * (xx + yy);
  out.m[2][3] = p.position.z;
  return out;
}

std::optional<Pose> matrix34ToPose(const Matrix34& mat) {
  for (int r = 0; r < 3; ++r) {
    for (int c = 0; c < 4; ++c) {
      if (!isFinite(mat.m[r][c])) return std::nullopt;
    }
  }

  const Vec3 xAxis{mat.m[0][0], mat.m[1][0], mat.m[2][0]};
  const Vec3 yAxis{mat.m[0][1], mat.m[1][1], mat.m[2][1]};
  const Vec3 zAxis{mat.m[0][2], mat.m[1][2], mat.m[2][2]};

  const float lx = length(xAxis);
  const float ly = length(yAxis);
  const float lz = length(zAxis);
  if (std::fabs(lx - 1.0f) > 0.05f || std::fabs(ly - 1.0f) > 0.05f ||
      std::fabs(lz - 1.0f) > 0.05f) {
    return std::nullopt;
  }

  // Require right-handed orthonormal rotation (det ~ +1, no mirror/negative scale).
  const float det = dot(xAxis, cross(yAxis, zAxis));
  if (std::fabs(det - 1.0f) > 0.05f) {
    return std::nullopt;
  }
  if (std::fabs(dot(xAxis, yAxis)) > 0.05f || std::fabs(dot(xAxis, zAxis)) > 0.05f ||
      std::fabs(dot(yAxis, zAxis)) > 0.05f) {
    return std::nullopt;
  }

  const float r00 = mat.m[0][0], r01 = mat.m[0][1], r02 = mat.m[0][2];
  const float r10 = mat.m[1][0], r11 = mat.m[1][1], r12 = mat.m[1][2];
  const float r20 = mat.m[2][0], r21 = mat.m[2][1], r22 = mat.m[2][2];

  const float trace = r00 + r11 + r22;
  Quat q{};
  if (trace > 0.0f) {
    const float s = std::sqrt(trace + 1.0f) * 2.0f;
    q.w = 0.25f * s;
    q.x = (r21 - r12) / s;
    q.y = (r02 - r20) / s;
    q.z = (r10 - r01) / s;
  } else if (r00 > r11 && r00 > r22) {
    const float s = std::sqrt(1.0f + r00 - r11 - r22) * 2.0f;
    q.w = (r21 - r12) / s;
    q.x = 0.25f * s;
    q.y = (r01 + r10) / s;
    q.z = (r02 + r20) / s;
  } else if (r11 > r22) {
    const float s = std::sqrt(1.0f + r11 - r00 - r22) * 2.0f;
    q.w = (r02 - r20) / s;
    q.x = (r01 + r10) / s;
    q.y = 0.25f * s;
    q.z = (r12 + r21) / s;
  } else {
    const float s = std::sqrt(1.0f + r22 - r00 - r11) * 2.0f;
    q.w = (r10 - r01) / s;
    q.x = (r02 + r20) / s;
    q.y = (r12 + r21) / s;
    q.z = 0.25f * s;
  }

  auto nq = normalize(q);
  if (!nq) return std::nullopt;
  return Pose{{mat.m[0][3], mat.m[1][3], mat.m[2][3]}, *nq};
}

std::optional<PanelPlaneHit> intersectRayPanel(
    const Pose& worldFromPanel,
    float widthMeters,
    float heightMeters,
    const Ray& ray,
    bool allowOutOfBounds,
    float maxRayDistance,
    float epsilon) {
  if (!isValidPose(worldFromPanel) || !isFinite(widthMeters) || !isFinite(heightMeters) ||
      !(widthMeters > 0.0f) || !(heightMeters > 0.0f) || !isFinite(ray.origin) ||
      !isFinite(ray.direction) || !(maxRayDistance > 0.0f)) {
    return std::nullopt;
  }

  const auto rayDirNorm = normalize(ray.direction, epsilon);
  if (!rayDirNorm) return std::nullopt;

  const Pose panelFromWorld = rigidInverse(worldFromPanel);
  const Vec3 localOrigin = transformPoint(panelFromWorld, ray.origin);
  const auto localDirOpt = normalize(transformVector(panelFromWorld, *rayDirNorm), epsilon);
  if (!localDirOpt) return std::nullopt;

  const Vec3 localDir = *localDirOpt;
  // Front face normal is +Z, so incoming rays from the front must have localDir.z < -epsilon.
  if (localDir.z >= -epsilon) return std::nullopt;

  const float distance = -localOrigin.z / localDir.z;
  if (!isFinite(distance) || distance <= 0.0f || distance > maxRayDistance) {
    return std::nullopt;
  }

  const Vec3 localPoint = localOrigin + localDir * distance;
  const float u = 0.5f + localPoint.x / widthMeters;
  const float v = 0.5f - localPoint.y / heightMeters;

  if (!isFinite(u) || !isFinite(v)) return std::nullopt;
  if (!allowOutOfBounds && (u < 0.0f || u > 1.0f || v < 0.0f || v > 1.0f)) {
    return std::nullopt;
  }

  PanelPlaneHit hit{};
  hit.distance = distance;
  hit.localPoint = localPoint;
  hit.worldPoint = transformPoint(worldFromPanel, localPoint);
  hit.uv = {u, v};
  return hit;
}

std::optional<float> panelFacingDot(const Pose& worldFromPanel, const Vec3& eyePosition) {
  if (!isValidPose(worldFromPanel) || !isFinite(eyePosition)) return std::nullopt;
  const Vec3 panelNormal = transformVector(worldFromPanel, {0.0f, 0.0f, 1.0f});
  const auto toEye = normalize(eyePosition - worldFromPanel.position);
  if (!toEye) return std::nullopt;
  return dot(panelNormal, *toEye);
}

Pose makeFacingPose(
    const Vec3& eyePosition,
    const Vec3& eyeForward,
    float distanceMeters,
    float verticalOffsetMeters,
    float extraPitchRadians,
    const Vec3& fallbackHorizontalForward) {
  Vec3 horiz{eyeForward.x, 0.0f, eyeForward.z};
  auto fwd = normalize(horiz, 0.05f);
  if (!fwd) {
    fwd = normalize(Vec3{fallbackHorizontalForward.x, 0.0f, fallbackHorizontalForward.z}, 1e-4f)
              .value_or(Vec3{0.0f, 0.0f, -1.0f});
  }

  const Vec3 pos{
      eyePosition.x + fwd->x * distanceMeters,
      eyePosition.y + verticalOffsetMeters,
      eyePosition.z + fwd->z * distanceMeters,
  };

  // Panel +Z must point back toward eye (-fwd horizontally).
  const float yaw = std::atan2(-fwd->x, -fwd->z);
  const Quat qYaw = fromAxisAngle({0.0f, 1.0f, 0.0f}, yaw);
  const Quat qPitch = fromAxisAngle({1.0f, 0.0f, 0.0f}, extraPitchRadians);
  return {pos, normalize(mul(qYaw, qPitch)).value_or(Quat::identity())};
}

Vec2 smoothHoverUv(const Vec2& prev, const Vec2& target, float dtSeconds, float tauSeconds) {
  if (!isFinite(prev) || !isFinite(target) || !(dtSeconds > 0.0f) || !(tauSeconds > 0.0f)) {
    return target;
  }
  const float dx = target.x - prev.x;
  const float dy = target.y - prev.y;
  const float speed = std::sqrt(dx * dx + dy * dy) / std::max(dtSeconds, 1e-4f);
  // Reduce smoothing during fast sweeps so the cursor stays crisp (spec 8.2.4).
  const float effectiveTau = speed > 1.5f ? tauSeconds * 0.25f : tauSeconds;
  const float alpha = 1.0f - std::exp(-dtSeconds / effectiveTau);
  return {prev.x + dx * alpha, prev.y + dy * alpha};
}

}  // namespace wd::domain
