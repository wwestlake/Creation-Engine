#pragma once

#include <creation/assets/ProjectSession.h>

#include <JuceHeader.h>

#include <deque>
#include <functional>
#include <future>
#include <string>
#include <vector>

namespace ce::assets
{
// Building the compressed (GPU) form of a project's texture assets (docs/ASSET_PIPELINE.md, Material/GpuTexture.h).
//
// The compressed form is a computed asset: kind texture, media type application/x-djehuti-gpu-texture, one dependency (the
// image it was made from), kept at Derived/Textures/<source id>.djgt. It is rebuilt when the image changes and removed with it.

inline constexpr const char* derivedAssetRoot = "Derived/";

// Whether `source` is an image texture asset and its compressed form exists and was made from its current revision.
[[nodiscard]] bool GpuTextureUpToDate(const creation::assets::ProjectSession& session, const creation::assets::AssetDescriptor& source);
// Every image texture asset of the project without an up-to-date compressed form (all of them with `everything`).
[[nodiscard]] std::vector<creation::assets::AssetDescriptor> TexturesNeedingCompression(const creation::assets::ProjectSession& session,
                                                                                        bool everything = false);

struct TextureCompression {
    creation::assets::AssetDescriptor source;
    std::vector<std::uint8_t> payload;
    juce::String problem;
    int width = 0, height = 0, channels = 0;
    juce::String format;
    double milliseconds = 0;
};
// Decodes the image bytes and compresses them. Pure: no project access, safe on any thread.
[[nodiscard]] TextureCompression CompressTextureSource(const creation::assets::AssetDescriptor& source, const juce::MemoryBlock& image);
// Writes the compressed asset into the project (replacing the previous one for this source). Does not commit.
bool SaveGpuTexture(creation::assets::ProjectSession& session, const TextureCompression& compressed,
                    creation::assets::AssetDescriptor& saved, juce::String& error);
// Reads, compresses and saves every texture that needs it, on the calling thread, and commits once. For export and tests.
int BuildGpuTexturesNow(creation::assets::ProjectSession& session, bool everything, juce::StringArray& problems);

// The editor's background builder: finds textures that need a compressed form (on project open, when the project's revision
// changes, or when asked), compresses one at a time on a worker thread, and saves each on the message thread.
class GpuTextureBuilder final : private juce::Timer {
public:
    explicit GpuTextureBuilder(std::function<creation::assets::ProjectSession*()> session);
    ~GpuTextureBuilder() override;
    // Queues what needs building now (everything with `everything`). Returns how many were queued.
    int Scan(bool everything = false);
    [[nodiscard]] bool Busy() const { return !queue_.empty() || job_.valid() || scan_.valid() || scanAgain_; }
    // Queue, work in progress and what was built or failed since the editor started.
    [[nodiscard]] juce::var Describe() const;

private:
    void timerCallback() override;
    void Finish(TextureCompression result);
    // The scan and the reading of source images ask the project service over HTTP, once per texture, which on a large project
    // takes minutes; both run on worker threads so the message thread (and the loading screen) stay responsive.
    void StartScan(bool everything);
    void CollectScan();

    std::function<creation::assets::ProjectSession*()> session_;
    std::deque<creation::assets::AssetDescriptor> queue_;
    std::future<TextureCompression> job_;
    std::future<std::vector<creation::assets::AssetDescriptor>> scan_;
    std::string scanProjectId_;
    int scanRevision_ = -1;
    bool scanAgain_ = false;
    juce::String jobName_;
    juce::String projectId_;
    int lastRevision_ = -1;
    juce::Array<juce::var> history_;
    int built_ = 0, failed_ = 0;
};
} // namespace ce::assets
