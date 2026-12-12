#include "Assets/AssetReport.h"

#include "Assets/AssetPackStore.h"
#include "Material/GpuTexture.h"
#include "Material/MaterialAssets.h"

#include <algorithm>
#include <set>

namespace ce::assets
{
namespace
{
using creation::assets::AssetDescriptor;
using creation::assets::AssetKind;

constexpr std::size_t maximumScannedBytes = 16u * 1024u * 1024u;

// Documents whose text may name other assets.
bool Scanned(const AssetDescriptor& d)
{
    switch (d.kind) {
        case AssetKind::scene: case AssetKind::game: case AssetKind::material: case AssetKind::objectDefinition:
        case AssetKind::instance: case AssetKind::metadata: case AssetKind::script: case AssetKind::pod: case AssetKind::character:
            return !material::IsGpuTextureAsset(d);
        default:
            return d.mediaType.containsIgnoreCase("json") || d.mediaType.containsIgnoreCase("xml") || d.mediaType.startsWithIgnoreCase("text/");
    }
}

bool TokenChar(juce::juce_wchar c)
{
    return juce::CharacterFunctions::isLetterOrDigit(c) || c == ':' || c == '@' || c == '-' || c == '_' || c == '.';
}

juce::var Strings(const std::set<juce::String>& values)
{
    juce::Array<juce::var> out;
    for (const auto& v : values) out.add(v);
    return out;
}
} // namespace

juce::var BuildAssetReport(const creation::assets::ProjectSession& session, const AssetReportOptions& options)
{
    const auto& catalog = session.getManifest().assetCatalog;
    // Latest version of each asset id; older versions are history (counted in totals as stored bytes).
    std::map<juce::String, const AssetDescriptor*> latest;
    for (const auto& d : catalog.assets)
        if (auto& slot = latest[d.id]; slot == nullptr || d.revision > slot->revision || d.version.getIntValue() > slot->version.getIntValue()) slot = &d;
    std::map<juce::String, juce::String> identity;   // id or version id -> asset id
    for (const auto& d : catalog.assets) {
        identity[d.id] = d.id;
        if (d.versionId.isNotEmpty()) identity[d.versionId] = d.id;
    }
    const auto lookup = [&](juce::String token) -> juce::String {
        // The same rule as FindReferencedAsset: the token as the catalog keeps it, else the text after one "asset:".
        // A doubled prefix names nothing, so a document still holding one is listed under missing.
        if (IsDoublePrefixedAssetReference(token)) return {};
        if (const auto it = identity.find(token); it != identity.end()) return it->second;
        if (token.startsWith(assetReferencePrefix))
            if (const auto it = identity.find(token.substring(6)); it != identity.end()) return it->second;
        return {};
    };

    std::map<juce::String, std::set<juce::String>> dependsOn, usedBy;
    std::map<juce::String, std::set<juce::String>> missing;   // document -> references naming nothing
    std::map<juce::String, std::int64_t> measured;
    int scannedDocuments = 0;
    for (const auto& [id, d] : latest) {
        for (const auto& dependency : d->dependencies)
            if (const auto target = lookup(dependency.versionId.isNotEmpty() ? dependency.versionId : dependency.assetId); target.isNotEmpty()) {
                // A computed asset (a texture's compressed form) is made from its input; it does not "use" it.
                if (target != id) {
                    dependsOn[id].insert(target);
                    if (d->derivationKind != creation::assets::AssetDerivationKind::computed) usedBy[target].insert(id);
                }
            } else {
                missing[id].insert(dependency.assetId);
            }
        juce::MemoryBlock bytes;
        const bool scan = Scanned(*d) && (d->fileSizeBytes <= 0 || static_cast<std::size_t>(d->fileSizeBytes) <= maximumScannedBytes);
        if (!scan && d->fileSizeBytes > 0) continue;
        if (!session.readEntry(d->logicalPath, bytes)) continue;
        measured[id] = static_cast<std::int64_t>(bytes.getSize());
        if (!scan || bytes.getSize() > maximumScannedBytes) continue;
        ++scannedDocuments;
        const auto text = juce::String::fromUTF8(static_cast<const char*>(bytes.getData()), static_cast<int>(bytes.getSize()));
        auto p = text.getCharPointer();
        while (!p.isEmpty()) {
            while (!p.isEmpty() && !TokenChar(*p)) ++p;
            const auto start = p;
            while (!p.isEmpty() && TokenChar(*p)) ++p;
            const juce::String token(start, p);
            if (token.length() < 8) continue;
            const auto target = lookup(token);
            if (target.isNotEmpty()) {
                if (target != id) { dependsOn[id].insert(target); usedBy[target].insert(id); }
            } else if (token.startsWith("asset:") && token.length() > 12 && !token.startsWith("asset:runtime")) {
                missing[id].insert(token);
            }
        }
    }

    // Rows, totals by kind, largest, unused.
    struct Kind { int count = 0; std::int64_t bytes = 0; };
    std::map<juce::String, Kind> kinds;
    std::int64_t storedLatest = 0, storedAll = 0, compressedTextures = 0, textureSources = 0;
    for (const auto& d : catalog.assets) storedAll += d.fileSizeBytes > 0 ? d.fileSizeBytes : 0;
    juce::Array<juce::var> rows, unused;
    std::vector<std::pair<std::int64_t, juce::String>> bySize;
    int listed = 0, matching = 0;
    for (const auto& [id, d] : latest) {
        const auto bytes = d->fileSizeBytes > 0 ? d->fileSizeBytes : (measured.contains(id) ? measured[id] : 0);
        storedLatest += bytes;
        auto& k = kinds[creation::assets::toStorageToken(d->kind)];
        ++k.count;
        k.bytes += bytes;
        bySize.emplace_back(bytes, id);
        const bool root = d->kind == AssetKind::game || d->kind == AssetKind::scene || d->kind == AssetKind::audio || d->kind == AssetKind::script
                       || d->kind == AssetKind::pod;   // reached from outside the catalog (the game list, a script's asset:<id>)
        const bool isUnused = !root && !usedBy.contains(id) && !material::IsGpuTextureAsset(*d);
        if (isUnused) unused.add(juce::var(d->displayName + " (" + id + ")"));

        if (options.kind.isNotEmpty() && creation::assets::toStorageToken(d->kind) != options.kind) continue;
        if (options.search.isNotEmpty() && !d->displayName.containsIgnoreCase(options.search) && !d->logicalPath.containsIgnoreCase(options.search)) continue;
        ++matching;
        if (listed >= options.limit) continue;
        ++listed;
        auto* row = new juce::DynamicObject();
        row->setProperty("id", id);
        row->setProperty("version", d->versionId);
        row->setProperty("name", d->displayName);
        row->setProperty("kind", creation::assets::toStorageToken(d->kind));
        row->setProperty("category", d->category);
        row->setProperty("derivation", creation::assets::toStorageToken(d->derivationKind));
        row->setProperty("path", d->logicalPath);
        row->setProperty("bytes", bytes);
        row->setProperty("versions", catalog.findAllVersions(id).size());
        if (dependsOn.contains(id)) row->setProperty("dependsOn", Strings(dependsOn[id]));
        if (usedBy.contains(id)) row->setProperty("usedBy", Strings(usedBy[id]));
        if (missing.contains(id)) row->setProperty("missingReferences", Strings(missing[id]));
        if (isUnused) row->setProperty("unused", true);
        if (material::IsImageTextureAsset(*d)) {
            textureSources += bytes;
            auto* gpu = new juce::DynamicObject();
            if (const auto* derived = material::FindGpuTexture(catalog, *d)) {
                juce::MemoryBlock payload;
                const auto header = session.readEntry(derived->logicalPath, payload) ? material::ParseGpuTexture(payload.getData(), payload.getSize())
                                                                                      : std::nullopt;
                gpu->setProperty("asset", derived->id);
                gpu->setProperty("bytes", static_cast<juce::int64>(payload.getSize()));
                compressedTextures += static_cast<std::int64_t>(payload.getSize());
                if (header) {
                    gpu->setProperty("format", material::FormatName(header->format));
                    gpu->setProperty("width", header->width);
                    gpu->setProperty("height", header->height);
                    gpu->setProperty("levels", static_cast<int>(header->levels.size()));
                    gpu->setProperty("upToDate", header->sourceRevision == static_cast<std::uint32_t>(std::max(0, d->revision)));
                    const auto raw = material::UncompressedBytes(header->width, header->height, header->sourceChannels == 3 ? 3 : 4);
                    gpu->setProperty("uncompressedVideoBytes", static_cast<juce::int64>(raw));
                    gpu->setProperty("videoMemorySaving", payload.getSize() > 0 ? static_cast<double>(raw) / static_cast<double>(payload.getSize()) : 0.0);
                } else {
                    gpu->setProperty("upToDate", false);
                    gpu->setProperty("problem", "the compressed payload could not be read");
                }
            } else {
                gpu->setProperty("missing", true);
            }
            row->setProperty("compressed", juce::var(gpu));
        }
        rows.add(juce::var(row));
    }
    std::sort(bySize.begin(), bySize.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    juce::Array<juce::var> largest;
    for (std::size_t i = 0; i < std::min<std::size_t>(15, bySize.size()); ++i)
        largest.add(juce::var(latest[bySize[i].second]->displayName + " " + juce::String(bySize[i].first) + " bytes (" + bySize[i].second + ")"));

    auto* byKind = new juce::DynamicObject();
    for (const auto& [name, k] : kinds) {
        auto* row = new juce::DynamicObject();
        row->setProperty("count", k.count);
        row->setProperty("bytes", k.bytes);
        byKind->setProperty(name, juce::var(row));
    }
    juce::Array<juce::var> missingRows;
    for (const auto& [id, refs] : missing)
        for (const auto& ref : refs) missingRows.add(juce::var((latest.contains(id) ? latest[id]->displayName : id) + " -> " + ref));

    // Packs the open scene places: their payloads live in the Suite's pack store, not the project.
    juce::Array<juce::var> packs;
    {
        std::map<juce::String, std::vector<const PackUse*>> byPack;
        for (const auto& use : options.packUses) byPack[use.packId + "@" + use.packVersion].push_back(&use);
        for (const auto& [key, uses] : byPack) {
            AssetPackStore::Manifest manifest;
            juce::String error;
            auto* pack = new juce::DynamicObject();
            pack->setProperty("pack", uses.front()->packId);
            pack->setProperty("version", uses.front()->packVersion);
            juce::Array<juce::var> used;
            std::int64_t packBytes = 0;
            const bool read = AssetPackStore::readManifest(uses.front()->packId, uses.front()->packVersion, manifest, error);
            for (const auto* use : uses) {
                auto* row = new juce::DynamicObject();
                row->setProperty("asset", use->assetId);
                row->setProperty("instances", use->instances);
                if (read)
                    for (const auto& asset : manifest.assets)
                        if (asset.id == use->assetId) {
                            juce::MemoryBlock bytes;
                            juce::String readError;
                            if (AssetPackStore::readEntry(use->packId, use->packVersion, asset.payload, bytes, readError)) {
                                row->setProperty("bytes", static_cast<juce::int64>(bytes.getSize()));
                                packBytes += static_cast<std::int64_t>(bytes.getSize());
                            }
                            row->setProperty("kind", asset.kind);
                            row->setProperty("payload", asset.payload);
                        }
                used.add(juce::var(row));
            }
            pack->setProperty("assets", used);
            pack->setProperty("bytes", packBytes);
            if (!read) pack->setProperty("problem", error);
            packs.add(juce::var(pack));
        }
    }

    auto* totals = new juce::DynamicObject();
    totals->setProperty("assets", static_cast<int>(latest.size()));
    totals->setProperty("versions", catalog.assets.size());
    totals->setProperty("storedBytes", storedLatest);
    totals->setProperty("storedBytesAllVersions", storedAll);
    totals->setProperty("textureSourceBytes", textureSources);
    totals->setProperty("compressedTextureBytes", compressedTextures);
    totals->setProperty("byKind", juce::var(byKind));
    totals->setProperty("scannedDocuments", scannedDocuments);
    totals->setProperty("matching", matching);
    totals->setProperty("listed", listed);

    auto* out = new juce::DynamicObject();
    out->setProperty("project", session.getProjectId());
    out->setProperty("revision", session.getManifest().revision);
    out->setProperty("totals", juce::var(totals));
    out->setProperty("largest", largest);
    out->setProperty("unused", unused);
    out->setProperty("missing", missingRows);
    out->setProperty("packs", packs);
    out->setProperty("assets", rows);
    return juce::var(out);
}
} // namespace ce::assets
