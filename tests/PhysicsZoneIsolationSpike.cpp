#include <Jolt/Jolt.h>
#include <Jolt/RegisterTypes.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>

#include <cmath>
#include <cstdio>
#include <thread>
#include <vector>

// Feasibility spike for simulation zones (Order 003, capability 10). Several zones share ONE Jolt system. Each zone's local
// space is centred on its own origin, so zones overlap in space; they must not see each other. The mechanism under test:
// the object layer encodes the zone (zone * 2 + moving), the object-layer pair filter only lets same-zone layers collide,
// and every query passes a zone-aware ObjectLayerFilter. Nothing else in Jolt is touched, and no dependency is rebuilt.
namespace {
constexpr JPH::uint maximumZones = 16;
constexpr JPH::ObjectLayer ZoneLayer(JPH::uint zone, bool moving) { return static_cast<JPH::ObjectLayer>(zone * 2 + (moving ? 1 : 0)); }
constexpr JPH::uint ZoneOf(JPH::ObjectLayer layer) { return layer >> 1; }

class BroadPhaseLayers final : public JPH::BroadPhaseLayerInterface {
public:
    JPH::uint GetNumBroadPhaseLayers() const override { return 2; }
    JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer layer) const override { return JPH::BroadPhaseLayer(static_cast<JPH::uint8>(layer & 1)); }
};
class ObjectVsBroadPhase final : public JPH::ObjectVsBroadPhaseLayerFilter {
public:
    bool ShouldCollide(JPH::ObjectLayer, JPH::BroadPhaseLayer) const override { return true; }
};
class ObjectPair final : public JPH::ObjectLayerPairFilter {
public:
    bool ShouldCollide(JPH::ObjectLayer a, JPH::ObjectLayer b) const override { return ZoneOf(a) == ZoneOf(b); }
};
class ZoneFilter final : public JPH::ObjectLayerFilter {
public:
    explicit ZoneFilter(JPH::uint zone) : zone_(zone) {}
    bool ShouldCollide(JPH::ObjectLayer layer) const override { return ZoneOf(layer) == zone_; }
private:
    JPH::uint zone_;
};

int failures = 0;
void expect(bool ok, const char* what) { if (!ok) { std::printf("FAIL: %s\n", what); ++failures; } }
bool near(float value, float expected, float tolerance) { return std::fabs(value - expected) <= tolerance; }
} // namespace

int main()
{
    JPH::RegisterDefaultAllocator();
    JPH::Factory::sInstance = new JPH::Factory();
    JPH::RegisterTypes();

    JPH::TempAllocatorImpl tempAllocator(10 * 1024 * 1024);
    JPH::JobSystemThreadPool jobSystem(JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers, std::max(1, static_cast<int>(std::thread::hardware_concurrency()) - 1));
    BroadPhaseLayers broadPhaseLayers;
    ObjectVsBroadPhase objectVsBroadPhase;
    ObjectPair objectPair;
    JPH::PhysicsSystem system;
    system.Init(1024, 0, 1024, 1024, broadPhaseLayers, objectVsBroadPhase, objectPair);
    system.SetGravity(JPH::Vec3(0, -9.81f, 0));
    auto& bodies = system.GetBodyInterface();

    // Three zones, all centred on the origin of their own local space. Zone z has its floor top at y = -10 z.
    constexpr JPH::uint zones = 3;
    std::vector<JPH::BodyID> spheres, samePlace;
    for (JPH::uint zone = 0; zone < zones; ++zone) {
        const float top = -10.0f * static_cast<float>(zone);
        bodies.CreateAndAddBody(JPH::BodyCreationSettings(new JPH::BoxShape(JPH::Vec3(50, 1, 50)), JPH::RVec3(0, top - 1.0f, 0), JPH::Quat::sIdentity(),
                                                          JPH::EMotionType::Static, ZoneLayer(zone, false)), JPH::EActivation::DontActivate);
        // A sphere dropped from the same local position in every zone, and a second one in the identical place as the first
        // within its own zone is not needed: the point is that the zones' spheres overlap each other exactly.
        spheres.push_back(bodies.CreateAndAddBody(JPH::BodyCreationSettings(new JPH::SphereShape(0.5f), JPH::RVec3(0, 5, 0), JPH::Quat::sIdentity(),
                                                                            JPH::EMotionType::Dynamic, ZoneLayer(zone, true)), JPH::EActivation::Activate));
    }
    system.OptimizeBroadPhase();

    // Characters: one per zone, starting at the same local place.
    JPH::RefConst<JPH::Shape> capsule = new JPH::CapsuleShape(0.6f, 0.3f);
    JPH::RefConst<JPH::Shape> offsetCapsule = JPH::RotatedTranslatedShapeSettings(JPH::Vec3(0, 0.9f, 0), JPH::Quat::sIdentity(), capsule).Create().Get();
    std::vector<JPH::Ref<JPH::CharacterVirtual>> characters;
    for (JPH::uint zone = 0; zone < zones; ++zone) {
        JPH::CharacterVirtualSettings settings;
        settings.mShape = offsetCapsule;
        settings.mInnerBodyLayer = ZoneLayer(zone, true);
        settings.mInnerBodyShape = nullptr;
        characters.push_back(new JPH::CharacterVirtual(&settings, JPH::RVec3(3, 5, 3), JPH::Quat::sIdentity(), 0, &system));
    }

    const float step = 1.0f / 60.0f;
    for (int i = 0; i < 360; ++i) {
        system.Update(step, 1, &tempAllocator, &jobSystem);
        for (JPH::uint zone = 0; zone < zones; ++zone) {
            auto& character = *characters[zone];
            const ZoneFilter filter(zone);
            const JPH::Vec3 gravity(0, -9.81f, 0);
            character.SetLinearVelocity(character.IsSupported() ? character.GetGroundVelocity() + step * gravity
                                                                : JPH::Vec3(0, character.GetLinearVelocity().GetY(), 0) + step * gravity);
            JPH::CharacterVirtual::ExtendedUpdateSettings update;
            character.ExtendedUpdate(step, gravity, update, JPH::BroadPhaseLayerFilter{}, filter, JPH::BodyFilter{}, JPH::ShapeFilter{}, tempAllocator);
        }
    }

    // 1. Rigid bodies: each sphere rests on its own zone's floor and nothing else, though all three started in one place.
    for (JPH::uint zone = 0; zone < zones; ++zone) {
        const auto position = bodies.GetPosition(spheres[zone]);
        const float rest = -10.0f * static_cast<float>(zone) + 0.5f;
        std::printf("zone %u sphere at %.3f %.3f %.3f (expected y %.2f)\n", zone, position.GetX(), position.GetY(), position.GetZ(), rest);
        expect(near(position.GetY(), rest, 0.05f), "a sphere rests on its own zone's floor");
        expect(near(position.GetX(), 0.0f, 1e-3f) && near(position.GetZ(), 0.0f, 1e-3f), "overlapping spheres of other zones push nothing sideways");
    }

    // 2. Characters: each stands on its own zone's floor.
    for (JPH::uint zone = 0; zone < zones; ++zone) {
        const auto position = characters[zone]->GetPosition();
        const float floor = -10.0f * static_cast<float>(zone);
        std::printf("zone %u character at y %.3f supported=%d (floor %.1f)\n", zone, position.GetY(), characters[zone]->IsSupported() ? 1 : 0, floor);
        expect(characters[zone]->IsSupported() && near(position.GetY(), floor, 0.1f), "a character stands on its own zone's floor");
    }

    // 3. Ray casts: a ray reaches only its zone's floor.
    for (JPH::uint zone = 0; zone < zones; ++zone) {
        const ZoneFilter filter(zone);
        JPH::RRayCast ray(JPH::RVec3(8, 20, 8), JPH::Vec3(0, -100, 0));
        JPH::RayCastResult hit;
        const bool found = system.GetNarrowPhaseQuery().CastRay(ray, hit, JPH::BroadPhaseLayerFilter{}, filter);
        const float y = found ? 20.0f - 100.0f * hit.mFraction : 1e9f;
        expect(found && near(y, -10.0f * static_cast<float>(zone), 0.01f), "a ray sees only its zone's floor");
    }

    // 4. Overlap queries: a sphere query at the top of zone 1's floor sees zone 1 things and none of zone 0's.
    {
        JPH::SphereShape query(1.0f);
        JPH::CollideShapeSettings settings;
        for (JPH::uint zone = 0; zone < zones; ++zone) {
            const ZoneFilter filter(zone);
            JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> collector;
            const float top = -10.0f * static_cast<float>(zone);
            system.GetNarrowPhaseQuery().CollideShape(&query, JPH::Vec3::sReplicate(1.0f), JPH::RMat44::sTranslation(JPH::RVec3(8, top + 0.5f, 8)),
                                                      settings, JPH::RVec3::sZero(), collector, JPH::BroadPhaseLayerFilter{}, filter);
            expect(collector.mHits.size() == 1, "an overlap query meets exactly its own zone's floor");
        }
    }

    // 5. Control: the zone 0 floor is visible to an unfiltered query and to zone 0's filter, and invisible to zone 1's.
    {
        JPH::SphereShape query(1.0f);
        JPH::CollideShapeSettings settings;
        const auto hits = [&](const JPH::ObjectLayerFilter& filter) {
            JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> collector;
            system.GetNarrowPhaseQuery().CollideShape(&query, JPH::Vec3::sReplicate(1.0f), JPH::RMat44::sTranslation(JPH::RVec3(8, 0.5f, 8)),
                                                      settings, JPH::RVec3::sZero(), collector, JPH::BroadPhaseLayerFilter{}, filter);
            return collector.mHits.size();
        };
        expect(hits(JPH::ObjectLayerFilter{}) == 1 && hits(ZoneFilter(0)) == 1 && hits(ZoneFilter(1)) == 0,
               "control: only the zone filter hides another zone's floor");
    }

    for (auto& character : characters) character = nullptr;
    JPH::UnregisterTypes();
    delete JPH::Factory::sInstance;
    JPH::Factory::sInstance = nullptr;
    if (failures == 0) std::printf("Zone isolation on one Jolt system: bodies, characters, rays and overlap queries stay in their zone.\n");
    return failures == 0 ? 0 : 1;
}
