#pragma once

#include "engine/math.h"

#include <cmath>
#include <cstdint>

// Large-world coordinates. The authority holds positions in double precision; simulation and rendering use single precision
// relative to a local frame. A frame is a double-precision origin plus an orientation, so it can sit anywhere in the world,
// stand on a curved surface (its local +Y points away from a body's centre), and later move or rotate. Independent frames let
// geographically separated players each keep millimetre precision.
//
//     local  = inverse(rotation) * (world - origin)        (computed in double, then narrowed to float)
//     world  = origin + rotation * local
namespace ce::engine
{
struct DVec3 {
    double x = 0.0, y = 0.0, z = 0.0;
    friend DVec3 operator+(DVec3 a, DVec3 b) noexcept { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
    friend DVec3 operator-(DVec3 a, DVec3 b) noexcept { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
    friend DVec3 operator*(DVec3 a, double s) noexcept { return {a.x * s, a.y * s, a.z * s}; }
    friend bool operator==(DVec3 a, DVec3 b) noexcept { return a.x == b.x && a.y == b.y && a.z == b.z; }
};
inline double Dot(DVec3 a, DVec3 b) noexcept { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline DVec3 Cross(DVec3 a, DVec3 b) noexcept { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline double Length(DVec3 a) noexcept { return std::sqrt(Dot(a, a)); }
inline DVec3 Normalize(DVec3 a) noexcept { const double l = Length(a); return l > 0.0 ? a * (1.0 / l) : DVec3{0.0, 1.0, 0.0}; }

// Unit quaternion in double precision.
struct DQuat {
    double w = 1.0, x = 0.0, y = 0.0, z = 0.0;
    friend DQuat operator*(DQuat a, DQuat b) noexcept
    {
        return {a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z, a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
                a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x, a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w};
    }
    [[nodiscard]] DQuat Conjugate() const noexcept { return {w, -x, -y, -z}; }
    [[nodiscard]] DQuat Normalized() const noexcept
    {
        const double n = std::sqrt(w * w + x * x + y * y + z * z);
        return n > 0.0 ? DQuat{w / n, x / n, y / n, z / n} : DQuat{};
    }
    [[nodiscard]] DVec3 Rotate(DVec3 v) const noexcept
    {
        // v' = v + 2w(q x v) + 2 q x (q x v), q = (x, y, z)
        const DVec3 q{x, y, z};
        const DVec3 t = Cross(q, v) * 2.0;
        return v + t * w + Cross(q, t);
    }
    // The shortest rotation taking unit vector `from` to unit vector `to`.
    [[nodiscard]] static DQuat FromTo(DVec3 from, DVec3 to) noexcept;
};

inline DQuat DQuat::FromTo(DVec3 from, DVec3 to) noexcept
{
    const double d = Dot(from, to);
    if (d < -1.0 + 1e-15) {
        // Opposite vectors: any perpendicular axis gives a half turn.
        DVec3 axis = Cross(DVec3{1, 0, 0}, from);
        if (Length(axis) < 1e-6) axis = Cross(DVec3{0, 0, 1}, from);
        axis = Normalize(axis);
        return {0.0, axis.x, axis.y, axis.z};
    }
    const DVec3 c = Cross(from, to);
    return DQuat{1.0 + d, c.x, c.y, c.z}.Normalized();
}

// Transform::eulerRotationRadians as a quaternion and back, in the physics convention (Jolt's Quat::sEulerAngles): rotate about
// X, then Y, then Z, so q = qz * qy * qx. Double precision, so an orientation can be carried through zone frames without drift.
[[nodiscard]] inline DQuat QuatFromEuler(Vec3 euler) noexcept
{
    const double hx = 0.5 * euler.x, hy = 0.5 * euler.y, hz = 0.5 * euler.z;
    const double cx = std::cos(hx), sx = std::sin(hx), cy = std::cos(hy), sy = std::sin(hy), cz = std::cos(hz), sz = std::sin(hz);
    return DQuat{cz * cy * cx + sz * sy * sx, cz * cy * sx - sz * sy * cx, cz * sy * cx + sz * cy * sx, sz * cy * cx - cz * sy * sx};
}
[[nodiscard]] inline Vec3 EulerFromQuat(DQuat q) noexcept
{
    q = q.Normalized();
    const double x = std::atan2(2.0 * (q.w * q.x + q.y * q.z), 1.0 - 2.0 * (q.x * q.x + q.y * q.y));
    const double s = 2.0 * (q.w * q.y - q.z * q.x);
    const double y = std::abs(s) >= 1.0 ? std::copysign(1.5707963267948966, s) : std::asin(s);
    const double z = std::atan2(2.0 * (q.w * q.z + q.x * q.y), 1.0 - 2.0 * (q.y * q.y + q.z * q.z));
    return {static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)};
}

// What a frame change does to a point in the OLD local space: newLocal = rotation * (oldLocal - translation).
struct FrameShift {
    Vec3 translation{};   // the new origin, expressed in the old local space
    float rotation[4] = {1.0f, 0.0f, 0.0f, 0.0f}; // w, x, y, z of the rotation from old local axes to new local axes
};

struct Frame {
    DVec3 origin;
    DQuat rotation;

    [[nodiscard]] Vec3 ToLocalPoint(DVec3 world) const noexcept
    {
        const DVec3 l = rotation.Conjugate().Rotate(world - origin);
        return {static_cast<float>(l.x), static_cast<float>(l.y), static_cast<float>(l.z)};
    }
    [[nodiscard]] DVec3 ToWorldPoint(Vec3 local) const noexcept
    {
        return origin + rotation.Rotate({local.x, local.y, local.z});
    }
    [[nodiscard]] Vec3 ToLocalDirection(DVec3 world) const noexcept
    {
        const DVec3 l = rotation.Conjugate().Rotate(world);
        return {static_cast<float>(l.x), static_cast<float>(l.y), static_cast<float>(l.z)};
    }
    [[nodiscard]] DVec3 ToWorldDirection(Vec3 local) const noexcept { return rotation.Rotate({local.x, local.y, local.z}); }

    // Moves the frame to a new origin and orientation and reports what that does to local coordinates, so every body and
    // transform in the frame can be shifted in one step. Positions stay exact in double precision; only the float local
    // coordinates are recomputed.
    // What moving this frame to a new origin and orientation would do to local coordinates, without moving it.
    [[nodiscard]] FrameShift ShiftTo(DVec3 newOrigin, DQuat newRotation) const noexcept
    {
        FrameShift shift;
        shift.translation = ToLocalPoint(newOrigin);
        const DQuat relative = (rotation.Conjugate() * newRotation.Normalized()).Conjugate(); // old local -> new local
        shift.rotation[0] = static_cast<float>(relative.w);
        shift.rotation[1] = static_cast<float>(relative.x);
        shift.rotation[2] = static_cast<float>(relative.y);
        shift.rotation[3] = static_cast<float>(relative.z);
        return shift;
    }
    FrameShift MoveTo(DVec3 newOrigin, DQuat newRotation) noexcept
    {
        const FrameShift shift = ShiftTo(newOrigin, newRotation);
        origin = newOrigin;
        rotation = newRotation.Normalized();
        return shift;
    }
};

// A spatial body: a place with its own gravity that frames stand on. Its position and orientation are in the absolute frame;
// fixed bodies are the initial case, and nothing here assumes a body cannot move or rotate later. `extent` is informational
// (a sphere's radius, or 0 for flat ground); the engine imposes no size limit. The game supplies every value.
struct SpatialBody {
    std::int64_t id = 0;
    DVec3 center;
    DQuat orientation;
    double extent = 0.0;
    double surfaceGravity = 9.81;

    // The direction a frame at `world` treats as up: away from the centre. A point at the centre has no up and uses +Y.
    [[nodiscard]] DVec3 UpAt(DVec3 world) const noexcept { return Normalize(world - center); }
};

// The frame for standing on `body` at `world`. `previous` carries orientation along the surface by parallel transport, the
// shortest rotation between successive up vectors, so heading does not twist and there is no pole singularity.
inline Frame SurfaceFrame(const SpatialBody& body, DVec3 world, const Frame* previous = nullptr) noexcept
{
    const DVec3 up = body.UpAt(world);
    DQuat rotation;
    if (previous != nullptr) {
        const DVec3 oldUp = previous->rotation.Rotate({0.0, 1.0, 0.0});
        rotation = (DQuat::FromTo(oldUp, up) * previous->rotation).Normalized();
    } else {
        rotation = DQuat::FromTo({0.0, 1.0, 0.0}, up);
    }
    return {world, rotation};
}
} // namespace ce::engine
