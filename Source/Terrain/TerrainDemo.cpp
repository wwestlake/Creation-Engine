#include "Terrain/TerrainDemo.h"

#include "Render/ViewportComponent.h"
#include "Scene/EngineSceneSerializer.h"
#include "Scene/GeneratedGeometry.h"
#include "Terrain/TerrainAsset.h"
#include "Terrain/TerrainBake.h"

#include <algorithm>
#include <cmath>

namespace ce::terrain
{
namespace
{
double Now() { return juce::Time::getMillisecondCounterHiRes() * 0.001; }
constexpr double stepTimeoutSeconds = 180.0;

juce::var Point(double x, double y, double z)
{
    juce::Array<juce::var> values;
    values.add(x);
    values.add(y);
    values.add(z);
    return juce::var(values);
}

juce::var Object(std::initializer_list<std::pair<const char*, juce::var>> properties)
{
    auto* object = new juce::DynamicObject();
    for (const auto& [name, value] : properties) object->setProperty(name, value);
    return juce::var(object);
}
} // namespace

TerrainDemo::TerrainDemo(Context context) : c_(std::move(context))
{
    c_.output.createDirectory();
    BuildSteps();
    stepStarted_ = Now();
    startTimerHz(20);
}

TerrainDemo::~TerrainDemo() { stopTimer(); }

void TerrainDemo::Check(bool ok, const juce::String& what, const juce::String& detail)
{
    checks_.add(Object({{"check", what}, {"ok", ok}, {"detail", detail}}));
    if (!ok) {
        allOk_ = false;
        juce::Logger::writeToLog("Terrain demo FAILED: " + what + (detail.isNotEmpty() ? " (" + detail + ")" : juce::String()));
    }
}

bool TerrainDemo::WaitFrames(int frames)
{
    if (++waited_ < frames) return false;
    waited_ = 0;
    return true;
}

bool TerrainDemo::Capture(const juce::String& name)
{
    if (!capturePending_) {
        capturePending_ = true;
        captureDone_ = false;
        const auto file = c_.output.getChildFile(name + ".png");
        c_.viewport.CaptureFrame([this, file](juce::Image image) {
            file.deleteFile();
            juce::FileOutputStream stream(file);
            if (stream.openedOk()) juce::PNGImageFormat().writeImageToStream(image, stream);
            captureDone_ = true;
        });
        return false;
    }
    if (!captureDone_) return false;
    capturePending_ = false;
    captures_.add(name + ".png");
    return true;
}

TerrainDemo::Step TerrainDemo::Sculpt(const juce::String& label, double x, double z, engine::TerrainBrushOp op, double radius, double strength,
                                      int material, int frames)
{
    return [this, label, x, z, op, radius, strength, material, frames, step = 0]() mutable {
        const auto centre = c_.viewport.getLocalBounds().getCentre().toFloat();
        if (step == 0) {
            const double h = c_.editor.HeightAt(x, z).value_or(12.0);
            c_.viewport.SetDirectedCameraPose({static_cast<float>(x), static_cast<float>(h + 34.0), static_cast<float>(z - 40.0)},
                                              {static_cast<float>(x), static_cast<float>(h), static_cast<float>(z)});
            step = 1;
            waited_ = 0;
            return false;
        }
        if (step == 1) {
            if (!WaitFrames(10)) return false;
            c_.panel.SetBrushTool(true, op, radius, strength, material);
            c_.viewport.SimulatePointer(centre, true);
            step = 2;
            waited_ = 0;
            return false;
        }
        if (step == 2) {
            if (!WaitFrames(frames)) return false;
            c_.viewport.SimulatePointer(centre, false);
            c_.panel.SetBrushTool(false, op, radius, strength, material);
            step = 3;
            waited_ = 0;
            return false;
        }
        const bool idle = c_.editor.PendingBuilds() == 0 && static_cast<int>(c_.editor.Inspect().getProperty("queuedChunks", 0)) == 0;
        if (!idle) return false;
        facts_->setProperty("sculpted " + label, true);
        return true;
    };
}

void TerrainDemo::BuildSteps()
{
    auto& s = steps_;
    const auto idle = [this] { return c_.editor.PendingBuilds() == 0 && static_cast<int>(c_.editor.Inspect().getProperty("queuedChunks", 0)) == 0; };
    const auto overview = [this] { c_.viewport.SetDirectedCameraPose({64.0f, 70.0f, -52.0f}, {64.0f, 6.0f, 66.0f}); };

    s.push_back({"wait for the GL viewport", [this] { return c_.viewport.IsGlReady() && WaitFrames(10); }});

    s.push_back({"generate a geological terrain from the panel", [this, overview] {
        views::TerrainPanel::Generation g;
        g.seed = 7;
        g.chunksX = 4;
        g.chunksY = 1;
        g.chunksZ = 4;
        g.chunkCells = 16;
        g.spacing = 2.0;   // 32 m chunks of 16 cells: the terrain is 128 m across in 16 chunks, light enough to replicate whole
        g.baseHeight = 14.0;
        g.amplitude = 9.0;
        g.frequency = 0.025;
        g.octaves = 4;
        g.caves = false;
        c_.panel.SetGeneration(g);
        c_.editor.SetMaterial(demoMaterialName);
        juce::String error;
        const bool ok = c_.panel.Generate(error);
        Check(ok, "the demonstration terrain generates from the panel's settings", error);
        if (!ok) { Finish(); return true; }
        overview();
        return true;
    }});
    s.push_back({"mesh every chunk", [this, idle] { return idle() && WaitFrames(8); }});
    s.push_back({"capture the generated terrain", [this] { return Capture("01_generated_terrain"); }});
    s.push_back({"geological materials view", [this] {
        c_.panel.SetDebugView(render::TerrainDebugMode::materials, false, false);
        return WaitFrames(10);
    }});
    s.push_back({"capture geological materials", [this] { return Capture("02_geological_materials"); }});
    s.push_back({"back to the shaded view", [this] {
        c_.panel.SetDebugView(render::TerrainDebugMode::shaded, false, false);
        return WaitFrames(4);
    }});

    // Sculpt through the viewport's pointer path: the same code a designer's mouse drives.
    s.push_back({"raise a hill", Sculpt("hill", 96.0, 96.0, engine::TerrainBrushOp::raise, 11.0, 5.0, 0, 28)});
    s.push_back({"cut a valley", Sculpt("valley", 30.0, 96.0, engine::TerrainBrushOp::lower, 9.0, 5.0, 0, 28)});
    s.push_back({"paint sand in the valley", Sculpt("sand", 30.0, 96.0, engine::TerrainBrushOp::paint, 10.0, 6.0, 2, 14)});
    s.push_back({"flatten a spawn pad", Sculpt("pad", 64.0, 64.0, engine::TerrainBrushOp::flatten, 8.0, 8.0, 0, 24)});
    s.push_back({"overview camera", [this, overview] { overview(); return WaitFrames(12); }});
    s.push_back({"capture the authored terrain", [this] { return Capture("03_authored_terrain"); }});

    s.push_back({"check the authored terrain", [this] {
        const auto* volume = c_.editor.Volume();
        if (volume == nullptr) { Check(false, "the terrain exists"); Finish(); return true; }
        const double pad = c_.editor.HeightAt(64.0, 64.0).value_or(-1.0), hill = c_.editor.HeightAt(96.0, 96.0).value_or(-1.0),
                     valley = c_.editor.HeightAt(30.0, 96.0).value_or(-1.0);
        Check(hill > pad + 2.0, "the sculpted hill stands above the spawn pad", "hill " + juce::String(hill, 2) + " m, pad " + juce::String(pad, 2) + " m");
        Check(valley < pad - 2.0, "the sculpted valley lies below the spawn pad", "valley " + juce::String(valley, 2) + " m, pad " + juce::String(pad, 2) + " m");
        double lowest = 1e9, highest = -1e9;
        for (double x = 4.0; x < 124.0; x += 4.0)
            for (double z = 4.0; z < 124.0; z += 4.0) {
                const auto h = c_.editor.HeightAt(x, z);
                if (!h) continue;
                lowest = std::min(lowest, *h);
                highest = std::max(highest, *h);
            }
        Check(highest - lowest > 10.0, "the terrain has real elevation change", juce::String(highest - lowest, 1) + " m between its lowest and highest ground");
        int sandVertices = 0;
        for (const auto& coord : volume->AllChunks()) {
            if (coord.x > 1 || coord.z < 2) continue;   // the valley's side of the terrain
            const auto chunk = c_.editor.ChunkAt(coord);
            if (!chunk) continue;
            for (const auto& v : chunk->surface->vertices)
                for (int i = 0; i < 4; ++i)
                    if (v.materialWeights[i] > 0.5f && static_cast<int>(v.materialIds[i] + 0.5f) == 2) ++sandVertices;
        }
        Check(sandVertices > 0, "paint reached the vertex blends in the valley", juce::String(sandVertices) + " vertices carry the sand layer");
        facts_->setProperty("heights", Object({{"pad", pad}, {"hill", hill}, {"valley", valley}, {"lowest", lowest}, {"highest", highest}}));
        // Where the players stand: on the flattened pad, a little apart.
        facts_->setProperty("spawnA", Point(60.0, pad, 62.0));
        facts_->setProperty("spawnB", Point(68.0, pad, 66.0));
        facts_->setProperty("hill", Point(96.0, hill, 96.0));
        facts_->setProperty("valley", Point(30.0, valley, 96.0));
        return true;
    }});

    s.push_back({"save the terrain asset", [this] {
        const auto raw = c_.editor.Serialize();
        const auto packed = Pack(raw);
        const auto file = c_.output.getChildFile(juce::String(demoTerrainName) + ".terrain");
        const bool ok = file.replaceWithData(packed.getData(), packed.getSize());
        std::vector<std::uint8_t> back;
        std::string error;
        const bool readable = ok && Unpack(packed, back, error) && back == raw;
        Check(ok && readable, "the terrain packs into an asset and unpacks to the same volume", error);
        facts_->setProperty("terrainAssetBytes", static_cast<juce::int64>(packed.getSize()));
        facts_->setProperty("terrainRawBytes", static_cast<juce::int64>(raw.size()));
        return true;
    }});

    s.push_back({"bake the terrain into the scene", [this] {
        const auto* volume = c_.editor.Volume();
        BakeResult result;
        std::string error;
        const bool ok = volume != nullptr && BakeTerrain(*volume, demoMaterialName, c_.world, result, error);
        Check(ok, "the terrain bakes into scene entities", error);
        if (!ok) { Finish(); return true; }
        // Independent counts: mesh every chunk again and compare with what the scene holds.
        std::size_t expectedTriangles = 0, expectedMeshed = 0, entities = 0, surfaces = 0, colliders = 0, sceneTriangles = 0;
        std::vector<float> values;
        std::vector<std::uint16_t> materials;
        for (const auto& coord : volume->AllChunks()) {
            engine::FieldChunk chunk;
            engine::FieldMesh mesh;
            std::string meshError;
            if (volume->ExtractChunk(coord, 0, values, materials, chunk) && engine::MeshScalarField(chunk, mesh, meshError) && !mesh.indices.empty()) {
                expectedTriangles += mesh.indices.size() / 3;
                ++expectedMeshed;
            }
        }
        {
            std::lock_guard lock(c_.world.RegistryMutex());
            auto& registry = c_.world.Registry();
            engine::TerrainChunkCoord ignored;
            for (const auto entity : registry.view<scene::InstanceId>()) {
                if (!ParseBakedChunkId(registry.get<scene::InstanceId>(entity).value.toStdString(), ignored)) continue;
                ++entities;
                if (const auto* surface = registry.try_get<scene::GeneratedSurface>(entity); surface && surface->data) {
                    ++surfaces;
                    sceneTriangles += surface->data->indices.size() / 3;
                }
                if (const auto* collider = registry.try_get<scene::GeneratedCollider>(entity); collider && collider->data) ++colliders;
            }
        }
        Check(entities == volume->AllChunks().size() && entities == result.chunks, "one scene entity per chunk of the volume", juce::String(static_cast<int>(entities)) + " entities");
        Check(surfaces == expectedMeshed && colliders == expectedMeshed && sceneTriangles == expectedTriangles,
              "the baked surfaces and colliders equal an independent meshing of the volume",
              juce::String(static_cast<int>(sceneTriangles)) + " triangles in the scene, " + juce::String(static_cast<int>(expectedTriangles)) + " from the volume");
        facts_->setProperty("bake", Object({{"chunks", static_cast<int>(result.chunks)},
                                            {"meshedChunks", static_cast<int>(result.meshedChunks)},
                                            {"surfaceTriangles", static_cast<juce::int64>(result.surfaceTriangles)},
                                            {"collisionTriangles", static_cast<juce::int64>(result.collisionTriangles)},
                                            {"millis", result.millis}}));
        // The tool's own chunk entities would draw the same ground twice: the baked scene is the content now.
        c_.editor.Clear();
        c_.viewport.SetFarPlane(400.0f);
        return true;
    }});
    s.push_back({"view the baked scene", [this, overview] { overview(); return WaitFrames(14); }});
    s.push_back({"capture the baked scene", [this] { return Capture("04_baked_scene_in_editor"); }});

    s.push_back({"write the baked scene and check its round trip", [this] {
        auto document = scene::EngineSceneSerializer::serializeScene(c_.world);
        // Only the baked chunks belong to this fragment.
        auto entities = document.getChildWithName("Entities");
        for (int i = entities.getNumChildren() - 1; i >= 0; --i) {
            engine::TerrainChunkCoord ignored;
            if (!ParseBakedChunkId(entities.getChild(i).getProperty("instanceId").toString().toStdString(), ignored)) entities.removeChild(i, nullptr);
        }
        const auto file = c_.output.getChildFile("baked-terrain-scene.xml");
        const bool written = file.replaceWithText(document.toXmlString());
        engine::World fresh;
        const bool restored = written && scene::EngineSceneSerializer::restoreScene(fresh, juce::ValueTree::fromXml(file.loadFileAsString()));
        std::size_t surfaces = 0, colliders = 0;
        if (restored) {
            std::lock_guard lock(fresh.RegistryMutex());
            auto& registry = fresh.Registry();
            for (const auto entity : registry.view<scene::GeneratedSurface>())
                if (registry.get<scene::GeneratedSurface>(entity).data) ++surfaces;
            colliders = registry.view<scene::GeneratedCollider>().size();
        }
        const auto expected = static_cast<std::size_t>(static_cast<int>(facts_->getProperty("bake")["meshedChunks"]));
        Check(restored && surfaces == expected && colliders == expected, "the baked scene file loads back with every surface and collider",
              juce::String(static_cast<int>(surfaces)) + " surfaces, " + juce::String(static_cast<int>(colliders)) + " colliders");
        facts_->setProperty("sceneBytes", static_cast<juce::int64>(file.getSize()));
        return true;
    }});
}

void TerrainDemo::Finish()
{
    if (finishedCalled_) return;
    finishedCalled_ = true;
    stopTimer();
    juce::Array<juce::var> files;
    for (const auto& name : captures_) files.add(name);
    const auto report = Object({{"ok", allOk_},
                                {"checks", checks_},
                                {"captures", juce::var(files)},
                                {"facts", juce::var(facts_.get())},
                                {"terrainName", demoTerrainName},
                                {"materialName", demoMaterialName}});
    c_.output.getChildFile("demo.json").replaceWithText(juce::JSON::toString(report));
    if (c_.finished) juce::MessageManager::callAsync([done = c_.finished, ok = allOk_] { done(ok); });
}

void TerrainDemo::timerCallback()
{
    if (step_ >= steps_.size()) { Finish(); return; }
    if (Now() - stepStarted_ > stepTimeoutSeconds) {
        Check(false, "step timed out: " + steps_[step_].first);
        Finish();
        return;
    }
    if (steps_[step_].second()) {
        ++step_;
        waited_ = 0;
        stepStarted_ = Now();
    }
}
} // namespace ce::terrain
