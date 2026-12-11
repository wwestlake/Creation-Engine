#include "Render/Scene/Environment.h"
#include "Environment/EnvironmentVolumes.h"

#include <cmath>
#include <vector>
#include <cstdio>
#include <cstdlib>

using ce::Environment;
using ce::EvaluateEnvironment;

static void Expect(bool condition, const char* message)
{
    if (!condition) { std::fprintf(stderr, "EnvironmentSmoke failure: %s\n", message); std::exit(1); }
}

static float Luma(const float (&c)[3]) { return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2]; }

int main()
{
    Environment e;
    e.enabled = true;
    e.timeOfDay = 12.0f;
    const auto noon = EvaluateEnvironment(e);
    e.timeOfDay = 0.0f;
    const auto midnight = EvaluateEnvironment(e);
    e.timeOfDay = 6.0f;
    const auto sunrise = EvaluateEnvironment(e);
    e.timeOfDay = 18.0f;
    const auto sunset = EvaluateEnvironment(e);

    Expect(noon.sunElevation > 0.99f && noon.sunDirection[1] < -0.9f, "at noon the sun is overhead and its light travels down");
    Expect(midnight.sunElevation < -0.99f && midnight.sunIntensity == 0.0f, "at midnight the sun is below the horizon and gives no light");
    Expect(Luma(noon.zenith) > 10.0f * Luma(midnight.zenith), "the day sky is far brighter than the night sky");
    Expect(std::abs(sunrise.sunElevation) < 0.01f && std::abs(sunset.sunElevation) < 0.01f, "sunrise and sunset are on the horizon");
    Expect(sunset.sunColor[2] < noon.sunColor[2] - 0.3f && sunset.horizon[0] > sunset.horizon[2], "the low sun is warm and the horizon glows");
    Expect(sunrise.sunDirection[0] < 0.0f && sunset.sunDirection[0] > 0.0f, "the sun rises in the east and sets in the west");

    // The day is continuous: no frame-to-frame jump in the light.
    float previous = EvaluateEnvironment({true, 0.0f, 0.0f, 0.0f}).sunIntensity;
    for (int step = 1; step <= 2400; ++step) {
        const auto look = EvaluateEnvironment({true, static_cast<float>(step) * 0.01f, 0.0f, 0.0f});
        Expect(std::abs(look.sunIntensity - previous) < 0.05f, "sun intensity changes smoothly through the day");
        previous = look.sunIntensity;
    }
    // A time outside 0..24 wraps; a covered sky dims the sun.
    Expect(std::abs(EvaluateEnvironment({true, 36.0f, 0.0f, 0.0f}).sunElevation - EvaluateEnvironment({true, 12.0f, 0.0f, 0.0f}).sunElevation) < 1e-4f
           && std::abs(EvaluateEnvironment({true, -12.0f, 0.0f, 0.0f}).sunElevation - EvaluateEnvironment({true, 12.0f, 0.0f, 0.0f}).sunElevation) < 1e-4f, "time wraps");
    Expect(EvaluateEnvironment({true, 12.0f, 0.0f, 1.0f}).sunIntensity < 0.3f * noon.sunIntensity, "overcast dims the sun");
    // Environmental volumes: edges fade over blend, priority wins, weather a volume leaves unset comes from beneath, the
    // transition eases, enter/exit are reported, presets are data, and FRust keys reach the fields.
    {
        namespace env = ce::environment;
        env::Volume world;
        world.id = world.name = "world";
        world.global = true;
        world.priority = -10;
        world.medium.clouds = 0.5f;
        env::Volume fog;
        fog.id = fog.name = "fog";
        fog.minimum = { -5, 0, -5 };
        fog.maximum = { 5, 4, 5 };
        fog.blendDistance = 2.0f;
        fog.transition = 1.0f;
        fog.medium.extinction = { 0.4f, 0.4f, 0.4f };
        const std::vector<env::Volume> volumes{ world, fog };
        Expect(env::Weight(fog, { 0, 2, 0 }) > 0.99f && env::Weight(fog, { 4, 2, 0 }) > 0.1f && env::Weight(fog, { 4, 2, 0 }) < 0.9f
                   && env::Weight(fog, { 6, 2, 0 }) == 0.0f, "volume weight fades over the blend distance");
        const auto deep = env::Evaluate(volumes, { 0, 2, 0 });
        Expect(deep.volumes.size() == 2 && std::abs(deep.medium.extinction[0] - 0.4f) < 1e-4f, "inside both: the fog's medium");
        Expect(std::abs(deep.medium.clouds - 0.5f) < 1e-4f, "fog leaves the world's clouds alone");
        const auto edge = env::Evaluate(volumes, { 4.5f, 1, 0 });
        Expect(edge.medium.extinction[0] > 0.0f && edge.medium.extinction[0] < 0.4f, "edge blends toward the fog");
        env::Transition transition;
        transition.Update(env::Evaluate(volumes, { 20, 1, 0 }), 0.016f);
        Expect(transition.Entered().size() == 1 && transition.Current().extinction[0] == 0.0f, "starts outside the fog");
        transition.Update(deep, 0.1f);
        Expect(transition.Entered().size() == 1 && transition.Entered()[0] == "fog", "entering the fog is reported");
        Expect(transition.Current().extinction[0] > 0.0f && transition.Current().extinction[0] < 0.4f, "the look eases in");
        for (int i = 0; i < 100; ++i) transition.Update(deep, 0.05f);
        Expect(std::abs(transition.Current().extinction[0] - 0.4f) < 1e-3f, "and arrives");
        transition.Update(env::Evaluate(volumes, { 20, 1, 0 }), 0.05f);
        Expect(transition.Left().size() == 1 && transition.Exits() == 1, "leaving is reported");
        env::Medium clear, muddy, none;
        env::Colour surface{};
        Expect(env::WaterPreset("clear", clear, surface) && env::WaterPreset("muddy", muddy, surface) && !env::WaterPreset("lava", none, surface),
               "water presets");
        Expect(clear.extinction[0] > clear.extinction[2] && muddy.extinction[2] > clear.extinction[2], "clear carries blue, muddy does not");
        env::Volume runtime;
        Expect(env::SetField(runtime, "density", 0.3) && env::SetField(runtime, "scatterG", 0.7) && env::SetField(runtime, "maxZ", 9.0)
                   && !env::SetField(runtime, "bogus", 1.0),
               "FRust keys");
        Expect(runtime.medium.extinction[1] == 0.3f && runtime.medium.scatter[1] == 0.7f && runtime.maximum[2] == 9.0f, "keys reach fields");
    }
    std::printf("EnvironmentSmoke passed.\n");
    return 0;
}
