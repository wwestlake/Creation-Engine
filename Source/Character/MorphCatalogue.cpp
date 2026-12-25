#include "Character/MorphCatalogue.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace ce::character
{
namespace
{
constexpr std::uint64_t kBasis = 1469598103934665603ull;
constexpr std::uint64_t kPrime = 1099511628211ull;
void Mix(std::uint64_t& h, const void* data, std::size_t bytes)
{
    const auto* p = static_cast<const unsigned char*>(data);
    for (std::size_t i = 0; i < bytes; ++i) { h ^= p[i]; h *= kPrime; }
}
void MixString(std::uint64_t& h, const std::string& s) { Mix(h, s.data(), s.size()); const unsigned char z = 0; Mix(h, &z, 1); }
void MixFloat(std::uint64_t& h, float v) { Mix(h, &v, sizeof v); }
} // namespace

bool MorphCatalogue::AddTarget(MorphTarget target)
{
    if (target.id.empty() || targetByName_.count(target.id) || targets_.size() >= kMaximumTargets) return false;
    if (target.delta.size() != target.index.size() * 3) return false;
    for (const float v : target.delta)
        if (!std::isfinite(v)) return false;
    targetByName_[target.id] = targets_.size();
    targets_.push_back(std::move(target));
    return true;
}

bool MorphCatalogue::AddModifier(MorphModifier modifier)
{
    if (modifier.id.empty() || modifierByName_.count(modifier.id)) return false;
    if (!(std::isfinite(modifier.minimum) && std::isfinite(modifier.neutral) && std::isfinite(modifier.maximum))) return false;
    if (!(modifier.minimum <= modifier.neutral && modifier.neutral <= modifier.maximum)) return false;
    if (!modifier.positive.empty() && !targetByName_.count(modifier.positive)) return false;
    if (!modifier.negative.empty() && !targetByName_.count(modifier.negative)) return false;
    modifierByName_[modifier.id] = modifiers_.size();
    modifiers_.push_back(std::move(modifier));
    return true;
}

bool MorphCatalogue::AddLandmark(MorphLandmark landmark)
{
    if (landmark.joint.empty() || landmark.vertices.empty() || landmarks_.size() >= 1024) return false;
    landmarks_.push_back(std::move(landmark));
    return true;
}

const MorphModifier* MorphCatalogue::FindModifier(const std::string& id) const
{
    const auto found = modifierByName_.find(id);
    return found == modifierByName_.end() ? nullptr : &modifiers_[found->second];
}

std::uint64_t MorphCatalogue::Identity() const
{
    std::uint64_t h = kBasis;
    for (const auto& t : targets_) {
        MixString(h, t.id);
        Mix(h, t.index.data(), t.index.size() * sizeof(std::uint32_t));
        Mix(h, t.delta.data(), t.delta.size() * sizeof(float));
    }
    MixString(h, part_);
    for (const auto& l : landmarks_) {
        MixString(h, l.joint);
        Mix(h, l.vertices.data(), l.vertices.size() * sizeof(std::uint32_t));
    }
    for (const auto& m : modifiers_) {
        MixString(h, m.id); MixFloat(h, m.minimum); MixFloat(h, m.neutral); MixFloat(h, m.maximum);
        MixString(h, m.positive); MixString(h, m.negative);
    }
    return h;
}

int MorphCatalogue::Normalize(MorphProfile& profile) const
{
    int changed = 0;
    for (auto it = profile.values.begin(); it != profile.values.end();) {
        const auto* modifier = FindModifier(it->first);
        if (modifier == nullptr || !std::isfinite(it->second)) { it = profile.values.erase(it); ++changed; continue; }
        const float clamped = std::clamp(it->second, modifier->minimum, modifier->maximum);
        if (clamped != it->second) { it->second = clamped; ++changed; }
        ++it;
    }
    while (profile.values.size() > kMaximumProfileEntries) { profile.values.erase(std::prev(profile.values.end())); ++changed; }
    return changed;
}

std::uint64_t MorphCatalogue::ProfileKey(const MorphProfile& profile) const
{
    MorphProfile normalized = profile;
    Normalize(normalized);
    std::uint64_t h = Identity();
    for (const auto& [id, value] : normalized.values) {
        const auto* modifier = FindModifier(id);
        if (modifier != nullptr && value == modifier->neutral) continue; // a neutral value is the same body as no entry
        MixString(h, id);
        MixFloat(h, value);
    }
    return h;
}

std::size_t MorphCatalogue::Apply(const MorphProfile& profile, const float* rest, std::size_t vertexCount, std::vector<float>& out) const
{
    out.assign(rest, rest + vertexCount * 3);
    MorphProfile normalized = profile;
    Normalize(normalized);
    std::size_t skipped = 0;
    const auto blend = [&](const std::string& targetId, float weight) {
        if (targetId.empty() || weight <= 0.0f) return;
        const auto& target = targets_[targetByName_.at(targetId)];
        for (std::size_t i = 0; i < target.index.size(); ++i) {
            const std::size_t v = target.index[i];
            if (v >= vertexCount) { ++skipped; continue; }
            out[v * 3 + 0] += target.delta[i * 3 + 0] * weight;
            out[v * 3 + 1] += target.delta[i * 3 + 1] * weight;
            out[v * 3 + 2] += target.delta[i * 3 + 2] * weight;
        }
    };
    for (const auto& [id, value] : normalized.values) {
        const auto& modifier = modifiers_[modifierByName_.at(id)];
        if (value > modifier.neutral && modifier.maximum > modifier.neutral)
            blend(modifier.positive, (value - modifier.neutral) / (modifier.maximum - modifier.neutral));
        else if (value < modifier.neutral && modifier.neutral > modifier.minimum)
            blend(modifier.negative, (modifier.neutral - value) / (modifier.neutral - modifier.minimum));
    }
    return skipped;
}

bool MorphCatalogue::LandmarkPosition(const MorphLandmark& landmark, const float* vertices, std::size_t vertexCount, float out[3])
{
    double sum[3] = { 0, 0, 0 };
    std::size_t used = 0;
    for (const auto v : landmark.vertices) {
        if (v >= vertexCount) continue;
        for (int k = 0; k < 3; ++k) sum[k] += vertices[std::size_t(v) * 3 + k];
        ++used;
    }
    if (used == 0) return false;
    for (int k = 0; k < 3; ++k) out[k] = static_cast<float>(sum[k] / double(used));
    return true;
}

bool ParseProfileText(const std::string& text, MorphProfile& profile)
{
    if (text.size() > 8192) return false;
    MorphProfile parsed;
    std::size_t at = 0;
    while (at < text.size()) {
        auto end = text.find(',', at);
        if (end == std::string::npos) end = text.size();
        const auto entry = text.substr(at, end - at);
        at = end + 1;
        if (entry.empty()) continue;
        const auto eq = entry.find('=');
        if (eq == std::string::npos || eq == 0 || eq > 64) return false;
        const auto id = entry.substr(0, eq);
        for (const char c : id)
            if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '.' || c == '-')) return false;
        char* tail = nullptr;
        const auto value = std::strtof(entry.c_str() + eq + 1, &tail);
        if (tail == entry.c_str() + eq + 1 || *tail != '\0' || !std::isfinite(value)) return false;
        if (parsed.values.size() >= MorphCatalogue::kMaximumProfileEntries) return false;
        parsed.values[id] = value;
    }
    profile = std::move(parsed);
    return true;
}

std::string FormatProfileText(const MorphProfile& profile)
{
    std::string out;
    char buffer[48];
    for (const auto& [id, value] : profile.values) {
        std::snprintf(buffer, sizeof buffer, "=%.5g", static_cast<double>(value));
        if (!out.empty()) out += ',';
        out += id;
        out += buffer;
    }
    return out;
}

const std::vector<float>* MorphMeshCache::Find(std::uint64_t key)
{
    const auto found = entries_.find(key);
    if (found == entries_.end()) return nullptr;
    order_.splice(order_.begin(), order_, found->second.used);
    return &found->second.vertices;
}

void MorphMeshCache::Store(std::uint64_t key, std::vector<float> vertices)
{
    if (const auto found = entries_.find(key); found != entries_.end()) {
        found->second.vertices = std::move(vertices);
        order_.splice(order_.begin(), order_, found->second.used);
        return;
    }
    while (entries_.size() >= capacity_) {
        entries_.erase(order_.back());
        order_.pop_back();
    }
    order_.push_front(key);
    entries_[key] = Entry{ std::move(vertices), order_.begin() };
}
} // namespace ce::character
