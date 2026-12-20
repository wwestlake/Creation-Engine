#include "Assets/TextureDerivatives.h"
#include "Diagnostics/RenderDiagnostics.h"

#include "Material/GpuTexture.h"
#include "Material/MaterialAssets.h"

#include <creation/assets/ProjectAssetService.h>
#include <creation/services/SuiteVfsServiceClient.h>

#include <stb_image.h>
#include <zlib.h>

#include <chrono>

namespace ce::assets
{
namespace
{
std::uint32_t RevisionOf(const creation::assets::AssetDescriptor& source)
{
    return static_cast<std::uint32_t>(juce::jmax(0, source.revision));
}

juce::var Row(const TextureCompression& result, const creation::assets::AssetDescriptor* saved)
{
    auto* row = new juce::DynamicObject();
    row->setProperty("source", result.source.id);
    row->setProperty("name", result.source.displayName);
    if (result.problem.isNotEmpty()) {
        row->setProperty("problem", result.problem);
    } else {
        row->setProperty("format", result.format);
        row->setProperty("width", result.width);
        row->setProperty("height", result.height);
        row->setProperty("sourceBytes", static_cast<juce::int64>(result.source.fileSizeBytes));
        row->setProperty("compressedBytes", static_cast<juce::int64>(result.payload.size()));
        row->setProperty("milliseconds", result.milliseconds);
        if (saved) row->setProperty("asset", saved->id);
    }
    row->setProperty("at", juce::Time::getCurrentTime().toISO8601(true));
    return juce::var(row);
}
} // namespace

namespace
{
juce::String LogicalPathOf(const juce::String& path)
{
    auto normalized = path.replaceCharacter('\\', '/').trim();
    while (normalized.startsWithChar('/')) normalized = normalized.substring(1);
    return normalized;
}

// Whether the compressed form of `source` exists in the catalog and was made from its current revision. Reads only the first
// bytes of the derived file (a ranged request), never the mip chain.
bool UpToDateThroughClient(const creation::services::SuiteVfsServiceClient& client, const juce::String& projectId,
                           const creation::assets::AssetCatalog& catalog, const creation::assets::AssetDescriptor& source)
{
    if (!material::IsImageTextureAsset(source)) return true;
    const auto* derived = material::FindGpuTexture(catalog, source);
    if (derived == nullptr) return false;
    juce::MemoryBlock head;
    juce::int64 total = 0;
    if (!client.readProjectEntryRange(projectId, LogicalPathOf(derived->logicalPath), 0, static_cast<juce::int64>(material::gpuTexturePeekBytes), head, total))
        return false;
    const auto revision = material::PeekGpuTextureSourceRevision(head.getData(), head.getSize());
    return revision && *revision == RevisionOf(source);
}

std::vector<creation::assets::AssetDescriptor> ScanCatalog(const juce::String& projectId, const creation::assets::AssetCatalog& catalog, bool everything)
{
    std::vector<creation::assets::AssetDescriptor> out;
    creation::services::SuiteVfsServiceClient client;
    if (!everything && !client.discover()) return out;
    for (const auto& descriptor : catalog.query({ creation::assets::AssetKind::texture })) {
        if (!material::IsImageTextureAsset(descriptor)) continue;
        // Only the latest version of each texture: older versions are history, not something a game draws.
        if (const auto* latest = catalog.findById(descriptor.id); latest != nullptr && latest->versionId != descriptor.versionId) continue;
        if (everything || !UpToDateThroughClient(client, projectId, catalog, descriptor)) out.push_back(descriptor);
    }
    return out;
}
} // namespace

bool GpuTextureUpToDate(const creation::assets::ProjectSession& session, const creation::assets::AssetDescriptor& source)
{
    if (!material::IsImageTextureAsset(source)) return true;
    creation::services::SuiteVfsServiceClient client;
    if (!client.discover()) return false;
    return UpToDateThroughClient(client, session.getProjectId(), session.getManifest().assetCatalog, source);
}

std::vector<creation::assets::AssetDescriptor> TexturesNeedingCompression(const creation::assets::ProjectSession& session, bool everything)
{
    if (!session.isValid()) return {};
    return ScanCatalog(session.getProjectId(), session.getManifest().assetCatalog, everything);
}

TextureCompression CompressTextureSource(const creation::assets::AssetDescriptor& source, const juce::MemoryBlock& image)
{
    TextureCompression result;
    result.source = source;
    const auto start = std::chrono::steady_clock::now();
    int width = 0, height = 0, channels = 0;
    stbi_uc* pixels = stbi_load_from_memory(static_cast<const stbi_uc*>(image.getData()), static_cast<int>(image.getSize()), &width, &height,
                                            &channels, 0);
    if (pixels == nullptr) {
        result.problem = "The image of \"" + source.displayName + "\" could not be decoded (" + juce::String(stbi_failure_reason()) + ").";
        return result;
    }
    const auto crc = static_cast<std::uint32_t>(crc32(0L, static_cast<const Bytef*>(image.getData()), static_cast<uInt>(image.getSize())));
    result.payload = material::CompressTexture(pixels, width, height, channels, RevisionOf(source), crc, image.getSize());
    stbi_image_free(pixels);
    result.width = width;
    result.height = height;
    result.channels = channels;
    if (result.payload.empty()) {
        result.problem = "\"" + source.displayName + "\" (" + juce::String(width) + " x " + juce::String(height) + ", " + juce::String(channels)
                       + " channels) cannot be compressed.";
        return result;
    }
    if (const auto header = material::ParseGpuTexture(result.payload.data(), result.payload.size())) result.format = material::FormatName(header->format);
    result.milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    return result;
}

bool SaveGpuTexture(creation::assets::ProjectSession& session, const TextureCompression& compressed, creation::assets::AssetDescriptor& saved,
                    juce::String& error)
{
    if (compressed.payload.empty()) { error = compressed.problem.isNotEmpty() ? compressed.problem : "Nothing to save."; return false; }
    creation::assets::ProjectAssetService::ImportOptions options;
    options.kind = creation::assets::AssetKind::texture;
    options.displayName = compressed.source.displayName + " (" + compressed.format + ")";
    options.logicalPath = material::GpuTextureLogicalPath(derivedAssetRoot, compressed.source.id);
    options.category = material::gpuTextureCategory;
    options.description = "Block-compressed mip chain of " + compressed.source.displayName + ", made by Djehuti Engine.";
    options.mediaType = material::gpuTextureMediaType;
    options.sourceApp = "Djehuti Engine";
    options.sourceTool = "Texture compression";
    options.derivationKind = creation::assets::AssetDerivationKind::computed;
    options.dependencies.add({ compressed.source.id, compressed.source.versionId });
    options.derivedFromVersionId = compressed.source.versionId;
    options.originalAssetId = compressed.source.id;
    options.importerId = "djehuti-engine.gpu-texture";
    options.importerVersion = "1";
    options.tags = { "derived", "compressed-texture" };
    options.compressionLevel = 1;   // block data barely deflates further; do not spend time on it
    juce::MemoryBlock data(compressed.payload.data(), compressed.payload.size());
    return creation::assets::ProjectAssetService::saveGeneratedAsset(session, data, options, saved, error);
}

int BuildGpuTexturesNow(creation::assets::ProjectSession& session, bool everything, juce::StringArray& problems)
{
    int built = 0;
    for (const auto& source : TexturesNeedingCompression(session, everything)) {
        juce::MemoryBlock image;
        if (!session.readEntry(source.logicalPath, image)) { problems.add("The image of \"" + source.displayName + "\" could not be read."); continue; }
        const auto result = CompressTextureSource(source, image);
        creation::assets::AssetDescriptor saved;
        juce::String error;
        if (!SaveGpuTexture(session, result, saved, error)) { problems.add(error); continue; }
        ++built;
    }
    if (built > 0) {
        juce::String error;
        if (!session.commit(error)) { problems.add("The compressed textures could not be committed: " + error); return 0; }
    }
    return built;
}

GpuTextureBuilder::GpuTextureBuilder(std::function<creation::assets::ProjectSession*()> session) : session_(std::move(session))
{
    startTimer(500);
}

GpuTextureBuilder::~GpuTextureBuilder()
{
    stopTimer();
    if (job_.valid()) job_.wait();
    if (scan_.valid()) scan_.wait();
}

int GpuTextureBuilder::Scan(bool everything)
{
    auto* session = session_ ? session_() : nullptr;
    if (session == nullptr || !session->isValid()) return 0;
    int queued = 0;
    for (auto& source : TexturesNeedingCompression(*session, everything)) {
        const bool already = std::any_of(queue_.begin(), queue_.end(), [&](const auto& q) { return q.versionId == source.versionId; })
                          || (job_.valid() && jobName_ == source.versionId);
        if (already) continue;
        queue_.push_back(std::move(source));
        ++queued;
    }
    return queued;
}

void GpuTextureBuilder::StartScan(bool everything)
{
    auto* session = session_ ? session_() : nullptr;
    if (session == nullptr || !session->isValid() || scan_.valid()) return;
    scanProjectId_ = session->getProjectId().toStdString();
    scanRevision_ = static_cast<int>(session->getManifest().revision);
    // The worker gets its own copies: it never touches the session, which the message thread may change meanwhile.
    scan_ = std::async(std::launch::async, [projectId = session->getProjectId().toStdString(), catalog = session->getManifest().assetCatalog, everything] {
        return ScanCatalog(juce::String(projectId), catalog, everything);
    });
}

void GpuTextureBuilder::CollectScan()
{
    if (!scan_.valid() || scan_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    auto found = scan_.get();
    auto* session = session_ ? session_() : nullptr;
    if (session == nullptr || !session->isValid() || session->getProjectId().toStdString() != scanProjectId_) return;   // another project meanwhile
    int queued = 0;
    for (auto& source : found) {
        const bool already = std::any_of(queue_.begin(), queue_.end(), [&](const auto& q) { return q.versionId == source.versionId; })
                          || (job_.valid() && jobName_ == source.versionId);
        if (already) continue;
        queue_.push_back(std::move(source));
        ++queued;
    }
    if (queued > 0) juce::Logger::writeToLog("Texture compression: " + juce::String(queued) + " texture(s) need a compressed form.");
}

void GpuTextureBuilder::timerCallback()
{
    auto* session = session_ ? session_() : nullptr;
    if (session == nullptr || !session->isValid()) { queue_.clear(); projectId_.clear(); return; }
    CollectScan();
    // A new project, or a change saved by any tool: look again (on a worker thread) for textures without an up-to-date compressed form.
    const int revision = static_cast<int>(session->getManifest().revision);
    if (session->getProjectId() != projectId_ || revision != lastRevision_) {
        projectId_ = session->getProjectId();
        lastRevision_ = revision;
        scanAgain_ = true;
    }
    if (scanAgain_ && !scan_.valid() && !job_.valid()) { scanAgain_ = false; StartScan(false); }
    if (job_.valid()) {
        if (job_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
        Finish(job_.get());
        jobName_.clear();
    }
    if (!queue_.empty()) {
        auto source = queue_.front();
        queue_.pop_front();
        jobName_ = source.versionId;
        // The image is read and compressed on the worker: reading it is an HTTP request to the project service.
        job_ = std::async(std::launch::async, [source, projectId = session->getProjectId().toStdString()] {
            creation::services::SuiteVfsServiceClient client;
            juce::MemoryBlock image;
            if (!client.discover() || !client.readProjectEntry(juce::String(projectId), LogicalPathOf(source.logicalPath), image)) {
                TextureCompression failed;
                failed.source = source;
                failed.problem = "The image of \"" + source.displayName + "\" could not be read from the project.";
                return failed;
            }
            return CompressTextureSource(source, image);
        });
    }
}

void GpuTextureBuilder::Finish(TextureCompression result)
{
    auto* session = session_ ? session_() : nullptr;
    creation::assets::AssetDescriptor saved;
    juce::String error;
    bool ok = result.problem.isEmpty() && session != nullptr && session->isValid();
    if (ok) {
        // The image may have changed while it was compressed: then this result is stale and the next scan redoes it.
        const auto* current = session->getManifest().assetCatalog.findByVersionId(result.source.versionId);
        if (current == nullptr || current->revision != result.source.revision) return;
        {
            diagnostics::RenderDiagnostics::ScopedBlock diagBlock("texture derivative save + manifest commit", 0.0);
            diagBlock.Detail(result.source.displayName + " -> " + result.format + " " + juce::String(result.width) + "x" + juce::String(result.height)
                             + ", compressed in " + juce::String(result.milliseconds, 0) + " ms");
            ok = SaveGpuTexture(*session, result, saved, error) && session->commit(error);
        }
        if (!ok) result.problem = "\"" + result.source.displayName + "\": " + error;
    }
    if (ok) {
        ++built_;
        lastRevision_ = static_cast<int>(session->getManifest().revision);   // our own commit needs no rescan
        juce::Logger::writeToLog("Texture compression: " + result.source.displayName + " -> " + result.format + " " + juce::String(result.width)
                                 + "x" + juce::String(result.height) + ", " + juce::String(static_cast<juce::int64>(result.source.fileSizeBytes)) + " -> "
                                 + juce::String(static_cast<juce::int64>(result.payload.size())) + " bytes, "
                                 + juce::String(result.milliseconds, 0) + " ms");
    } else {
        ++failed_;
        juce::Logger::writeToLog("Texture compression failed: " + result.problem);
    }
    history_.add(Row(result, ok ? &saved : nullptr));
    while (history_.size() > 64) history_.remove(0);
}

juce::var GpuTextureBuilder::Describe() const
{
    auto* object = new juce::DynamicObject();
    juce::Array<juce::var> queued;
    for (const auto& q : queue_) queued.add(q.displayName);
    object->setProperty("queued", queued);
    object->setProperty("working", job_.valid());
    object->setProperty("built", built_);
    object->setProperty("failed", failed_);
    object->setProperty("recent", history_);
    return juce::var(object);
}
} // namespace ce::assets
