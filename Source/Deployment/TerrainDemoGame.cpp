#include "Deployment/TerrainDemoGame.h"

#include "Material/MaterialAssets.h"
#include "Scene/EngineSceneSerializer.h"
#include "Terrain/TerrainAsset.h"
#include "Terrain/TerrainDemo.h"

#include <cmath>
#include <functional>

namespace ce::deployment
{
namespace
{
using juce::String;

// The script the game runs on the authoritative side (Server and local authority): it loads the baked terrain's volume by name,
// publishes where each player stands and what the ground is there, and serves a client's terrain request. A request carries
// four typed arguments (x, z, radius as numbers; mode as an integer: 0 raise, 1 dig). The script finds the ground itself with
// a ray through the volume (it never trusts a client's height), validates every argument, and edits through the one validated
// path. A request it dislikes it refuses and counts.
constexpr auto script = R"frust(manifest "{\"name\":\"terrain-demo\",\"version\":\"1.0.0\",\"intendedApplications\":[\"creation-engine\"]}";

extern fn engine_terrain_load(name: String, material: String) -> bool;
extern fn engine_terrain_edit(op: i64, x: f64, y: f64, z: f64, radius: f64, strength: f64, material: i64) -> bool;
extern fn engine_terrain_raycast(ox: f64, oy: f64, oz: f64, dx: f64, dy: f64, dz: f64, max_distance: f64) -> f64;
extern fn engine_terrain_height(x: f64, z: f64) -> f64;
extern fn engine_runtime_entity_position(id: String, axis: i64) -> f64;
extern fn engine_gameplay_publish_int(key: String, value: i64) -> bool;
extern fn engine_gameplay_read_int(key: String) -> i64;
extern fn engine_gameplay_write_int(key: String, value: i64) -> bool;
extern fn engine_gameplay_arg_count() -> i64;
extern fn engine_gameplay_arg_kind(index: i64) -> i64;
extern fn engine_gameplay_arg_int(index: i64) -> i64;
extern fn engine_gameplay_arg_float(index: i64) -> f64;

fn millimetres(value: f64) -> i64 = {
    if (value > -1000000.0) { (value * 1000.0) as i64 } else { 0 - 1 }
}

fn load() -> bool = { engine_terrain_load("Cinder Ridge", "M_DemoTerrain") }

pub fn on_world_started(tick: i64) -> i64 = {
    if (load()) { engine_gameplay_publish_int("loaded", 1); 0 } else { engine_gameplay_publish_int("loaded", 0); 1 }
}

pub fn on_tick(tick: i64) -> i64 = {
    if (load()) { engine_gameplay_publish_int("loaded", 1) } else { engine_gameplay_publish_int("loaded", 0) };
    let ax = engine_runtime_entity_position("pilot-a", 0);
    let az = engine_runtime_entity_position("pilot-a", 2);
    engine_gameplay_publish_int("ax", millimetres(ax));
    engine_gameplay_publish_int("ay", millimetres(engine_runtime_entity_position("pilot-a", 1)));
    engine_gameplay_publish_int("az", millimetres(az));
    engine_gameplay_publish_int("ag", millimetres(engine_terrain_height(ax, az)));
    let bx = engine_runtime_entity_position("pilot-b", 0);
    let bz = engine_runtime_entity_position("pilot-b", 2);
    engine_gameplay_publish_int("bx", millimetres(bx));
    engine_gameplay_publish_int("by", millimetres(engine_runtime_entity_position("pilot-b", 1)));
    engine_gameplay_publish_int("bz", millimetres(bz));
    engine_gameplay_publish_int("bg", millimetres(engine_terrain_height(bx, bz)));
    tick
}

fn refuse() -> i64 = {
    let refused = engine_gameplay_read_int("refused") + 1;
    engine_gameplay_write_int("refused", refused);
    engine_gameplay_publish_int("refused", refused);
    0
}

fn modify() -> i64 = {
    let x = engine_gameplay_arg_float(0);
    let z = engine_gameplay_arg_float(1);
    let radius = engine_gameplay_arg_float(2);
    let mode = engine_gameplay_arg_int(3);
    if (radius < 1.0) { refuse() } else {
        if (radius > 12.0) { refuse() } else {
            if (mode < 0) { refuse() } else {
                if (mode > 1) { refuse() } else {
                    let distance = engine_terrain_raycast(x, 60.0, z, 0.0, -1.0, 0.0, 120.0);
                    if (distance < 0.0) { refuse() } else {
                        let y = 60.0 - distance;
                        engine_gameplay_publish_int("ray", millimetres(y));
                        let op = if (mode == 0) { 0 } else { 1 };
                        if (engine_terrain_edit(op, x, y, z, radius, 3.0, 0)) {
                            let edits = engine_gameplay_read_int("edits") + 1;
                            engine_gameplay_write_int("edits", edits);
                            engine_gameplay_publish_int("edits", edits);
                            1
                        } else { refuse() }
                    }
                }
            }
        }
    }
}

pub fn on_gameplay_request(tick: i64) -> i64 = {
    if (engine_gameplay_arg_count() != 4) { refuse() } else {
        if (engine_gameplay_arg_kind(0) != 1) { refuse() } else {
            if (engine_gameplay_arg_kind(1) != 1) { refuse() } else {
                if (engine_gameplay_arg_kind(2) != 1) { refuse() } else {
                    if (engine_gameplay_arg_kind(3) != 0) { refuse() } else { modify() }
                }
            }
        }
    }
}
)frust";

juce::MemoryBlock Png(const std::function<juce::Colour(int, int)>& pixel)
{
    juce::Image image(juce::Image::ARGB, 64, 64, true);
    for (int y = 0; y < 64; ++y)
        for (int x = 0; x < 64; ++x) image.setPixelAt(x, y, pixel(x, y));
    juce::MemoryOutputStream stream;
    juce::PNGImageFormat().writeImageToStream(image, stream);
    return juce::MemoryBlock(stream.getData(), stream.getDataSize());
}

// Deterministic value noise in [0, 1): a hash of the lattice point, so the textures are the same on every build.
float Hash(int x, int y, int seed)
{
    auto h = static_cast<std::uint32_t>(x) * 374761393u + static_cast<std::uint32_t>(y) * 668265263u + static_cast<std::uint32_t>(seed) * 2246822519u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return static_cast<float>((h ^ (h >> 16)) & 0xffffu) / 65536.0f;
}

float Noise(int x, int y, int seed)
{
    const float coarse = Hash(x / 8, y / 8, seed);
    return 0.55f * coarse + 0.45f * Hash(x, y, seed + 1);
}

juce::Colour Layer(int x, int y, int seed, juce::Colour base, float spread)
{
    const float n = (Noise(x, y, seed) - 0.5f) * 2.0f * spread;
    const auto shade = [n](juce::uint8 channel) { return static_cast<juce::uint8>(juce::jlimit(0.0f, 255.0f, static_cast<float>(channel) * (1.0f + n))); };
    return juce::Colour(shade(base.getRed()), shade(base.getGreen()), shade(base.getBlue()));
}

// Layers: 0 rock (steep ground), 1 grass, 2 sand (low ground and the painted valley), 3 snow (high ground), 4 soil (deep).
// The Terrain panel's generation rules choose them by height and slope; the per-vertex blend reaches this triplanar material.
bool AddMaterial(const project::GameDocumentInfo& game, creation::assets::AssetCatalog& catalog, std::map<String, juce::MemoryBlock>& binaries, String& error)
{
    struct Spec { const char* name; juce::Colour colour; float spread; };
    const Spec specs[] = {{"demo-rock", juce::Colour(128, 122, 115), 0.30f}, {"demo-grass", juce::Colour(66, 128, 52), 0.22f},
                          {"demo-sand", juce::Colour(208, 188, 132), 0.12f}, {"demo-snow", juce::Colour(236, 240, 247), 0.06f},
                          {"demo-soil", juce::Colour(104, 74, 50), 0.22f}};
    juce::Array<creation::assets::AssetDependency> dependencies;
    std::string layers;
    int seed = 11;
    for (const auto& spec : specs) {
        creation::assets::AssetDescriptor texture;
        texture.id = spec.name;
        texture.versionId = String(spec.name) + "-1";
        texture.displayName = spec.name;
        texture.kind = creation::assets::AssetKind::texture;
        texture.mediaType = "image/png";
        texture.logicalPath = game.assetRoot() + "textures/" + spec.name + ".png";
        const auto colour = spec.colour;
        const auto spread = spec.spread;
        const auto layerSeed = seed++;
        binaries[texture.logicalPath] = Png([=](int x, int y) { return Layer(x, y, layerSeed, colour, spread); });
        catalog.assets.add(texture);
        dependencies.add({texture.id, texture.versionId});
        layers += (layers.empty() ? "" : ";") + material::MakeAssetReference(texture.versionId.toStdString());
    }
    node_system::NodeTypeRegistry registry;
    material::RegisterMaterialNodes(registry);
    node_system::Graph graph("Material", node_system::GraphTarget::Material);
    auto* triplanar = node_system::AddRegisteredNode(graph, registry, "material.texture.triplanar");
    auto* surface = node_system::AddRegisteredNode(graph, registry, "material.surface.output");
    if (triplanar == nullptr || surface == nullptr) { error = "The demonstration material nodes are not registered."; return false; }
    for (const auto& pin : triplanar->Inputs())
        if (pin.name == "layers") triplanar->FindPin(pin.id)->defaultValue = layers;
    for (const auto& pin : surface->Inputs())
        if (pin.name == "baseColor" && !graph.Connect(triplanar->Id(), triplanar->Outputs().front().id, surface->Id(), pin.id).has_value()) {
            error = "The demonstration material could not be wired.";
            return false;
        }
    creation::assets::AssetDescriptor descriptor;
    descriptor.id = "demo-terrain-material";
    descriptor.versionId = "demo-terrain-material-1";
    descriptor.displayName = terrain::demoMaterialName;
    descriptor.kind = creation::assets::AssetKind::material;
    descriptor.mediaType = material::mediaType;
    descriptor.logicalPath = material::MaterialLogicalPath(game.assetRoot(), terrain::demoMaterialName);
    descriptor.derivationKind = creation::assets::AssetDerivationKind::referential;
    descriptor.dependencies = dependencies;
    binaries[descriptor.logicalPath] = material::EncodeMaterialDocument(terrain::demoMaterialName, graph);
    catalog.assets.add(descriptor);
    return true;
}

// A player slot's character: the entity carries a CharacterInstance bound to the slot, so the server gives it a Jolt capsule
// (radius 0.3 m, half height 0.9 m) that gravity and the baked terrain collision act on. It starts a little above the ground.
juce::String PlayerEntity(int id, const char* instance, const char* name, const char* slot, const juce::var& at)
{
    const auto* p = at.getArray();
    return "<Entity id=\"" + String(id) + "\" instanceId=\"" + instance + "\" name=\"" + name + "\"><Transform posX=\"" + String(static_cast<double>((*p)[0]), 3)
         + "\" posY=\"" + String(static_cast<double>((*p)[1]) + 1.6, 3) + "\" posZ=\"" + String(static_cast<double>((*p)[2]), 3)
         + "\" /><CharacterInstance playerSlotId=\"" + slot + "\" capsuleRadiusMeters=\"0.3\" capsuleHalfHeightMeters=\"0.9\" /></Entity>";
}
} // namespace

const char* TerrainDemoScript() { return script; }

bool AddTerrainDemo(const juce::File& folder, project::GameDocumentInfo& game, creation::assets::AssetCatalog& catalog,
                    std::map<String, String>& blobs, std::map<String, juce::MemoryBlock>& binaries, String& error)
{
    const auto report = juce::JSON::parse(folder.getChildFile("demo.json"));
    const auto terrainFile = folder.getChildFile(String(terrain::demoTerrainName) + ".terrain");
    const auto bakedFile = folder.getChildFile("baked-terrain-scene.xml");
    if (!report.isObject() || !static_cast<bool>(report.getProperty("ok", false))) { error = "The editor's terrain demonstration did not pass: " + folder.getChildFile("demo.json").getFullPathName(); return false; }
    if (!terrainFile.existsAsFile() || !bakedFile.existsAsFile()) { error = "The editor's terrain asset or baked scene is missing from " + folder.getFullPathName() + "."; return false; }
    const auto facts = report.getProperty("facts", {});
    const auto spawnA = facts.getProperty("spawnA", {}), spawnB = facts.getProperty("spawnB", {});
    if (!spawnA.isArray() || !spawnB.isArray() || spawnA.size() != 3 || spawnB.size() != 3) { error = "demo.json has no spawn points."; return false; }

    // The terrain asset: the packed volume the editor saved, under the game's terrain folder, the way the Terrain panel saves it.
    juce::MemoryBlock packed;
    if (!terrainFile.loadFileAsData(packed)) { error = "Could not read the terrain asset."; return false; }
    creation::assets::AssetDescriptor terrainAsset;
    terrainAsset.id = "demo-terrain-volume";
    terrainAsset.versionId = "demo-terrain-volume-1";
    terrainAsset.displayName = terrain::demoTerrainName;
    terrainAsset.kind = creation::assets::AssetKind::binary;
    terrainAsset.mediaType = terrain::mediaType;
    terrainAsset.logicalPath = game.assetRoot() + "terrain/" + terrain::demoTerrainName + ".terrain";
    binaries[terrainAsset.logicalPath] = packed;
    catalog.assets.add(terrainAsset);

    if (!AddMaterial(game, catalog, binaries, error)) return false;

    // The scene: the baked chunks, the two player slots on the spawn pad and the director carrying the Pod.
    engine::World world;
    if (!scene::EngineSceneSerializer::restoreScene(world, juce::ValueTree::fromXml(bakedFile.loadFileAsString()))) { error = "The baked terrain scene could not be read."; return false; }
    const auto* pad = spawnA.getArray();
    const String extra = "<CreationEngineScene><Entities>"
        + PlayerEntity(1, "pilot-a", "Player A", "player-1", spawnA) + PlayerEntity(2, "pilot-b", "Player B", "player-2", spawnB)
        + "<Entity id=\"3\" instanceId=\"terrain-director\" name=\"Terrain director\"><Transform posX=\"64\" posY=\"" + String(static_cast<double>((*pad)[1]), 3)
        + "\" posZ=\"64\" /><Behaviors><Behavior podId=\"terrain-demo\" /></Behaviors></Entity>"
        + "</Entities></CreationEngineScene>";
    if (!scene::EngineSceneSerializer::appendScene(world, juce::ValueTree::fromXml(extra))) { error = "The demonstration entities could not be added to the scene."; return false; }
    blobs[game.scenePath("entry")] = scene::EngineSceneSerializer::serializeScene(world).toXmlString();

    auto behavior = new juce::DynamicObject();
    behavior->setProperty("kind", "behavior");
    behavior->setProperty("authoringMode", "source");
    behavior->setProperty("content", String(script));
    creation::assets::AssetDescriptor pod;
    pod.id = "terrain-demo";
    pod.versionId = "terrain-demo-1";
    pod.displayName = pod.id;
    pod.kind = creation::assets::AssetKind::pod;
    pod.logicalPath = "engine/pods/terrain-demo.json";
    blobs[pod.logicalPath] = juce::JSON::toString(juce::var(behavior), true);
    catalog.assets.add(pod);
    return true;
}
} // namespace ce::deployment
