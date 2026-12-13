#include "Water/Water.h"


#include <algorithm>
#include <cctype>
#include <cmath>

namespace ce::water
{
float LakeLevel(float bottom, float top, float halfX, float halfZ, float volume)
{
    const float area = 4.0f * std::max(halfX, 0.0f) * std::max(halfZ, 0.0f);
    if (!(area > 0.0f)) return bottom;
    return std::clamp(bottom + std::max(volume, 0.0f) / area, bottom, std::max(bottom, top));
}

Sample WaterSampler::At(float x, float y, float z) const
{
    Sample best;
    for (std::size_t i = 0; i < bodies_.size(); ++i) {
        const auto& b = bodies_[i];
        const bool over = b.ocean || (std::abs(x - b.centreX) <= b.halfX && std::abs(z - b.centreZ) <= b.halfZ);
        if (!over || y < b.bottom) continue;
        const float depth = b.level - y;
        const bool inside = depth >= 0.0f && (b.ocean || b.level > b.bottom);
        // In water beats above water; among equals the deeper point (the more specific body) wins.
        if (best.body < 0 || (inside && !best.inWater) || (inside == best.inWater && depth > best.depth)) {
            best.inWater = inside;
            best.surface = b.level;
            best.depth = depth;
            best.body = static_cast<int>(i);
        }
    }
    return best;
}

double Ledger::Volume(const std::string& body) const
{
    const auto found = volumes_.find(body);
    return found != volumes_.end() ? found->second : 0.0;
}

bool Ledger::Apply(const Exchange& exchange)
{
    if (!(exchange.volume > 0.0) || exchange.source == exchange.sink) return false;
    if (!exchange.source.empty() && Volume(exchange.source) < exchange.volume) return false;
    if (!exchange.source.empty()) volumes_[exchange.source] -= exchange.volume;
    else external_ += exchange.volume;
    if (!exchange.sink.empty()) volumes_[exchange.sink] += exchange.volume;
    else external_ -= exchange.volume;
    return true;
}

double Ledger::Total() const
{
    double total = 0.0;
    for (const auto& [body, volume] : volumes_) total += volume;
    return total;
}

float MaterialBuoyancy(const std::string& material)
{
    static const std::map<std::string, float> table{
        { "default", 0.8f }, { "wood", 1.7f }, { "foliage", 1.8f }, { "cloth", 1.2f }, { "fabric", 1.2f }, { "rubber", 1.3f },
        { "ice", 1.1f }, { "flesh", 1.0f }, { "glass", 0.4f }, { "stone", 0.4f }, { "brick", 0.45f }, { "concrete", 0.45f },
        { "earth", 0.5f }, { "dirt", 0.5f }, { "metal", 0.25f } };
    std::string key;
    for (const auto ch : material) key += static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    const auto found = table.find(key);
    return found != table.end() ? found->second : table.at("default");
}
} // namespace ce::water
