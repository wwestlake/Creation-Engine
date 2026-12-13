#include "Environment/EnvironmentVolumes.h"

#include <algorithm>
#include <cmath>

namespace ce::environment
{
namespace
{
float Mix(float a, float b, float t) { return a + (b - a) * t; }
Colour Mix(const Colour& a, const Colour& b, float t) { return { Mix(a[0], b[0], t), Mix(a[1], b[1], t), Mix(a[2], b[2], t) }; }
} // namespace

Medium Lerp(const Medium& a, const Medium& b, float t)
{
    t = std::clamp(t, 0.0f, 1.0f);
    Medium m;
    m.extinction = Mix(a.extinction, b.extinction, t);
    m.scatter = Mix(a.scatter, b.scatter, t);
    m.anisotropy = Mix(a.anisotropy, b.anisotropy, t);
    m.heightFalloff = Mix(a.heightFalloff, b.heightFalloff, t);
    m.heightBase = Mix(a.heightBase, b.heightBase, t);
    m.noise = Mix(a.noise, b.noise, t);
    m.noiseScale = Mix(a.noiseScale, b.noiseScale, t);
    m.wind = Mix(a.wind, b.wind, t);
    m.ambient = Mix(a.ambient, b.ambient, t);
    m.shafts = Mix(a.shafts, b.shafts, t);
    m.caustics = Mix(a.caustics, b.caustics, t);
    m.precipitation = Mix(a.precipitation, b.precipitation, t);
    m.snow = Mix(a.snow, b.snow, t);
    m.clouds = Mix(a.clouds, b.clouds, t);
    // Filters mix in the log domain, so halfway between 20 kHz and 500 Hz sounds halfway.
    m.lowpassHz = std::exp(Mix(std::log(std::max(20.0f, a.lowpassHz)), std::log(std::max(20.0f, b.lowpassHz)), t));
    m.gain = Mix(a.gain, b.gain, t);
    m.reverbWet = Mix(a.reverbWet, b.reverbWet, t);
    m.reverbRoom = Mix(a.reverbRoom, b.reverbRoom, t);
    return m;
}

float Weight(const Volume& volume, const Colour& p)
{
    if (volume.global) return 1.0f;
    float inside = 1e30f;   // distance to the nearest face, from inside
    for (int i = 0; i < 3; ++i) {
        if (p[i] < volume.minimum[i] || p[i] > volume.maximum[i]) return 0.0f;
        inside = std::min({ inside, p[i] - volume.minimum[i], volume.maximum[i] - p[i] });
    }
    if (volume.blendDistance <= 0.0f) return 1.0f;
    const float t = std::clamp(inside / volume.blendDistance, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

Evaluation Evaluate(const std::vector<Volume>& volumes, const Colour& point, const Medium& outside)
{
    Evaluation result;
    result.medium = outside;
    // Outside every volume there is no weather.
    result.medium.precipitation = std::max(0.0f, result.medium.precipitation);
    result.medium.snow = std::max(0.0f, result.medium.snow);
    result.medium.clouds = std::max(0.0f, result.medium.clouds);
    std::vector<std::pair<const Volume*, float>> active;
    for (const auto& v : volumes) {
        // A point exactly on a hard boundary counts as inside, so entering is reported even with no blend.
        const float w = Weight(v, point);
        bool contains = v.global;
        if (!contains) {
            contains = true;
            for (int i = 0; i < 3; ++i) contains = contains && point[i] >= v.minimum[i] && point[i] <= v.maximum[i];
        }
        if (!contains) continue;
        active.emplace_back(&v, w);
        result.volumes.push_back(v.id);
        result.names.push_back(v.name);
        result.inside = true;
        result.underwater = result.underwater || v.water;
    }
    if (!active.empty()) result.transition = active.back().first->transition;   // the highest priority
    std::stable_sort(active.begin(), active.end(), [](const auto& a, const auto& b) { return a.first->priority < b.first->priority; });
    // Equal priorities blend among themselves by weight, then over what lies below.
    for (std::size_t i = 0; i < active.size();) {
        std::size_t j = i;
        float total = 0.0f;
        while (j < active.size() && active[j].first->priority == active[i].first->priority) total += active[j++].second;
        if (total > 0.0f) {
            Medium group = active[i].first->medium;
            float accumulated = active[i].second;
            for (std::size_t k = i + 1; k < j; ++k) {
                accumulated += active[k].second;
                group = Lerp(group, active[k].first->medium, active[k].second / accumulated);
            }
            // Weather a volume leaves unset (below 0) is what lies beneath it.
            const auto inherit = [](float& value, float below) { if (value < 0.0f) value = below; };
            inherit(group.precipitation, result.medium.precipitation);
            inherit(group.snow, result.medium.snow);
            inherit(group.clouds, result.medium.clouds);
            result.medium = Lerp(result.medium, group, std::min(1.0f, total));
        }
        i = j;
    }
    return result;
}

void Transition::Update(const Evaluation& target, float deltaSeconds)
{
    if (target.transition >= 0.0f) transition_ = target.transition;
    const float transitionSeconds = transition_;
    if (!started_ || transitionSeconds <= 0.0f) current_ = target.medium;
    else current_ = Lerp(current_, target.medium, 1.0f - std::exp(-std::max(0.0f, deltaSeconds) * 4.0f / transitionSeconds));
    started_ = true;
    entered_.clear();
    left_.clear();
    for (const auto& id : target.volumes)
        if (std::find(inside_.begin(), inside_.end(), id) == inside_.end()) { entered_.push_back(id); ++enters_; }
    for (const auto& id : inside_)
        if (std::find(target.volumes.begin(), target.volumes.end(), id) == target.volumes.end()) { left_.push_back(id); ++exits_; }
    inside_ = target.volumes;
}

bool SetField(Volume& v, const std::string& key, double value)
{
    const float f = static_cast<float>(value);
    auto& m = v.medium;
    static const std::map<std::string, int> axes{ { "X", 0 }, { "Y", 1 }, { "Z", 2 } };
    static const std::map<std::string, int> channels{ { "R", 0 }, { "G", 1 }, { "B", 2 } };
    const auto suffix = [&key](const std::string& prefix, const std::map<std::string, int>& table) {
        if (key.size() != prefix.size() + 1 || key.compare(0, prefix.size(), prefix) != 0) return -1;
        const auto found = table.find(key.substr(prefix.size()));
        return found != table.end() ? found->second : -1;
    };
    if (key == "global") { v.global = value != 0.0; return true; }
    if (key == "priority") { v.priority = static_cast<int>(value); return true; }
    if (key == "blend") { v.blendDistance = std::max(0.0f, f); return true; }
    if (const int i = suffix("min", axes); i >= 0) { v.minimum[static_cast<std::size_t>(i)] = f; return true; }
    if (const int i = suffix("max", axes); i >= 0) { v.maximum[static_cast<std::size_t>(i)] = f; return true; }
    if (const int i = suffix("extinction", channels); i >= 0) { m.extinction[static_cast<std::size_t>(i)] = std::max(0.0f, f); return true; }
    if (const int i = suffix("scatter", channels); i >= 0) { m.scatter[static_cast<std::size_t>(i)] = std::max(0.0f, f); return true; }
    if (const int i = suffix("wind", axes); i >= 0) { m.wind[static_cast<std::size_t>(i)] = f; return true; }
    if (key == "density") { m.extinction = { std::max(0.0f, f), std::max(0.0f, f), std::max(0.0f, f) }; return true; }
    if (key == "anisotropy") { m.anisotropy = std::clamp(f, -0.95f, 0.95f); return true; }
    if (key == "heightFalloff") { m.heightFalloff = std::max(0.0f, f); return true; }
    if (key == "heightBase") { m.heightBase = f; return true; }
    if (key == "noise") { m.noise = std::clamp(f, 0.0f, 1.0f); return true; }
    if (key == "noiseScale") { m.noiseScale = std::max(0.1f, f); return true; }
    if (key == "ambient") { m.ambient = std::max(0.0f, f); return true; }
    if (key == "shafts") { m.shafts = std::clamp(f, 0.0f, 1.0f); return true; }
    if (key == "caustics") { m.caustics = std::clamp(f, 0.0f, 1.0f); return true; }
    if (key == "precipitation") { m.precipitation = std::clamp(f, 0.0f, 1.0f); return true; }
    if (key == "snow") { m.snow = std::clamp(f, 0.0f, 1.0f); return true; }
    if (key == "clouds") { m.clouds = std::clamp(f, 0.0f, 1.0f); return true; }
    if (key == "lowpass") { m.lowpassHz = std::clamp(f, 20.0f, 20000.0f); return true; }
    if (key == "gain") { m.gain = std::clamp(f, 0.0f, 4.0f); return true; }
    if (key == "reverbWet") { m.reverbWet = std::clamp(f, 0.0f, 1.0f); return true; }
    if (key == "reverbRoom") { m.reverbRoom = std::clamp(f, 0.0f, 1.0f); return true; }
    return false;
}

bool WaterPreset(const std::string& name, Medium& m, Colour& surface)
{
    m = Medium{};
    m.anisotropy = 0.6f;
    m.lowpassHz = 900.0f;
    m.gain = 0.7f;
    m.reverbWet = 0.45f;
    m.reverbRoom = 0.8f;
    if (name == "clear") {
        m.extinction = { 0.45f, 0.09f, 0.06f };   // red goes first, blue-green carries
        m.scatter = { 0.05f, 0.35f, 0.45f };
        m.shafts = 0.8f;
        m.caustics = 0.8f;
        surface = { 0.05f, 0.3f, 0.35f };
        return true;
    }
    if (name == "muddy") {
        m.extinction = { 0.9f, 0.8f, 1.1f };       // short visibility, brown
        m.scatter = { 0.32f, 0.26f, 0.12f };
        m.shafts = 0.15f;
        m.caustics = 0.1f;
        surface = { 0.25f, 0.2f, 0.1f };
        return true;
    }
    if (name == "deepOcean") {
        m.extinction = { 0.7f, 0.28f, 0.14f };
        m.scatter = { 0.0f, 0.04f, 0.14f };       // dark blue, little light from below
        m.shafts = 0.5f;
        m.caustics = 0.3f;
        surface = { 0.01f, 0.08f, 0.2f };
        return true;
    }
    return false;
}
} // namespace ce::environment
