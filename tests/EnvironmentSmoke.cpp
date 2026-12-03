#include "Render/Scene/Environment.h"

#include <cmath>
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
    std::printf("EnvironmentSmoke passed.\n");
    return 0;
}
