#include "Audio/AcousticGeometry.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>

namespace ce::audio
{
namespace
{
using Vec = std::array<float, 3>;

Vec ToLocal(const AcousticBox& box, const Vec& p)
{
    const auto& m = box.toLocal;
    return { m[0] * p[0] + m[1] * p[1] + m[2] * p[2] + m[3],
             m[4] * p[0] + m[5] * p[1] + m[6] * p[2] + m[7],
             m[8] * p[0] + m[9] * p[1] + m[10] * p[2] + m[11] };
}

bool Inside(const AcousticBox& box, const Vec& local)
{
    for (int i = 0; i < 3; ++i)
        if (local[i] < box.minimum[i] || local[i] > box.maximum[i]) return false;
    return true;
}

// Whether the segment a..b (box space) crosses the box: the slab test, t in [0, 1].
bool Crosses(const AcousticBox& box, const Vec& a, const Vec& b)
{
    float enter = 0.0f, leave = 1.0f;
    for (int i = 0; i < 3; ++i) {
        const float d = b[i] - a[i];
        if (std::abs(d) < 1e-9f) {
            if (a[i] < box.minimum[i] || a[i] > box.maximum[i]) return false;
            continue;
        }
        float t0 = (box.minimum[i] - a[i]) / d, t1 = (box.maximum[i] - a[i]) / d;
        if (t0 > t1) std::swap(t0, t1);
        enter = std::max(enter, t0);
        leave = std::min(leave, t1);
        if (enter > leave) return false;
    }
    return true;
}
} // namespace

bool AcousticGeometry::Add(const float* w, const std::array<float, 3>& minimum, const std::array<float, 3>& maximum, float transmission)
{
    // Column-major: column j is w[4j..4j+3]. The 3x3 part (rotation and scale) and the translation.
    const float a = w[0], b = w[4], c = w[8], d = w[1], e = w[5], f = w[9], g = w[2], h = w[6], k = w[10];
    const float det = a * (e * k - f * h) - b * (d * k - f * g) + c * (d * h - e * g);
    if (!std::isfinite(det) || std::abs(det) < 1e-12f) return false;
    // World size of the box along each of its own axes.
    float largest = 0.0f;
    for (int axis = 0; axis < 3; ++axis) {
        const float length = std::sqrt(w[axis * 4] * w[axis * 4] + w[axis * 4 + 1] * w[axis * 4 + 1] + w[axis * 4 + 2] * w[axis * 4 + 2]);
        largest = std::max(largest, length * (maximum[axis] - minimum[axis]));
    }
    if (!(largest >= minimumBlockerSize)) return false;
    const float inv = 1.0f / det;
    const std::array<float, 9> r{ (e * k - f * h) * inv, (c * h - b * k) * inv, (b * f - c * e) * inv,
                                  (f * g - d * k) * inv, (a * k - c * g) * inv, (c * d - a * f) * inv,
                                  (d * h - e * g) * inv, (b * g - a * h) * inv, (a * e - b * d) * inv };
    const float tx = w[12], ty = w[13], tz = w[14];
    AcousticBox box;
    for (int row = 0; row < 3; ++row) {
        box.toLocal[row * 4 + 0] = r[row * 3 + 0];
        box.toLocal[row * 4 + 1] = r[row * 3 + 1];
        box.toLocal[row * 4 + 2] = r[row * 3 + 2];
        box.toLocal[row * 4 + 3] = -(r[row * 3 + 0] * tx + r[row * 3 + 1] * ty + r[row * 3 + 2] * tz);
    }
    box.minimum = minimum;
    box.maximum = maximum;
    box.transmission = std::clamp(transmission, 0.0f, 1.0f);
    boxes_.push_back(box);
    return true;
}

Obstruction AcousticGeometry::Between(const std::array<float, 3>& emitter, const std::array<float, 3>& listener) const
{
    Obstruction result;
    for (const auto& box : boxes_) {
        const auto a = ToLocal(box, emitter), b = ToLocal(box, listener);
        if (Inside(box, a) || Inside(box, b) || !Crosses(box, a, b)) continue;
        ++result.blockers;
        result.transmission *= box.transmission;
    }
    result.transmission = std::max(result.transmission, minimumTransmission);
    if (result.blockers > 0) {
        // Quieter by the share let through (never below a tenth), and duller: 20 kHz open, ~700 Hz at 0.1, 500 Hz at the floor.
        result.gain = std::max(0.1f, result.transmission);
        result.lowpassHz = 500.0f + 19500.0f * result.transmission * result.transmission;
    }
    return result;
}

float AcousticTransmission(const std::string& material)
{
    static const std::map<std::string, float> table{
        { "default", 0.3f }, { "stone", 0.08f }, { "concrete", 0.06f }, { "brick", 0.08f }, { "metal", 0.15f },
        { "wood", 0.35f }, { "glass", 0.5f }, { "cloth", 0.7f }, { "fabric", 0.7f }, { "flesh", 0.6f },
        { "foliage", 0.85f }, { "water", 0.4f }, { "earth", 0.1f }, { "dirt", 0.1f }, { "ice", 0.3f }, { "rubber", 0.4f } };
    std::string key;
    for (const auto ch : material) key += static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    const auto found = table.find(key);
    return found != table.end() ? found->second : table.at("default");
}
} // namespace ce::audio
