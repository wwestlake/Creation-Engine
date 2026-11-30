#include "engine/large_world.h"

#include <cmath>
#include <cstdio>
#include <random>

using namespace ce::engine;

namespace
{
int failures = 0;
void expect(bool ok, const char* what) { if (!ok) { std::printf("FAIL: %s\n", what); ++failures; } }
double Distance(DVec3 a, DVec3 b) { return Length(a - b); }

Vec3 Apply(const FrameShift& shift, Vec3 local)
{
    const DQuat rotation{shift.rotation[0], shift.rotation[1], shift.rotation[2], shift.rotation[3]};
    const DVec3 moved = rotation.Rotate({double(local.x) - shift.translation.x, double(local.y) - shift.translation.y, double(local.z) - shift.translation.z});
    return {static_cast<float>(moved.x), static_cast<float>(moved.y), static_cast<float>(moved.z)};
}
} // namespace

int main()
{
    std::mt19937_64 random(1234);
    std::uniform_real_distribution<double> unit(-1.0, 1.0);

    // Separated players: each frame sits at its own place, so local precision does not depend on how far from the origin it is.
    for (const double distance : {1.0e3, 1.0e6, 1.0e9, 1.0e11}) {
        const DVec3 place{distance * 0.6, -distance * 0.3, distance * 0.7};
        Frame frame{place, DQuat::FromTo({0, 1, 0}, Normalize({0.3, 0.8, -0.5}))};
        double worst = 0.0;
        for (int i = 0; i < 2000; ++i) {
            const Vec3 local{float(unit(random) * 500), float(unit(random) * 500), float(unit(random) * 500)};
            const DVec3 world = frame.ToWorldPoint(local);
            const Vec3 back = frame.ToLocalPoint(world);
            worst = std::fmax(worst, Distance({back.x, back.y, back.z}, {local.x, local.y, local.z}));
        }
        std::printf("frame at %.0e m: local round trip worst error %.3g m\n", distance, worst);
        // The round trip is limited by the double ulp at the world coordinate, not by float: 1e-3 m even at 1e11 m... or better.
        expect(worst < 1e-4 + distance * 2.5e-16, "a frame keeps local coordinates precise wherever it is");
        expect(distance > 1.0e9 || worst < 1e-4, "within a billion metres a local round trip is accurate to 0.1 mm");
    }

    // Standing on a body: local up is away from the centre.
    const SpatialBody planet{1, {1.0e9, 2.0e9, -3.0e9}, {}, 20000.0, 9.81};
    const DVec3 spot = planet.center + Normalize({0.2, 0.7, 0.4}) * planet.extent;
    const Frame standing = SurfaceFrame(planet, spot);
    const DVec3 up = standing.ToWorldDirection({0, 1, 0});
    expect(Distance(up, planet.UpAt(spot)) < 1e-12, "local up points away from the body's centre");
    expect(Distance(standing.ToWorldPoint({0, 0, 0}), spot) == 0.0, "the frame origin is the standing point");
    const Vec3 centreLocal = standing.ToLocalPoint(planet.center);
    expect(std::fabs(centreLocal.x) < 1e-2 && std::fabs(centreLocal.z) < 1e-2 && std::fabs(centreLocal.y + 20000.0) < 1e-2,
           "the body's centre lies straight below the origin");

    // A rebase leaves every position unchanged in absolute terms.
    {
        Frame frame = standing;
        Vec3 locals[64];
        DVec3 worlds[64];
        for (int i = 0; i < 64; ++i) {
            locals[i] = {float(unit(random) * 300), float(unit(random) * 40), float(unit(random) * 300)};
            worlds[i] = frame.ToWorldPoint(locals[i]);
        }
        const DVec3 newSpot = planet.center + Normalize(spot - planet.center + DVec3{150.0, 20.0, -90.0}) * planet.extent;
        const Frame target = SurfaceFrame(planet, newSpot, &frame);
        const FrameShift shift = frame.MoveTo(target.origin, target.rotation);
        double worst = 0.0;
        for (int i = 0; i < 64; ++i) worst = std::fmax(worst, Distance(frame.ToWorldPoint(Apply(shift, locals[i])), worlds[i]));
        std::printf("rebase 200 m along a 20 km body: worst absolute drift %.3g m\n", worst);
        expect(worst < 1e-3, "a rebase keeps every entity where it was");
    }

    // Walking all the way around a 20 km body: rebase every 100 m, carrying the frame by parallel transport.
    {
        const double radius = 20000.0;
        const SpatialBody smallWorld{2, {0, 0, 0}, {}, radius, 9.81};
        const DVec3 start{radius, 0, 0};
        Frame frame = SurfaceFrame(smallWorld, start);
        const Frame first = frame;
        const int steps = 1257; // 2 pi r / 100 m
        const double angle = 2.0 * 3.14159265358979323846 / steps;
        double worstTilt = 0.0;
        // Heading is the local +Z direction; walking a great circle, the heading should end where it began.
        for (int i = 1; i <= steps; ++i) {
            const DVec3 point{radius * std::cos(angle * i), radius * std::sin(angle * i), 0.0};
            const Frame next = SurfaceFrame(smallWorld, point, &frame);
            frame.MoveTo(next.origin, next.rotation);
            worstTilt = std::fmax(worstTilt, Distance(frame.ToWorldDirection({0, 1, 0}), smallWorld.UpAt(point)));
        }
        const double headingError = Distance(frame.ToWorldDirection({0, 0, 1}), first.ToWorldDirection({0, 0, 1}));
        const double upError = Distance(frame.ToWorldDirection({0, 1, 0}), first.ToWorldDirection({0, 1, 0}));
        std::printf("circumnavigation: %d rebases, up error %.3g, heading error after the loop %.3g\n", steps, upError, headingError);
        expect(worstTilt < 1e-9, "up stays radial through every rebase");
        expect(upError < 1e-9 && headingError < 1e-9, "heading returns unchanged after a full great circle (no twist, no pole trouble)");
    }

    // A walk through a pole is as well behaved as any other.
    {
        const SpatialBody world{3, {0, 0, 0}, {}, 50000.0, 9.81};
        Frame frame = SurfaceFrame(world, {0, 50000.0, 0});
        double worst = 0.0;
        for (int i = 0; i <= 400; ++i) {
            const double t = -0.04 + 0.08 * i / 400.0;
            const DVec3 point = Normalize({std::sin(t), std::cos(t), 0.0}) * 50000.0;
            const Frame next = SurfaceFrame(world, point, &frame);
            frame.MoveTo(next.origin, next.rotation);
            worst = std::fmax(worst, Distance(frame.ToWorldDirection({0, 1, 0}), world.UpAt(point)));
        }
        expect(worst < 1e-9, "a frame crosses a pole without a singularity");
    }

    // Opposite vectors and identity are handled.
    expect(Distance(DQuat::FromTo({0, 1, 0}, {0, -1, 0}).Rotate({0, 1, 0}), {0, -1, 0}) < 1e-12, "a half turn is found");
    expect(Distance(DQuat::FromTo({0, 1, 0}, {0, 1, 0}).Rotate({1, 2, 3}), {1, 2, 3}) < 1e-12, "the identity rotation is found");

    if (failures == 0) std::printf("Large-world frames: absolute doubles, local floats, rebase, surface frames and circumnavigation verified.\n");
    return failures == 0 ? 0 : 1;
}
