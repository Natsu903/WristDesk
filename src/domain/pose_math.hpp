#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <optional>

namespace wd::domain {

// Coordinate convention (spec 8.2):
// Right-handed, meters, column vectors.
// +X right, +Y up, -Z forward.
// Panel local origin is center, front face normal is +Z.

struct Vec2 {
  float x{0.0f};
  float y{0.0f};

  constexpr Vec2 operator+(const Vec2& o) const { return {x + o.x, y + o.y}; }
  constexpr Vec2 operator-(const Vec2& o) const { return {x - o.x, y - o.y}; }
  constexpr Vec2 operator*(float s) const { return {x * s, y * s}; }
};

struct Vec3 {
  float x{0.0f};
  float y{0.0f};
  float z{0.0f};

  constexpr Vec3 operator+(const Vec3& o) const { return {x + o.x, y + o.y, z + o.z}; }
  constexpr Vec3 operator-(const Vec3& o) const { return {x - o.x, y - o.y, z - o.z}; }
  constexpr Vec3 operator-() const { return {-x, -y, -z}; }
  constexpr Vec3 operator*(float s) const { return {x * s, y * s, z * s}; }
  constexpr Vec3& operator+=(const Vec3& o) {
    x += o.x;
    y += o.y;
    z += o.z;
    return *this;
  }
};

inline bool isFinite(float v) { return std::isfinite(v); }
inline bool isFinite(const Vec2& v) { return isFinite(v.x) && isFinite(v.y); }
inline bool isFinite(const Vec3& v) { return isFinite(v.x) && isFinite(v.y) && isFinite(v.z); }

constexpr float dot(const Vec3& a, const Vec3& b) {
  return a.x * b.x + a.y * b.y + a.z * b.z;
}

constexpr Vec3 cross(const Vec3& a, const Vec3& b) {
  return {
      a.y * b.z - a.z * b.y,
      a.z * b.x - a.x * b.z,
      a.x * b.y - a.y * b.x,
  };
}

inline float lengthSq(const Vec3& v) { return dot(v, v); }
inline float length(const Vec3& v) { return std::sqrt(lengthSq(v)); }

inline std::optional<Vec3> normalize(const Vec3& v, float eps = 1e-6f) {
  if (!isFinite(v)) return std::nullopt;
  const float len = length(v);
  if (!(len > eps)) return std::nullopt;
  return Vec3{v.x / len, v.y / len, v.z / len};
}

struct Quat {
  float x{0.0f};
  float y{0.0f};
  float z{0.0f};
  float w{1.0f};

  static constexpr Quat identity() { return {0.0f, 0.0f, 0.0f, 1.0f}; }
};

inline bool isFinite(const Quat& q) {
  return isFinite(q.x) && isFinite(q.y) && isFinite(q.z) && isFinite(q.w);
}

inline float quatNormSq(const Quat& q) {
  return q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
}

inline std::optional<Quat> normalize(const Quat& q, float eps = 1e-6f) {
  if (!isFinite(q)) return std::nullopt;
  const float n = std::sqrt(quatNormSq(q));
  if (!(n > eps)) return std::nullopt;
  return Quat{q.x / n, q.y / n, q.z / n, q.w / n};
}

constexpr Quat conjugate(const Quat& q) { return {-q.x, -q.y, -q.z, q.w}; }

constexpr Quat mul(const Quat& a, const Quat& b) {
  return {
      a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
      a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
      a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
      a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
  };
}

inline Vec3 rotate(const Quat& q, const Vec3& v) {
  const Vec3 qv{q.x, q.y, q.z};
  const Vec3 t = cross(qv, v) * 2.0f;
  return v + t * q.w + cross(qv, t);
}

inline Quat fromAxisAngle(const Vec3& axis, float radians) {
  const auto n = normalize(axis);
  if (!n) return Quat::identity();
  const float half = radians * 0.5f;
  const float s = std::sin(half);
  return {n->x * s, n->y * s, n->z * s, std::cos(half)};
}

struct Pose {
  Vec3 position{};
  Quat rotation{Quat::identity()};

  static constexpr Pose identity() { return {{0.0f, 0.0f, 0.0f}, Quat::identity()}; }
};

inline bool isValidPose(const Pose& p, float eps = 1e-4f) {
  if (!isFinite(p.position) || !isFinite(p.rotation)) return false;
  const float ns = quatNormSq(p.rotation);
  return std::fabs(ns - 1.0f) < 0.05f && ns > eps;
}

inline Pose normalizePose(const Pose& p) {
  const auto q = normalize(p.rotation).value_or(Quat::identity());
  return {p.position, q};
}

inline Pose rigidInverse(const Pose& p) {
  const Quat qi = conjugate(normalize(p.rotation).value_or(Quat::identity()));
  return {rotate(qi, -p.position), qi};
}

inline Pose compose(const Pose& parentFromChild, const Pose& childLocal) {
  const Quat qp = normalize(parentFromChild.rotation).value_or(Quat::identity());
  const Quat qc = normalize(childLocal.rotation).value_or(Quat::identity());
  return {
      parentFromChild.position + rotate(qp, childLocal.position),
      normalize(mul(qp, qc)).value_or(Quat::identity()),
  };
}

inline Vec3 transformPoint(const Pose& worldFromLocal, const Vec3& localPoint) {
  return worldFromLocal.position + rotate(worldFromLocal.rotation, localPoint);
}

inline Vec3 transformVector(const Pose& worldFromLocal, const Vec3& localVec) {
  return rotate(worldFromLocal.rotation, localVec);
}

// Row-major 3x4 matching OpenVR HmdMatrix34_t layout without including openvr.h.
struct Matrix34 {
  std::array<std::array<float, 4>, 3> m{{
      {1.0f, 0.0f, 0.0f, 0.0f},
      {0.0f, 1.0f, 0.0f, 0.0f},
      {0.0f, 0.0f, 1.0f, 0.0f},
  }};
};

Matrix34 poseToMatrix34(const Pose& p);
std::optional<Pose> matrix34ToPose(const Matrix34& mat);

struct Ray {
  Vec3 origin{};
  Vec3 direction{0.0f, 0.0f, -1.0f};
};

struct PanelPlaneHit {
  float distance{0.0f};
  Vec3 worldPoint{};
  Vec3 localPoint{};
  Vec2 uv{};  // Top-left origin: u in [0,1] left->right, v in [0,1] top->bottom.
};

std::optional<PanelPlaneHit> intersectRayPanel(
    const Pose& worldFromPanel,
    float widthMeters,
    float heightMeters,
    const Ray& ray,
    bool allowOutOfBounds = false,
    float maxRayDistance = 5.0f,
    float epsilon = 1e-5f);

// Returns dot(panelNormal, normalize(eyePos - panelCenter)).
// Panel front normal is local +Z transformed by worldFromPanel.
std::optional<float> panelFacingDot(const Pose& worldFromPanel, const Vec3& eyePosition);

// Builds a standing-space pose facing horizontally toward the eye (yaw only + optional pitch).
Pose makeFacingPose(
    const Vec3& eyePosition,
    const Vec3& eyeForward,
    float distanceMeters,
    float verticalOffsetMeters,
    float extraPitchRadians,
    const Vec3& fallbackHorizontalForward = {0.0f, 0.0f, -1.0f});

// Exponential smoothing helper: alpha = 1 - exp(-dt / tau).
Vec2 smoothHoverUv(const Vec2& prev, const Vec2& target, float dtSeconds, float tauSeconds = 0.012f);

}  // namespace wd::domain
