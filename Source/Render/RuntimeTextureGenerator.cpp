#include "Render/RuntimeTextureGenerator.h"

#include <ImageGraph.h>

#include <algorithm>
#include <cmath>

namespace ce::render
{
namespace ns = ce::node_system;

namespace
{
inline constexpr const char* imageGraphMediaType = "application/x-djehuti-image-graph+json";

std::uint8_t ToByte(float value)
{
    return static_cast<std::uint8_t>(std::clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f);
}

float LinearToSrgb(float value)
{
    value = std::clamp(value, 0.0f, 1.0f);
    return value <= 0.0031308f ? value * 12.92f : 1.055f * std::pow(value, 1.0f / 2.4f) - 0.055f;
}

// `asset:<id or version id>`; a Suite id that already starts with "asset:" is its own reference (GameResources.h).
const creation::assets::AssetDescriptor* FindGraphAsset(const assets::GameResources& resources, const std::string& reference)
{
    return assets::FindReferencedAsset(resources.catalog.get(), juce::String(reference));
}

bool IsImageGraphAsset(const creation::assets::AssetDescriptor& descriptor)
{
    return descriptor.mediaType == imageGraphMediaType || descriptor.category == "image-graph";
}
} // namespace

std::vector<std::uint8_t> EncodeRgba8(const float* rgba, std::size_t pixelCount, bool data)
{
    std::vector<std::uint8_t> out(pixelCount * 4);
    for (std::size_t i = 0; i < pixelCount; ++i) {
        for (std::size_t c = 0; c < 3; ++c) {
            const float v = rgba[i * 4 + c];
            out[i * 4 + c] = ToByte(data ? v : LinearToSrgb(v));
        }
        out[i * 4 + 3] = ToByte(rgba[i * 4 + 3]);
    }
    return out;
}

struct RuntimeTextureGenerator::State
{
    assets::GameResources resources;
    image_graph::Library library;
    std::unique_ptr<image_graph::Evaluator> evaluator;
};

RuntimeTextureGenerator::RuntimeTextureGenerator(assets::GameResources resources) : state_(std::make_unique<State>())
{
    state_->resources = std::move(resources);
    image_graph::Host host;
    // Both read through the generator's current content source (SetResources), on the generator's own thread.
    auto* state = state_.get();
    // Image nodes name a project image by asset reference (what Djehuti Texture writes) or by logical path.
    const auto pathOf = [state](const juce::String& referenceOrPath) -> juce::String {
        if (!referenceOrPath.startsWith(assets::assetReferencePrefix)) return referenceOrPath;
        const auto* asset = assets::FindReferencedAsset(state->resources.catalog.get(), referenceOrPath);
        return asset ? asset->logicalPath : juce::String();
    };
    host.loadImage = [state, pathOf](const juce::String& referenceOrPath) -> image_graph::ImagePtr {
        juce::MemoryBlock bytes;
        const auto logicalPath = pathOf(referenceOrPath);
        if (!state->resources || logicalPath.isEmpty() || !state->resources.read(logicalPath, bytes)) return nullptr;
        const auto image = juce::ImageFileFormat::loadFrom(bytes.getData(), bytes.getSize());
        return image.isValid() ? image_graph::fromDisplayImage(image) : nullptr;
    };
    // A saved graph used inside a graph, by asset reference or logical path.
    host.loadGraph = [state, pathOf](const juce::String& referenceOrPath) {
        juce::MemoryBlock bytes;
        const auto logicalPath = pathOf(referenceOrPath);
        if (!state->resources || logicalPath.isEmpty() || !state->resources.read(logicalPath, bytes)) {
            image_graph::Host::LoadedGraph failed;
            failed.error = "could not read " + referenceOrPath;
            return failed;
        }
        return image_graph::readGraphDocument(bytes.toString());
    };
    state_->evaluator = std::make_unique<image_graph::Evaluator>(state_->library, std::move(host));
}

RuntimeTextureGenerator::~RuntimeTextureGenerator() = default;

void RuntimeTextureGenerator::SetResources(assets::GameResources resources)
{
    if (resources.catalog != state_->resources.catalog) state_->evaluator->clearCache();   // the same names may now read other bytes
    state_->resources = std::move(resources);
}

bool RuntimeTextureGenerator::Generate(const TextureGraphRequest& request, GeneratedTexture& result, std::string& error)
{
    const auto started = juce::Time::getMillisecondCounterHiRes();
    const auto* descriptor = FindGraphAsset(state_->resources, request.graph);
    if (descriptor == nullptr) {
        error = assets::IsDoublePrefixedAssetReference(juce::String(request.graph))
            ? "\"" + request.graph + "\" repeats the asset: prefix. Catalog ids already start with asset:; name the graph by its id (" + request.graph.substr(6) + ")."
            : "No Image Graph asset \"" + request.graph + "\" in this game's catalog. Name one as asset:<id or version id>.";
        return false;
    }
    if (!IsImageGraphAsset(*descriptor)) {
        error = "Asset \"" + descriptor->displayName.toStdString() + "\" (" + request.graph + ") is not an Image Graph.";
        return false;
    }
    juce::MemoryBlock bytes;
    if (!state_->resources.read(descriptor->logicalPath, bytes)) {
        error = "The Image Graph \"" + descriptor->displayName.toStdString() + "\" (" + descriptor->logicalPath.toStdString() + ") could not be read.";
        return false;
    }
    const auto loaded = image_graph::readGraphDocument(bytes.toString());
    if (loaded.graph == nullptr) {
        error = "The Image Graph \"" + descriptor->displayName.toStdString() + "\" could not be read: " + loaded.error.toStdString();
        return false;
    }
    const auto& graph = *loaded.graph;

    // Params by symbol id, each kept as the kind of value the param itself holds.
    auto& overrides = state_->evaluator->getHost().paramOverrides;
    overrides.clear();
    for (const auto& [id, value] : request.params) {
        const auto symbol = std::find_if(graph.Symbols().begin(), graph.Symbols().end(),
                                         [&](const ns::Symbol& s) { return s.id == id && s.kind == ns::SymbolKind::Param; });
        if (symbol == graph.Symbols().end()) {
            error = "The Image Graph \"" + descriptor->displayName.toStdString() + "\" has no param \"" + id + "\".";
            return false;
        }
        if (std::holds_alternative<std::int64_t>(symbol->value)) overrides[id] = static_cast<std::int64_t>(std::llround(value));
        else if (std::holds_alternative<bool>(symbol->value)) overrides[id] = value != 0.0;
        else if (std::holds_alternative<float>(symbol->value)) overrides[id] = static_cast<float>(value);
        else {
            error = "The param \"" + id + "\" of \"" + descriptor->displayName.toStdString() + "\" is not a number, so a game value cannot set it.";
            return false;
        }
    }

    const ns::Node* outputNode = nullptr;
    for (const auto& [id, candidate] : graph.Nodes()) {
        const auto* definition = state_->library.find(candidate->TypeName());
        if (definition == nullptr || definition->descriptor.graphPort != ns::GraphPort::output || candidate->Outputs().empty()) continue;
        if (request.output.empty() || ns::GraphPortName(*candidate, ns::GraphPort::output) == request.output) {
            if (outputNode == nullptr || candidate->Id() < outputNode->Id()) outputNode = candidate.get();
        }
    }
    if (outputNode == nullptr) {
        error = "The Image Graph \"" + descriptor->displayName.toStdString() + "\" has no output"
              + (request.output.empty() ? std::string(".") : " called \"" + request.output + "\".");
        return false;
    }
    juce::String evaluateError;
    const auto image = state_->evaluator->evaluate(graph, outputNode->Id(), outputNode->Outputs().front().name, evaluateError);
    if (image == nullptr || image->width <= 0 || image->height <= 0) {
        error = "The Image Graph \"" + descriptor->displayName.toStdString() + "\" failed: " + evaluateError.toStdString();
        return false;
    }
    result.width = image->width;
    result.height = image->height;
    result.data = image->data;
    result.rgba = EncodeRgba8(image->rgba.data(), static_cast<std::size_t>(image->width) * static_cast<std::size_t>(image->height), image->data);
    result.milliseconds = juce::Time::getMillisecondCounterHiRes() - started;
    return true;
}

RuntimeTextureService::RuntimeTextureService(Deliver deliver) : deliver_(std::move(deliver))
{
    thread_ = std::thread([this] { Run(); });
}

RuntimeTextureService::~RuntimeTextureService()
{
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void RuntimeTextureService::Request(const std::string& name, assets::GameResources resources, TextureGraphRequest request)
{
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        auto& status = statuses_[name];
        status.source = request.graph;
        status.state = "queued";
        status.error.clear();
        const auto waiting = std::find_if(queue_.begin(), queue_.end(), [&](const Job& job) { return job.name == name; });
        if (waiting != queue_.end()) {
            waiting->resources = std::move(resources);
            waiting->request = std::move(request);
        } else {
            queue_.push_back({ name, std::move(resources), std::move(request) });
        }
    }
    wake_.notify_all();
}

bool RuntimeTextureService::Pixels(const std::string& name, int width, int height, const std::vector<float>& linearRgba, bool data,
                                   std::string& error)
{
    const auto started = juce::Time::getMillisecondCounterHiRes();
    if (width <= 0 || height <= 0 || width > 4096 || height > 4096) {
        error = "A runtime texture is 1 to 4096 pixels wide and high.";
        return false;
    }
    const auto count = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    if (linearRgba.size() != count * 4) {
        error = "A " + std::to_string(width) + " x " + std::to_string(height) + " texture takes " + std::to_string(count * 4)
              + " values (RGBA per pixel); " + std::to_string(linearRgba.size()) + " were given.";
        return false;
    }
    const bool delivered = deliver_ && deliver_(name, width, height, EncodeRgba8(linearRgba.data(), count, data));
    const std::lock_guard<std::mutex> lock(mutex_);
    auto& status = statuses_[name];
    status.source = "pixels";
    status.state = delivered ? "ready" : "failed";
    status.error = delivered ? std::string{} : "the name is not a valid runtime texture name";
    status.width = width;
    status.height = height;
    status.milliseconds = juce::Time::getMillisecondCounterHiRes() - started;
    if (delivered) ++status.generated;
    if (!delivered) error = status.error;
    return delivered;
}

std::map<std::string, RuntimeTextureService::Status> RuntimeTextureService::Statuses() const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    return statuses_;
}

bool RuntimeTextureService::Idle() const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    return queue_.empty() && !busy_;
}

void RuntimeTextureService::Run()
{
    std::unique_ptr<RuntimeTextureGenerator> generator;
    for (;;) {
        Job job;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            wake_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
            if (stopping_) return;
            job = std::move(queue_.front());
            queue_.erase(queue_.begin());
            busy_ = true;
        }
        // One generator for the service's life: its FRust routines compile once (under the FRust runtime's process-wide lock,
        // which plugin calls on other threads wait for) and are never unloaded while plugins run. A request brings the content
        // it reads.
        if (generator == nullptr) generator = std::make_unique<RuntimeTextureGenerator>(job.resources);
        else generator->SetResources(job.resources);
        GeneratedTexture result;
        std::string error;
        bool ok = generator->Generate(job.request, result, error);
        if (ok && !(deliver_ && deliver_(job.name, result.width, result.height, std::move(result.rgba)))) {
            ok = false;
            error = "the image could not be handed to the renderer (" + std::to_string(result.width) + " x " + std::to_string(result.height) + ")";
        }
        if (!ok) juce::Logger::writeToLog("Runtime texture \"" + juce::String(job.name) + "\": " + juce::String(error));
        const std::lock_guard<std::mutex> lock(mutex_);
        busy_ = false;
        auto& status = statuses_[job.name];
        if (status.state != "queued" || std::none_of(queue_.begin(), queue_.end(), [&](const Job& j) { return j.name == job.name; })) {
            status.state = ok ? "ready" : "failed";
            status.error = error;
        }
        status.width = result.width;
        status.height = result.height;
        status.milliseconds = result.milliseconds;
        if (ok) ++status.generated;
    }
}
} // namespace ce::render
