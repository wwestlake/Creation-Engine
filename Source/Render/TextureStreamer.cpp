#include "Render/TextureStreamer.h"

#include "Material/GpuTexture.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>

namespace ce::render
{
namespace
{
double Now()
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

double EnvNumber(const char* name, double fallback)
{
    if (const char* text = std::getenv(name); text != nullptr && *text != 0) {
        char* end = nullptr;
        const double value = std::strtod(text, &end);
        if (end != text && value >= 0) return value;
    }
    return fallback;
}
} // namespace

TextureStreamer::TextureStreamer()
{
    // Settings can be changed for a run without a rebuild (measurements, budget tests).
    settings_.budgetBytes = static_cast<std::size_t>(EnvNumber("DJEHUTI_TEXTURE_BUDGET_MB", 512.0) * 1024.0 * 1024.0);
    settings_.keepSeconds = EnvNumber("DJEHUTI_TEXTURE_KEEP_SECONDS", settings_.keepSeconds);
    settings_.tailSize = std::max(1, static_cast<int>(EnvNumber("DJEHUTI_TEXTURE_TAIL", settings_.tailSize)));
}

TextureStreamer::~TextureStreamer()
{
    for (auto& [key, entry] : entries_)
        if (entry.load.valid()) entry.load.wait();
}

TextureStreamer::Settings TextureStreamer::CurrentSettings() const { return settings_; }

std::size_t TextureStreamer::BytesFrom(const Entry& entry, int level) const
{
    std::size_t total = 0;
    for (int i = std::max(0, level); i < entry.levels; ++i) total += entry.levelBytes[static_cast<std::size_t>(i)];
    return total;
}

std::shared_ptr<gl::Texture2D> TextureStreamer::Create(const std::string& name, const juce::MemoryBlock& payload,
                                                       std::function<bool(juce::MemoryBlock&)> read)
{
    const auto header = material::ParseGpuTexture(payload.getData(), payload.getSize());
    if (!header) return nullptr;
    const std::lock_guard<std::mutex> lock(mutex_);
    if (auto existing = entries_.find(name); existing != entries_.end())
        if (auto texture = existing->second.texture.lock()) return texture;
    Entry entry;
    entry.name = name;
    entry.read = std::move(read);
    entry.format = static_cast<std::uint32_t>(header->format);
    entry.width = header->width;
    entry.height = header->height;
    entry.levels = static_cast<int>(header->levels.size());
    for (const auto& level : header->levels) entry.levelBytes.push_back(level.size);
    entry.tail = entry.levels - 1;
    for (int level = 0; level < entry.levels; ++level) {
        const auto& l = header->levels[static_cast<std::size_t>(level)];
        if (std::max(l.width, l.height) <= settings_.tailSize) { entry.tail = level; break; }
    }
    entry.tailLevels = gl::SliceCompressed(payload.getData(), payload.getSize(), entry.tail);
    if (entry.tailLevels == nullptr) return nullptr;
    auto texture = std::make_shared<gl::Texture2D>();
    texture->UploadCompressed(*entry.tailLevels);
    entry.texture = texture;
    entry.want = entry.target = entry.requested = entry.tail;
    entries_[name] = std::move(entry);
    return texture;
}

void TextureStreamer::Update()
{
    const double now = Now();
    const std::lock_guard<std::mutex> lock(mutex_);
    for (auto it = entries_.begin(); it != entries_.end();) {
        if (it->second.texture.expired() && !it->second.load.valid()) it = entries_.erase(it);
        else ++it;
    }

    // 1. What each texture needs: the finest level any frame asked for in the last keepSeconds.
    for (auto& [key, entry] : entries_) {
        const auto texture = entry.texture.lock();
        if (!texture) continue;
        const float pixels = texture->TakeRequestedScreenSize();
        if (pixels > 0.0f) {
            entry.lastPixels = pixels;
            entry.lastNeeded = now;
            const float across = static_cast<float>(std::max(entry.width, entry.height));
            const int level = std::clamp(static_cast<int>(std::floor(std::log2(std::max(1.0f, across / pixels)))), 0, entry.tail);
            if (level <= entry.want || now >= entry.wantUntil) {
                entry.want = level;
                entry.wantUntil = now + settings_.keepSeconds;
            }
        } else if (now >= entry.wantUntil) {
            entry.want = entry.tail;
        }
        entry.target = entry.want;
    }

    // 2. The budget: while the targets together pass it, hold the least recently needed texture one level coarser.
    std::size_t total = 0;
    for (const auto& [key, entry] : entries_) total += BytesFrom(entry, entry.target);
    while (total > settings_.budgetBytes) {
        Entry* victim = nullptr;
        for (auto& [key, entry] : entries_)
            if (entry.target < entry.tail && (victim == nullptr || entry.lastNeeded < victim->lastNeeded
                                              || (entry.lastNeeded == victim->lastNeeded && BytesFrom(entry, entry.target) > BytesFrom(*victim, victim->target))))
                victim = &entry;
        if (victim == nullptr) break;
        total -= BytesFrom(*victim, victim->target) - BytesFrom(*victim, victim->target + 1);
        ++victim->target;
        ++budgetHolds_;
    }

    // 3. Move toward the targets: finished reads are handed to the texture, new ones start, unneeded detail is dropped.
    int inFlight = 0;
    for (auto& [key, entry] : entries_) {
        const auto texture = entry.texture.lock();
        if (entry.load.valid()) {
            if (entry.load.wait_for(std::chrono::seconds(0)) != std::future_status::ready) { ++inFlight; continue; }
            auto levels = entry.load.get();
            const int level = entry.loadLevel;
            entry.loadLevel = -1;
            if (levels && texture) {
                bytesRead_ += levels->Bytes();
                texture->SetCompressedDeferred(std::move(levels));
                entry.requested = level;
                ++entry.loads;
                ++loads_;
            } else {
                ++entry.failures;
            }
        }
        if (!texture || entry.target == entry.requested) continue;
        if (entry.target == entry.tail) {
            texture->SetCompressedDeferred(entry.tailLevels);   // kept in memory: no read
            entry.requested = entry.tail;
            ++entry.evictions;
            ++evictions_;
            continue;
        }
        if (inFlight >= settings_.maximumLoads || !entry.read) continue;
        if (entry.target > entry.requested) { ++entry.evictions; ++evictions_; }
        const int level = entry.target;
        entry.loadLevel = level;
        ++inFlight;
        entry.load = std::async(std::launch::async, [read = entry.read, level]() -> std::shared_ptr<gl::CompressedLevels> {
            juce::MemoryBlock bytes;
            if (!read(bytes)) return nullptr;
            return gl::SliceCompressed(bytes.getData(), bytes.getSize(), level);
        });
    }
}

juce::var TextureStreamer::Describe() const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    juce::Array<juce::var> rows;
    std::size_t resident = 0, full = 0;
    for (const auto& [key, entry] : entries_) {
        const auto texture = entry.texture.lock();
        if (!texture) continue;
        auto* row = new juce::DynamicObject();
        row->setProperty("name", juce::String(entry.name));
        row->setProperty("format", material::FormatName(static_cast<material::GpuTextureFormat>(entry.format)));
        row->setProperty("native", texture->CompressedFormat() != 0);
        row->setProperty("width", entry.width);
        row->setProperty("height", entry.height);
        row->setProperty("levels", entry.levels);
        row->setProperty("tailLevel", entry.tail);
        row->setProperty("residentLevel", texture->ResidentLevel());
        row->setProperty("residentSize", std::max(1, std::max(entry.width, entry.height) >> texture->ResidentLevel()));
        row->setProperty("wantLevel", entry.want);
        row->setProperty("targetLevel", entry.target);
        row->setProperty("loading", entry.load.valid());
        row->setProperty("uploadPending", texture->UploadPending());
        row->setProperty("screenPixels", entry.lastPixels);
        row->setProperty("gpuBytes", static_cast<juce::int64>(texture->GpuBytes()));
        row->setProperty("fullBytes", static_cast<juce::int64>(BytesFrom(entry, 0)));
        row->setProperty("loads", entry.loads);
        row->setProperty("evictions", entry.evictions);
        row->setProperty("failures", entry.failures);
        rows.add(juce::var(row));
        resident += texture->GpuBytes();
        full += BytesFrom(entry, 0);
    }
    auto* object = new juce::DynamicObject();
    object->setProperty("textures", rows);
    object->setProperty("residentBytes", static_cast<juce::int64>(resident));
    object->setProperty("fullBytes", static_cast<juce::int64>(full));
    object->setProperty("budgetBytes", static_cast<juce::int64>(settings_.budgetBytes));
    object->setProperty("tailSize", settings_.tailSize);
    object->setProperty("keepSeconds", settings_.keepSeconds);
    object->setProperty("loads", static_cast<juce::int64>(loads_));
    object->setProperty("evictions", static_cast<juce::int64>(evictions_));
    object->setProperty("budgetHolds", static_cast<juce::int64>(budgetHolds_));
    object->setProperty("bytesRead", static_cast<juce::int64>(bytesRead_));
    return juce::var(object);
}
} // namespace ce::render
