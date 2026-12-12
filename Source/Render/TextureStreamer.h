#pragma once

#include "Render/GL/Texture2D.h"

#include <JuceHeader.h>

#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <string>

namespace ce::render
{
// Streams compressed textures by need (docs/ASSET_PIPELINE.md, "Streaming").
//
// A compressed texture starts with only its small levels in video memory (the "tail": every level at most tailSize pixels
// across). Each frame the renderer notes on every texture how many pixels the largest object drawn with it covered
// (Texture2D::RequestScreenSize). The streamer turns that into the level the texture needs, holds that level for keepSeconds
// after the last frame that asked for it, and moves textures toward what they need: finer levels are read again from the
// project or package on a worker thread (never on the render thread) and uploaded at the next bind; a texture nobody needs
// falls back to its tail, which is kept in memory so that costs no read. When the textures together would pass the video
// memory budget, the least recently needed ones are held coarser.
//
// One streamer per viewport (per GL context). Create, Update and Describe run on its GL thread.
class TextureStreamer final {
public:
    struct Settings {
        int tailSize = 64;
        double keepSeconds = 3.0;
        std::size_t budgetBytes = 512u * 1024u * 1024u;
        int maximumLoads = 2;   // reads in flight at once
    };
    TextureStreamer();
    ~TextureStreamer();

    // A streamed texture for a compressed payload already read once: only its tail is uploaded (GL thread). `read` reads the
    // payload again for finer levels; it is called on a worker thread. Null when the payload is not a compressed texture.
    std::shared_ptr<gl::Texture2D> Create(const std::string& name, const juce::MemoryBlock& payload,
                                          std::function<bool(juce::MemoryBlock&)> read);
    // Once a frame on the GL thread, after drawing.
    void Update();
    [[nodiscard]] juce::var Describe() const;
    [[nodiscard]] Settings CurrentSettings() const;

private:
    struct Entry {
        std::string name;
        std::weak_ptr<gl::Texture2D> texture;
        std::function<bool(juce::MemoryBlock&)> read;
        std::uint32_t format = 0;
        int width = 0, height = 0, levels = 0, tail = 0;
        std::vector<std::size_t> levelBytes;          // every level's size
        std::shared_ptr<const gl::CompressedLevels> tailLevels;
        int want = 0, target = 0, requested = -1;     // requested: the level the last upload or load asked for
        double wantUntil = 0, lastNeeded = 0;
        float lastPixels = 0;
        std::future<std::shared_ptr<gl::CompressedLevels>> load;
        int loadLevel = -1;
        int loads = 0, evictions = 0, failures = 0;
    };
    [[nodiscard]] std::size_t BytesFrom(const Entry& entry, int level) const;

    Settings settings_;
    mutable std::mutex mutex_;
    std::map<std::string, Entry> entries_;
    std::uint64_t bytesRead_ = 0, loads_ = 0, evictions_ = 0, budgetHolds_ = 0;
};
} // namespace ce::render
