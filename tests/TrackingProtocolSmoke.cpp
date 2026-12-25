// Replicated VR tracking (docs/PLAYER_BODY.md §5): poses, velocities and finger curl survive the wire format, curl is
// bounded and quantized, and a malformed curl is refused.
#include "Gameplay/VrProtocol.h"

#include <cmath>
#include <cstdio>

using namespace ce;

namespace
{
int failures = 0;
void Check(bool ok, const char* what, double value = 0.0)
{
    std::printf("%s %s (%.5f)\n", ok ? "PASS" : "FAIL", what, value);
    if (!ok) ++failures;
}
}

int main()
{
    engine::vr::Tracking tracking;
    tracking.headValid = true;
    tracking.head.position = { 1.0f, 1.6f, 2.0f };
    tracking.grip[0] = engine::vr::Pose{ { 0.8f, 1.2f, 1.7f }, { 0, 0, 0, 1 } };
    tracking.curl = {{ { 0.25f, 0.5f }, { 1.0f, 0.0f } }};
    engine::vr::Tracking decoded;
    Check(gameplay::DecodeTracking(gameplay::EncodeTracking(tracking), decoded), "tracking with curl round-trips");
    Check(std::abs(decoded.curl[0][0] - 0.25f) < 0.006f && std::abs(decoded.curl[0][1] - 0.5f) < 0.006f
              && std::abs(decoded.curl[1][0] - 1.0f) < 0.006f && decoded.curl[1][1] == 0.0f,
          "finger curl carried for both hands", decoded.curl[0][0]);
    Check(decoded.grip[0] && std::abs(decoded.grip[0]->position.x - 0.8f) < 1e-3f, "pose still carried", 0.0);

    tracking.curl = {{ { 7.0f, -3.0f }, { 0.0f, 0.0f } }};
    Check(gameplay::DecodeTracking(gameplay::EncodeTracking(tracking), decoded) && decoded.curl[0][0] == 1.0f && decoded.curl[0][1] == 0.0f,
          "out-of-range curl is clamped before it is sent", decoded.curl[0][0]);

    auto message = gameplay::EncodeTracking(tracking);
    if (auto* object = message.getDynamicObject()) object->setProperty("leftCurl", juce::var(9.0));
    Check(!gameplay::DecodeTracking(message, decoded), "malformed curl is refused");
    if (auto* object = message.getDynamicObject()) {
        object->removeProperty("leftCurl");
    }
    Check(!gameplay::DecodeTracking(message, decoded), "missing curl field is refused");

    std::printf("%s: %d failure(s)\n", failures == 0 ? "OK" : "FAILED", failures);
    return failures == 0 ? 0 : 1;
}
