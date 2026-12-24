#include "Gameplay/VegetationWorld.h"
#include "Physics/PhysicsComponents.h"
#include "Physics/PhysicsWorld.h"
#include "engine/core_components.h"
#include "engine/world.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#endif

// Vegetation instance identity, authoritative state, replication, persistence, and the bounded collision pool's physics
// (docs/VEGETATION.md). The session-level wiring (collision pool selection, FRust functions, checkpoints) is exercised by the
// gameplay fixture; everything it is built from is checked here.
namespace {
void Fail(const char* message) {
    std::fprintf(stderr, "VegetationSmoke failure: %s\n", message);
    std::exit(1);
}
#define CHECK(condition, message) do { if (!(condition)) Fail(message); } while (false)

std::size_t WorkingSetBytes() {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS counters{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters))) return counters.WorkingSetSize;
#endif
    return 0;
}

using ce::gameplay::VegetationWorld;
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    // --- Identity: the same settings scatter the same copies, numbered the same; the fingerprint follows what shapes them. ---
    ce::render::VegetationSettings settings;
    settings.count = 1000;
    settings.seed = 42;
    const auto first = ce::render::ScatterVegetation(settings);
    const auto again = ce::render::ScatterVegetation(settings);
    CHECK(first.size() == 1000 && again.size() == 1000, "scatter size");
    for (std::size_t i = 0; i < first.size(); ++i) {
        CHECK(first[i].index == i, "scatter index is the position in the scatter");
        CHECK(first[i].x == again[i].x && first[i].z == again[i].z && first[i].yaw == again[i].yaw && first[i].scale == again[i].scale, "scatter is deterministic");
    }
    const auto fingerprint = ce::gameplay::VegetationFingerprint(settings);
    auto windy = settings; windy.windStrength = 5.0f; windy.lodDistance = 3.0f;
    CHECK(ce::gameplay::VegetationFingerprint(windy) == fingerprint, "wind and LOD do not change identity");
    for (int variant = 0; variant < 5; ++variant) {
        auto changed = settings;
        switch (variant) {
            case 0: changed.seed = 43; break;
            case 1: changed.count = 999; break;
            case 2: changed.sizeX = 21.0f; break;
            case 3: changed.minScale = 0.7f; break;
            default: changed.randomYaw = false; break;
        }
        CHECK(ce::gameplay::VegetationFingerprint(changed) != fingerprint, "a scatter-shaping setting changes identity");
    }

    // --- State: idempotent, atomic per call, refused outside the scatter. ---
    VegetationWorld server;
    const juce::String forest = "forest-1";
    CHECK(server.Set(forest, 5, 1) == VegetationWorld::Result::refused, "setting state before the scatter is declared is refused");
    CHECK(server.Declare(forest, fingerprint, 1000), "declare");
    CHECK(server.Set(forest, 5, 1) == VegetationWorld::Result::changed, "first fell changes");
    CHECK(server.Set(forest, 5, 1) == VegetationWorld::Result::unchanged, "a second fell of the same copy changes nothing (no double yield)");
    CHECK(server.Set(forest, 5, 2) == VegetationWorld::Result::changed, "a different state changes");
    CHECK(server.State(forest, 5) == 2 && server.State(forest, 6) == 0, "state reads back");
    CHECK(server.Set(forest, 1000, 1) == VegetationWorld::Result::refused, "an index outside the scatter is refused");
    CHECK(server.Set(forest, 5, 0) == VegetationWorld::Result::changed && server.Modified(forest) == 0, "back to intact frees the entry");
    CHECK(server.Set(forest, 7, 1) == VegetationWorld::Result::changed && server.Set(forest, 9, 3) == VegetationWorld::Result::changed, "more changes");

    std::puts("identity ok");
    std::puts("section Persistence");
    // --- Persistence: document round trip, kept for the same scatter, dropped for another. ---
    const auto document = server.Document(forest);
    CHECK(!document.isVoid(), "a forest with changes has a document");
    VegetationWorld restored;
    juce::String error;
    if (!restored.Load(forest, juce::JSON::parse(juce::JSON::toString(document)), error)) { std::fprintf(stderr, "load error: %s | %s\n", error.toRawUTF8(), juce::JSON::toString(document).toRawUTF8()); }
    CHECK(restored.Load(forest, juce::JSON::parse(juce::JSON::toString(document)), error), "document loads");
    CHECK(restored.Declare(forest, fingerprint, 1000), "declare after load");
    CHECK(restored.State(forest, 7) == 1 && restored.State(forest, 9) == 3 && restored.Modified(forest) == 2, "state survives a restart");
    VegetationWorld other;
    CHECK(other.Load(forest, document, error), "document loads again");
    auto reseeded = settings; reseeded.seed = 99;
    CHECK(other.Declare(forest, ce::gameplay::VegetationFingerprint(reseeded), 1000), "declare a changed scatter");
    CHECK(other.Modified(forest) == 0 && other.Dropped() == 2, "state recorded for another scatter is dropped, not misapplied");
    VegetationWorld bad;
    CHECK(!bad.Load(forest, juce::JSON::parse("{\"fingerprint\":\"zz\",\"count\":5,\"states\":\"\"}"), error), "a malformed fingerprint is refused");
    CHECK(!bad.Load(forest, juce::JSON::parse("{\"fingerprint\":\"0000000000000001\",\"count\":5,\"states\":\"9:1,\"}"), error), "an index beyond the count is refused");
    CHECK(!bad.Load(forest, juce::JSON::parse("{\"fingerprint\":\"0000000000000001\",\"count\":5,\"states\":\"1:300,\"}"), error), "a state beyond a byte is refused");

    std::puts("section Replication");
    // --- Replication: a delta from a known revision, everything from none, everything once the log no longer reaches back. ---
    VegetationWorld client;
    const auto apply = [&](const VegetationWorld& from, std::uint64_t revision) {
        const auto delta = from.Since(forest, revision);
        if (!delta) return revision;
        for (const auto& piece : VegetationWorld::ToWire(*delta)) {
            const auto wire = VegetationWorld::FromWire(juce::JSON::parse(juce::JSON::toString(piece)));
            CHECK(wire.has_value(), "wire round trip");
            CHECK(client.Apply(*wire), "client applies");
        }
        return delta->revision;
    };
    auto sent = apply(server, 0);
    CHECK(client.Entries(forest) == server.Entries(forest), "a new client is sent everything");
    CHECK(!server.Since(forest, sent).has_value(), "a current client is sent nothing");
    server.Set(forest, 11, 1);
    server.Set(forest, 7, 0);
    const auto partial = server.Since(forest, sent);
    CHECK(partial && !partial->full && partial->changes.size() == 2, "a client one step behind gets two changes, not everything");
    sent = apply(server, sent);
    CHECK(client.Entries(forest) == server.Entries(forest), "the delta brings the client level (including a copy back to intact)");
    // Overflow the change log: a client left behind is sent everything instead.
    const auto stale = sent;
    for (std::uint32_t i = 0; i < 700; ++i) server.Set(forest, 100 + i % 300, static_cast<std::uint8_t>(1 + (i / 300) % 3));
    CHECK(server.LogSize(forest) <= ce::gameplay::vegetationChangeLog, "the change log is bounded");
    const auto behind = server.Since(forest, stale);
    CHECK(behind && behind->full, "a client too far behind is resynchronized in full");
    sent = apply(server, stale);
    CHECK(client.Entries(forest) == server.Entries(forest), "full resynchronization levels the client");
    // A large state splits into several messages that together replace it.
    VegetationWorld big;
    big.Declare("big", 77, 20000);
    for (std::uint32_t i = 0; i < 20000; ++i) big.Set("big", i, 1);
    const auto everything = big.Since("big", 0);
    const auto pieces = VegetationWorld::ToWire(*everything);
    CHECK(pieces.size() == (20000 + ce::gameplay::vegetationChangesPerMessage - 1) / ce::gameplay::vegetationChangesPerMessage, "a large state is split into pieces");
    VegetationWorld mirror;
    for (std::size_t i = 0; i < pieces.size(); ++i) {
        CHECK(static_cast<bool>(pieces[i]["full"]) == (i == 0), "only the first piece replaces");
        CHECK(juce::JSON::toString(pieces[i]).length() < 64 * 1024, "a piece fits a packet");
        const auto wire = VegetationWorld::FromWire(pieces[i]);
        CHECK(wire && mirror.Apply(*wire), "pieces apply");
    }
    CHECK(mirror.Modified("big") == 20000, "the mirror holds every change");
    CHECK(!VegetationWorld::FromWire(juce::JSON::parse("{\"entity\":\"x\",\"fingerprint\":\"1\",\"count\":5,\"revision\":1,\"full\":true,\"changes\":[1]}")).has_value(), "an odd change list is malformed");
    CHECK(!VegetationWorld::FromWire(juce::JSON::parse("{\"entity\":\"x\",\"fingerprint\":\"1\",\"count\":5,\"revision\":1,\"full\":true,\"changes\":[1,999]}")).has_value(), "a state beyond a byte is malformed");
    {
        auto hostile = VegetationWorld::FromWire(juce::JSON::parse("{\"entity\":\"x\",\"fingerprint\":\"1\",\"count\":5,\"revision\":1,\"full\":true,\"changes\":[7,1]}"));
        VegetationWorld victim;
        CHECK(hostile && !victim.Apply(*hostile), "a change outside the scatter is refused by the client");
    }

    std::puts("section Bounded memory");
    // --- Bounded memory: no sequence of changes grows the state or the log past its limits. ---
    {
        VegetationWorld stress;
        stress.Declare("a", 1, 20000);
        std::mt19937 random(7);
        for (int i = 0; i < 2000000; ++i)
            stress.Set("a", random() % 20000, static_cast<std::uint8_t>(random() % 4));
        CHECK(stress.Modified("a") <= ce::gameplay::maximumModifiedPerEntity, "modified copies are bounded by the scatter");
        CHECK(stress.LogSize("a") <= ce::gameplay::vegetationChangeLog, "log bounded under churn");
        // The world-wide cap: entities cannot collectively exceed it, and refusals are counted, not crashed on.
        VegetationWorld wide;
        std::size_t declared = 0;
        for (int e = 0; e < 300; ++e) declared += wide.Declare("e" + juce::String(e), 1 + e, 20000) ? 1 : 0;
        CHECK(declared == ce::gameplay::maximumVegetationEntities, "entities are capped");
        for (int e = 0; e < 40; ++e)
            for (std::uint32_t i = 0; i < 20000; ++i) wide.Set("e" + juce::String(e), i, 1);
        CHECK(wide.TotalModified() == ce::gameplay::maximumModifiedInWorld, "world-wide modified copies are capped");
        CHECK(wide.Refused() > 0, "refusals are counted");
        const auto before = WorkingSetBytes();
        for (int round = 0; round < 20; ++round) {
            for (int e = 0; e < 14; ++e)
                for (std::uint32_t i = 0; i < 20000; ++i) wide.Set("e" + juce::String(e), i, static_cast<std::uint8_t>(1 + round % 3));
            (void)wide.Snapshot();
        }
        const auto after = WorkingSetBytes();
        std::printf("modified=%zu working set %zu -> %zu KiB\n", wide.TotalModified(), before / 1024, after / 1024);
        CHECK(before == 0 || after < before + 64u * 1024u * 1024u, "repeated churn at the cap does not grow memory");
    }

    std::puts("section Collision proxies");
    // --- Collision proxies: block a walking character, vanish when removed, and the pool recycles without growth. ---
    {
        ce::engine::World world;
        ce::physics::PhysicsWorld physics;
        physics.AttachToWorld(world);
        const auto ground = world.Registry().create();
        world.Registry().emplace<ce::engine::Transform>(ground).position = { 0.0f, -1.0f, 2.0f };
        auto& body = world.Registry().emplace<ce::physics::RigidBodyComponent>(ground);
        body.motionType = ce::physics::MotionType::Static;
        auto& collider = world.Registry().emplace<ce::physics::ColliderComponent>(ground);
        collider.shape = ce::physics::ColliderShapeKind::Box;
        collider.halfExtentX = 20.0f; collider.halfExtentY = 1.0f; collider.halfExtentZ = 20.0f;
        const auto handle = physics.AddStaticCylinder({ 0.0f, 0.0f, 3.0f }, 0.5f, 4.0f);
        CHECK(handle != 0 && physics.StaticCylinderCount() == 1, "a cylinder is added");
        CHECK(physics.AddStaticCylinder({ NAN, 0.0f, 0.0f }, 0.5f, 4.0f) == 0, "a non-finite cylinder is refused");
        CHECK(physics.AddStaticCylinder({ 0.0f, 0.0f, 0.0f }, 0.0f, 4.0f) == 0, "a zero radius is refused");

        const auto character = world.Registry().create();
        world.Registry().emplace<ce::engine::Transform>(character).position = { 0.0f, 1.0f, 0.0f };
        CHECK(physics.CreateCharacter(world, static_cast<std::int64_t>(entt::to_integral(character)), 0.3f, 0.9f), "character");
        for (int i = 0; i < 240; ++i) {
            physics.Advance(world, 1.0f / 30.0f);
            physics.UpdateCharacter(world, static_cast<std::int64_t>(entt::to_integral(character)), 0.0f, 2.0f, 0.0f, 1.0f / 30.0f);
        }
        const auto blocked = world.Registry().get<ce::engine::Transform>(character).position.z;
        CHECK(blocked < 2.6f, "the character is stopped by the trunk");
        CHECK(physics.RemoveStaticCylinder(handle) && physics.StaticCylinderCount() == 0 && !physics.RemoveStaticCylinder(handle), "removed once");
        for (int i = 0; i < 240; ++i) {
            
            physics.Advance(world, 1.0f / 30.0f);
            
            physics.UpdateCharacter(world, static_cast<std::int64_t>(entt::to_integral(character)), 0.0f, 2.0f, 0.0f, 1.0f / 30.0f);
        }
        CHECK(world.Registry().get<ce::engine::Transform>(character).position.z > 3.5f, "the character walks through where the tree stood");

        // Recycle the pool 200 times, 1000 trunks each: the body count never exceeds the pool and memory does not grow.
        std::vector<ce::physics::PhysicsWorld::StaticCylinderHandle> pool;
        const auto before = WorkingSetBytes();
        std::size_t peak = 0;
        for (int cycle = 0; cycle < 200; ++cycle) {
            for (int i = 0; i < 1000; ++i) {
                const auto added = physics.AddStaticCylinder({ static_cast<float>(i % 40), 0.0f, static_cast<float>(i / 40) + 10.0f }, 0.3f, 3.0f);
                CHECK(added != 0, "the pool fits in the world");
                pool.push_back(added);
                if (i % 250 == 249) physics.Advance(world, 1.0f / 30.0f);   // the session adds at most 256 a tick and steps every tick
            }
            peak = (std::max)(peak, physics.StaticCylinderCount());
            for (const auto id : pool) CHECK(physics.RemoveStaticCylinder(id), "pooled body removed");
            pool.clear();
            physics.Advance(world, 1.0f / 30.0f);
        }
        const auto after = WorkingSetBytes();
        CHECK(physics.StaticCylinderCount() == 0 && peak == 1000, "the pool is exactly as large as asked, then empty");
        std::printf("pool peak %zu bodies of %zu; working set %zu -> %zu KiB\n", peak, ce::physics::PhysicsWorld::MaximumBodies(), before / 1024, after / 1024);
        CHECK(before == 0 || after < before + 64u * 1024u * 1024u, "recycling bodies does not grow memory");
    }

    std::printf("VegetationSmoke passed.\n");
    return 0;
}
