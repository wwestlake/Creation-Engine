#pragma once

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <thread>
#include <memory>
#include <string>
#include <vector>

#include "Assets/GameResources.h"

namespace ce::render
{
// Runtime texture generation (docs/RUNTIME_TEXTURES.md, baseline C-2). A game makes textures while it runs in two ways:
// it hands over pixels it computed itself, or it evaluates an Image Graph asset made in Djehuti Texture with its params set
// from game data. Image graphs run through Djehuti Texture's own Image Lab library (apps/CreationTexture/ImageLab), linked
// into the Engine: the same nodes and FRust pixel routines, never a copy.

// Linear-light RGBA floats (straight alpha) to 8-bit RGBA: sRGB-encoded for colour, as stored for data (normals, heights).
[[nodiscard]] std::vector<std::uint8_t> EncodeRgba8(const float* rgba, std::size_t pixelCount, bool data);

struct TextureGraphRequest
{
    std::string graph;                       // `asset:<id or version id>` of an Image Graph asset
    std::string output;                      // the graph's output by name; empty = its first output
    std::map<std::string, double> params;    // graph params by symbol id
};

struct GeneratedTexture
{
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> rgba;          // 8-bit RGBA, top row first
    bool data = false;
    double milliseconds = 0.0;
};

// Evaluates image graphs against one game's content. Not thread-safe: one generator per worker thread. The FRust pixel
// routines compile on the first graph and are kept.
class RuntimeTextureGenerator final
{
public:
    explicit RuntimeTextureGenerator(assets::GameResources resources);
    ~RuntimeTextureGenerator();
    RuntimeTextureGenerator(const RuntimeTextureGenerator&) = delete;
    RuntimeTextureGenerator& operator=(const RuntimeTextureGenerator&) = delete;

    // Points the generator at another view of the content (the editor hands a fresh one per request).
    void SetResources(assets::GameResources resources);
    bool Generate(const TextureGraphRequest& request, GeneratedTexture& result, std::string& error);

private:
    struct State;
    std::unique_ptr<State> state_;
};
// Runs image graph requests on a worker thread of its own, newest request per name first served, and hands each finished
// image to `deliver` (on the worker). Remembers how each name last went, for diagnostics.
class RuntimeTextureService final
{
public:
    using Deliver = std::function<bool(const std::string& name, int width, int height, std::vector<std::uint8_t> rgba)>;
    explicit RuntimeTextureService(Deliver deliver);
    ~RuntimeTextureService();

    // Queues a graph for `name`; a request still waiting for the same name is replaced.
    void Request(const std::string& name, assets::GameResources resources, TextureGraphRequest request);
    // Pixels a game computed itself: recorded the same way, delivered at once.
    bool Pixels(const std::string& name, int width, int height, const std::vector<float>& linearRgba, bool data, std::string& error);

    struct Status
    {
        std::string source;      // "pixels" or the graph reference
        std::string state;       // "queued", "ready" or "failed"
        std::string error;
        int width = 0, height = 0;
        double milliseconds = 0.0;
        int generated = 0;
    };
    [[nodiscard]] std::map<std::string, Status> Statuses() const;
    [[nodiscard]] bool Idle() const;

private:
    void Run();

    struct Job { std::string name; assets::GameResources resources; TextureGraphRequest request; };
    Deliver deliver_;
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::vector<Job> queue_;
    std::map<std::string, Status> statuses_;
    bool busy_ = false;
    bool stopping_ = false;
    std::thread thread_;
};
} // namespace ce::render
