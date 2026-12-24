#include "WorldSession.h"

#include "Physics/PhysicsWorld.h"
#include "Scene/Components.h"
#include "engine/vr_teleport.h"

namespace ce::gameplay
{
namespace v=engine::vr;
namespace
{
constexpr auto staleTracking=std::chrono::milliseconds(450);
constexpr auto staleInteraction=std::chrono::milliseconds(225);
constexpr float kMaxThrowSpeed=12.0f, kMaxThrowSpin=20.0f;
constexpr auto interactionInterval=std::chrono::milliseconds(120);
std::int64_t Handle(entt::entity entity)
{
    return entity==entt::null ? -1 : static_cast<std::int64_t>(entt::to_integral(entity));
}
entt::entity Find(const entt::registry& registry,const juce::String& id)
{
    const auto view=registry.view<const scene::InstanceId>();
    for (auto handle : view)
        if (view.get<const scene::InstanceId>(handle).value==id) return handle;
    return entt::null;
}
}

bool WorldSession::ReadVrInput(ConnectionId connection,Client& client,Lane lane,const Message& message)
{
    const auto type=Get(message,"type").toString();
    const auto sequence=Integer(Get(message,"seq"),1,INT32_MAX);
    if (type=="vr_pose") {
        v::Tracking tracking;
        if (lane!=Lane::state || !ExactFields(message,{"type","seq","tracking"}) || !sequence
            || !DecodeTracking(Get(message,"tracking"),tracking) || vr_.presentation==v::Presentation::desktop) {
            ++rejected_;
            // Hands beyond arm's length of the head, or tracking sent to a desktop world, cannot come from a real headset.
            Flag(client,vr_.presentation==v::Presentation::desktop ? "vr_not_enabled" : "vr_tracking_invalid",10);
            return true;
        }
        if (*sequence>client.trackingSeq) {
            client.tracking=tracking;
            client.trackingSeq=*sequence;
            client.trackingAt=Clock::now();
            if (!tracking.headValid) client.held={};
        }
        return true;
    }
    if (type!="vr_request") return false;
    const auto kind=ParseVrCommand(Get(message,"action").toString());
    const auto hand=Integer(Get(message,"hand"),0,1);
    v::Tracking tracking;
    if (lane!=Lane::control || !ExactFields(message,{"type","action","seq","hand","name","tracking"}) || !sequence || !hand ||
        !kind || !DecodeTracking(Get(message,"tracking"),tracking)) {
        ++rejected_;
        Flag(client,"vr_request_invalid",10);
        return true;
    }
    if (*sequence<=client.vrSequence) return true;
    client.vrSequence=*sequence;
    if (client.vrRequests.size()>=maximumRequestsPerTick) {
        ++rejected_;
        Flag(client,"vr_request_flood",5);
        Send(connection,Lane::control,Object({{"type","vr_result"},{"seq",static_cast<juce::int64>(*sequence)},{"ok",false},{"target",""}}));
    } else client.vrRequests.push_back({*kind,static_cast<int>(*hand),Get(message,"name").toString().substring(0,32),*sequence,tracking,Clock::now()});
    return true;
}

bool WorldSession::SubmitLocalTracking(const v::Tracking& tracking)
{
    const auto local=clients_.find(0);
    v::Tracking validated;
    if (local==clients_.end() || vr_.presentation==v::Presentation::desktop
        || !DecodeTracking(EncodeTracking(tracking),validated)) return false;
    local->second.tracking=validated;
    local->second.trackingAt=Clock::now();
    if (!tracking.headValid) local->second.held={};
    return true;
}

bool WorldSession::SubmitLocalVrRequest(v::Command command,int hand,const juce::String& name)
{
    const auto local=clients_.find(0);
    if (local==clients_.end() || hand<0 || hand>1 || local->second.vrRequests.size()>=maximumRequestsPerTick) return false;
    auto& client=local->second;
    client.vrRequests.push_back({command,hand,name,++client.vrSequence,client.tracking,Clock::now()});
    return true;
}

// A hold that changes from two hands to one: the remaining hand's grip offset is taken from where the object is now.
void WorldSession::RebaseHold(Client& client,std::size_t hand,const juce::String& target)
{
    const auto grip=client.tracking.grip[hand] ? client.tracking.grip[hand] : client.tracking.aim[hand];
    const auto player=players_.find(client.identity.playerId);
    if (!grip || player==players_.end()) return;
    const auto anchor=PlayerAnchor(player->second.entityId);
    if (!anchor) return;
    engine::Vec3 object;
    std::int64_t handle=-1;
    {
        std::lock_guard lock(world_.RegistryMutex());
        const auto& registry=world_.Registry();
        const auto found=Find(registry,target);
        if (found==entt::null) return;
        const auto* transform=registry.try_get<engine::Transform>(found);
        if (!transform) return;
        handle=Handle(found);
        object=transform->position;
    }
    const auto q=grip->orientation;
    const v::Quaternion inverse{-q.x,-q.y,-q.z,q.w};
    client.gripOffset[hand]=v::Rotate(inverse,v::Subtract(object,v::Add(*anchor,grip->position)));
    float bodyRotation[4]{0,0,0,1};
    if (physics_.GetBodyRotation(world_,handle,bodyRotation)) {
        const auto relative=v::Multiply(inverse,{bodyRotation[0],bodyRotation[1],bodyRotation[2],bodyRotation[3]});
        client.gripRotation[hand]={relative.x,relative.y,relative.z,relative.w};
    }
}

// A released body leaves the hand with the hand's own motion: v = v_hand + omega x r, where r runs from the hand to the body.
// Both are bounded (a tracking glitch must not launch an object), and stale tracking throws nothing.
void WorldSession::ThrowReleased(Client& client,std::size_t hand,const juce::String& target,const engine::vr::Tracking& request)
{
    const auto& tracking=request.headValid ? request : client.tracking;
    const auto motion=tracking.motion[hand];
    const auto grip=tracking.grip[hand] ? tracking.grip[hand] : tracking.aim[hand];
    const auto player=players_.find(client.identity.playerId);
    if (!motion || !grip || player==players_.end() || Clock::now()-client.trackingAt>=staleTracking) return;
    const auto anchor=PlayerAnchor(player->second.entityId);
    if (!anchor) return;
    std::int64_t handle=-1;
    engine::Vec3 object;
    {
        std::lock_guard lock(world_.RegistryMutex());
        const auto& registry=world_.Registry();
        const auto found=Find(registry,target);
        if (found==entt::null) return;
        const auto* body=registry.try_get<physics::RigidBodyComponent>(found);
        const auto* transform=registry.try_get<engine::Transform>(found);
        if (!body || !transform || body->motionType!=physics::MotionType::Dynamic) return;
        handle=Handle(found);
        object=transform->position;
    }
    const auto handPosition=v::Add(*anchor,grip->position);
    const auto offset=v::Subtract(object,handPosition);
    const auto clamped=[](engine::Vec3 value,float limit) {
        const auto length=v::Length(value);
        return std::isfinite(length) ? (length>limit ? v::Scale(value,limit/length) : value) : engine::Vec3{};
    };
    const auto linear=clamped(v::Add(motion->linear,v::Cross(motion->angular,offset)),kMaxThrowSpeed);
    const auto angular=clamped(motion->angular,kMaxThrowSpin);
    physics_.SetLinearVelocity(world_,handle,linear.x,linear.y,linear.z);
    physics_.SetAngularVelocity(world_,handle,angular.x,angular.y,angular.z);
}

bool WorldSession::ApplyVrRequest(Client& client,const VrRequest& request,juce::String& target)
{
    if (vr_.presentation==v::Presentation::desktop || !client.identity.mayRequest) return false;
    const auto hand=static_cast<std::size_t>(request.hand);
    auto& held=client.held[hand];
    auto& selected=client.selected[hand];
    const auto& player=players_.at(client.identity.playerId);
    if (request.command==v::Command::release) {
        target=std::exchange(held,{});
        if (target.isEmpty()) return false;
        if (client.held[1-hand]==target) {
            // One hand lets go of a two-handed hold: the other keeps the object, now carrying it alone.
            client.twoHanded=false;
            RebaseHold(client,1-hand,target);
            return true;
        }
        client.twoHanded=false;
        ThrowReleased(client,hand,target,request.tracking);
        Dispatch("on_gameplay_request",client.identity.playerId,target,"vr.release",target);
        return true;
    }
    const auto now=Clock::now();
    if (!request.tracking.headValid || now-request.received>=staleInteraction
        || now-client.lastVrAction<interactionInterval) return false;
    if (request.command==v::Command::action) {
        // Only an action the game declared reaches its script; the script decides what it means. Rate-limited with the
        // other VR requests above.
        const auto declared=std::any_of(vr_.actions.begin(),vr_.actions.end(),[&](const auto& binding){return request.name==juce::String(binding.name);});
        if (!declared) return false;
        client.lastVrAction=now;
        target=held.isNotEmpty() ? held : selected;
        const Arguments args{Argument::Number(request.hand)};
        Dispatch("on_gameplay_request",client.identity.playerId,target,"vr.action."+request.name,target,&args);
        return true;
    }
    const auto& aim=request.tracking.aim[static_cast<std::size_t>(request.hand)];
    const auto anchor=PlayerAnchor(player.entityId);
    if (!aim || !anchor || (request.command==v::Command::teleport && (!client.identity.mayMove || !vr_.teleportEnabled)))
        return false;
    client.lastVrAction=now;
    std::int64_t playerHandle;
    {
        std::lock_guard lock(world_.RegistryMutex());
        playerHandle=Handle(Find(world_.Registry(),player.entityId));
    }
    if (playerHandle<0) return false;
    auto from=v::Add(*anchor,aim->position);
    auto dir=v::Unit(v::Rotate(aim->orientation,{0,0,-1}));
    const auto distance=request.command==v::Command::teleport ? vr_.travel : std::min(vr_.reach,policy_.requestDistance);
    physics::RaycastHit hit;
    if (request.command==v::Command::teleport) {
        // The teleport path is the ballistic arc the client previewed (engine/vr_teleport.h); the first segment that hits
        // something is the landing. `from` and `dir` become that segment so the landing is from+dir*distance as before.
        const auto arc=v::TeleportArc(from,dir);
        for (std::size_t i=0;i+1<arc.size();++i) {
            const auto segment=v::Subtract(arc[i+1],arc[i]);
            const auto length=v::Length(segment);
            if (length<=0.0001f) continue;
            const auto direction=v::Scale(segment,1.0f/length);
            auto candidate=physics_.CastRay(arc[i].x,arc[i].y,arc[i].z,direction.x,direction.y,direction.z,length,&world_,playerHandle);
            if (candidate.hit) { hit=candidate; from=arc[i]; dir=direction; break; }
        }
    } else {
        // A grab prefers what is within hand's reach of the palm (a direct grab) over what the ray happens to hit past it.
        if (request.command==v::Command::grab) {
            if (const auto& palm=request.tracking.grip[hand]) {
                const auto direct=physics_.FindInInteractionSphere(world_,v::Add(*anchor,palm->position),vr_.nearReach,playerHandle,true);
                if (direct>=0) { hit.hit=true; hit.hitEntity=direct; hit.distance=vr_.nearReach; }
            }
        }
        if (!hit.hit) hit=physics_.CastRay(from.x,from.y,from.z,dir.x,dir.y,dir.z,distance,&world_,playerHandle);
    }
    const bool rayHit=hit.hit;
    if (request.command!=v::Command::teleport && !hit.hit) {
        if (const auto& grip=request.tracking.grip[hand]) {
            const auto nearby=physics_.FindInInteractionSphere(world_,v::Add(*anchor,grip->position),
                vr_.nearReach,playerHandle,request.command==v::Command::grab);
            if (nearby>=0) { hit.hit=true; hit.hitEntity=nearby; hit.distance=vr_.nearReach; }
        }
    }
    const auto deselect=[&] {
        if (selected.isEmpty()) return false;
        const auto prior=std::exchange(selected,{});
        Dispatch("on_gameplay_request",client.identity.playerId,prior,"vr.deselect",prior);
        return true;
    };
    if (!hit.hit || hit.hitEntity<0 || hit.hitEntity==playerHandle)
        return request.command==v::Command::select && deselect();
    bool movable=false;
    engine::Vec3 objectPosition{};
    {
        std::lock_guard lock(world_.RegistryMutex());
        const auto& registry=world_.Registry();
        const auto entity=static_cast<entt::entity>(hit.hitEntity);
        if (!registry.valid(entity)) return false;
        if (const auto* id=registry.try_get<scene::InstanceId>(entity)) target=id->value;
        const auto* body=registry.try_get<physics::RigidBodyComponent>(entity);
        const auto* collider=registry.try_get<physics::ColliderComponent>(entity);
        if (collider && collider->vrOccluder && request.command!=v::Command::teleport) return false;
        const auto* transform=registry.try_get<engine::Transform>(entity);
        movable=body && transform && body->motionType==physics::MotionType::Dynamic;
        if (transform) objectPosition=transform->position;
    }
    if (target.isEmpty() || (policy_.relevant && !policy_.relevant(client.identity.playerId,target))) return false;
    if (spatial_) {
        const auto where=spatial_->EntityRegion(target);
        if (where && !spatial_->Interest(PlayerAbsolute(player.entityId)).contains(*where)) return false;
    }

    switch (request.command) {
        case v::Command::teleport: {
            const auto feet=v::Add(from,v::Scale(dir,hit.distance));
            if (hit.normalY<0.72f || movable || std::abs(feet.y-anchor->y)>2.5f
                || v::Length(v::Subtract(feet,*anchor))>vr_.travel) return false;
            if (spatial_) {
                const auto absolute=ToAbsolute(player.entityId,feet);
                const auto cell=absolute?spatial_->Locate(*absolute):std::optional<Region>{};
                if (!cell || !spatial_->Interest(PlayerAbsolute(player.entityId)).contains(*cell)) return false;
            }
            if (!physics_.TeleportWithClearance(world_,playerHandle,feet)) return false;
            Dispatch("on_gameplay_request",client.identity.playerId,target,"vr.teleport",target);
            return true;
        }
        case v::Command::grab: {
            // An item lying in the world goes into the hand's held slot (docs/EQUIPMENT.md) instead of being held by physics.
            if (!items_.Contents(items::ItemWorld::WorldPlace(target)).empty()) {
                const auto own=items::ItemWorld::EntityContainer(player.entityId);
                const auto slot=items::HandSlot(items_,own,request.hand);
                juce::String error;
                if (slot.isEmpty() || held.isNotEmpty() || items::HeldItem(items_,own,request.hand)!=0) return false;
                return PickUpWorldItem(client,target,{own,slot},error)!=0;
            }
            if (!movable || held.isNotEmpty() || std::any_of(players_.begin(),players_.end(),[&](const auto& item){
                return item.second.entityId==target;
            })) return false;
            for (const auto& [id,other] : clients_) {
                (void)id;
                if (&other==&client) continue;   // the player's own other hand may join the hold (two-handed)
                if (other.held[0]==target || other.held[1]==target) return false;
            }
            held=target;
            const auto grip=request.tracking.grip[hand].value_or(*aim);
            const auto q=grip.orientation;
            client.gripOffset[hand]=v::Rotate({-q.x,-q.y,-q.z,q.w},v::Subtract(objectPosition,v::Add(*anchor,grip.position)));
            {
                float bodyRotation[4]{0,0,0,1};
                if (physics_.GetBodyRotation(world_,hit.hitEntity,bodyRotation)) {
                    const auto relative=v::Multiply({-q.x,-q.y,-q.z,q.w},{bodyRotation[0],bodyRotation[1],bodyRotation[2],bodyRotation[3]});
                    client.gripRotation[hand]={relative.x,relative.y,relative.z,relative.w};
                } else client.gripRotation[hand]={0,0,0,1};
            }
            if (client.held[1-hand]==target) {
                // The other hand already carries it: the new grip makes the hold two-handed (primary hand is the first).
                const auto primary=1-hand;
                const auto& first=client.tracking.grip[primary] ? client.tracking.grip[primary] : client.tracking.aim[primary];
                if (first && request.tracking.grip[hand]) {
                    const auto vector=v::Subtract(grip.position,first->position);
                    if (v::Length(vector)>=0.15f) {
                        float bodyRotation[4]{0,0,0,1};
                        if (physics_.GetBodyRotation(world_,hit.hitEntity,bodyRotation)) {
                            client.twoHanded=true;
                            client.primaryHand=primary;
                            client.twoHandVector=vector;
                            client.twoHandOffset=v::Subtract(objectPosition,v::Add(*anchor,first->position));
                            client.twoHandRotation={bodyRotation[0],bodyRotation[1],bodyRotation[2],bodyRotation[3]};
                        }
                    }
                }
            }
            Dispatch("on_gameplay_request",client.identity.playerId,target,"vr.grab",target);
            return true;
        }
        case v::Command::select: {
            // Activation is a press on the surface, independent of selection toggling.
            // Only an actual ray hit has a geographic or surface position.
            if (rayHit) {
                const auto point=v::Add(from,v::Scale(dir,hit.distance));
                const Arguments args{Argument::Number(point.x),Argument::Number(point.y),Argument::Number(point.z)};
                Dispatch("on_gameplay_request",client.identity.playerId,target,"vr.activate",target,&args);
            }
            if (selected==target) { target.clear(); return deselect(); }
            deselect();
            selected=target;
            Dispatch("on_gameplay_request",client.identity.playerId,target,"vr.select",target);
            return true;
        }
        case v::Command::release: break;
    }
    return false;
}

void WorldSession::ApplyVrRequests()
{
    const auto now=Clock::now();
    for (auto& [connection,client] : clients_) {
        if (client.identity.playerId.isEmpty()) continue;
        if (now-client.trackingAt>=staleTracking || !client.tracking.headValid) client.held={};
        for (const auto& request : std::exchange(client.vrRequests,{})) {
            juce::String target;
            const bool accepted=ApplyVrRequest(client,request,target);
            if (!accepted) ++rejected_;
            const auto receipt=Object({{"type","vr_result"},{"seq",static_cast<juce::int64>(request.sequence)},
                {"ok",accepted},{"target",accepted ? target : juce::String{}},{"action",CommandName(request.command)},
                {"hand",request.hand}});
            client.vrResult=receipt;
            if (connection!=0) Send(connection,Lane::control,receipt);
        }
        if (client.held[0].isEmpty() && client.held[1].isEmpty()) continue;
        const auto anchor=PlayerAnchor(players_.at(client.identity.playerId).entityId);
        if (!anchor) { client.held={}; continue; }
        for (std::size_t hand=0;hand<2;++hand) {
            auto& target=client.held[hand];
            const auto grip=client.tracking.grip[hand] ? client.tracking.grip[hand] : client.tracking.aim[hand];
            if (target.isEmpty() || !grip) { target.clear(); if (client.held[0]!=client.held[1] || client.held[0].isEmpty()) client.twoHanded=false; continue; }
            // Two hands on one body: the first hand carries it, the vector between the hands turns it. Driven once, from the
            // primary hand's iteration; the secondary hand adds nothing of its own.
            if (client.twoHanded && client.held[0]==client.held[1]) {
                if (hand!=client.primaryHand) continue;
                const auto second=client.tracking.grip[1-hand] ? client.tracking.grip[1-hand] : client.tracking.aim[1-hand];
                const auto vector=second ? v::Subtract(second->position,grip->position) : engine::Vec3{};
                if (second && v::Length(vector)>=0.1f) {
                    std::int64_t twoHandle=-1;
                    {
                        std::lock_guard lock(world_.RegistryMutex());
                        const auto& registry=world_.Registry();
                        const auto found=Find(registry,target);
                        if (found!=entt::null) {
                            const auto* body=registry.try_get<physics::RigidBodyComponent>(found);
                            const auto* transform=registry.try_get<engine::Transform>(found);
                            if (body && body->motionType==physics::MotionType::Dynamic && transform) {
                                twoHandle=Handle(found);
                                if (v::Length(v::Subtract(transform->position,*anchor))>vr_.reach+2.0f) twoHandle=-1;
                            }
                        }
                    }
                    if (twoHandle<0 || (policy_.relevant && !policy_.relevant(client.identity.playerId,target))) {
                        client.held={}; client.twoHanded=false; break;
                    }
                    const auto swing=v::FromTo(client.twoHandVector,vector);
                    const auto desired=v::Add(v::Add(*anchor,grip->position),v::Rotate(swing,client.twoHandOffset));
                    const auto rotation=v::Multiply(swing,{client.twoHandRotation[0],client.twoHandRotation[1],client.twoHandRotation[2],client.twoHandRotation[3]});
                    const float wanted[4]{rotation.x,rotation.y,rotation.z,rotation.w};
                    physics_.DriveBodyToPose(world_,twoHandle,desired,wanted);
                    continue;
                }
                // Hands too close together to give a direction: carry it from the primary hand alone.
            } else if (client.twoHanded) client.twoHanded=false;
            std::int64_t handle=-1;
            engine::Vec3 object;
            {
                std::lock_guard lock(world_.RegistryMutex());
                const auto& registry=world_.Registry();
                const auto found=Find(registry,target);
                if (found!=entt::null) {
                    const auto* body=registry.try_get<physics::RigidBodyComponent>(found);
                    const auto* transform=registry.try_get<engine::Transform>(found);
                    if (body && body->motionType==physics::MotionType::Dynamic && transform) {
                        handle=Handle(found);
                        object=transform->position;
                    }
                }
            }
            if (handle<0 || v::Length(v::Subtract(object,*anchor))>vr_.reach+2.0f
                || (policy_.relevant && !policy_.relevant(client.identity.playerId,target))) {
                target.clear();
                continue;
            }
            const auto desired=v::Add(v::Add(*anchor,grip->position),v::Rotate(grip->orientation,client.gripOffset[hand]));
            const auto delta=v::Subtract(desired,object);
            (void)delta;
            // The body follows the hand's position and orientation. Speed limits scale with its mass (PhysicsWorld).
            const auto& offset=client.gripRotation[hand];
            const auto wanted=v::Multiply(grip->orientation,{offset[0],offset[1],offset[2],offset[3]});
            const float wantedXyzw[4]{wanted.x,wanted.y,wanted.z,wanted.w};
            physics_.DriveBodyToPose(world_,handle,desired,wantedXyzw);
        }
    }
}

Message WorldSession::LocalVrResult() const
{
    const auto local=clients_.find(0);
    return local!=clients_.end() ? local->second.vrResult : Message{};
}

std::vector<std::pair<juce::String, engine::vr::Tracking>> WorldSession::RemoteTracking() const
{
    std::vector<std::pair<juce::String, engine::vr::Tracking>> rows;
    if (!vr_.replicateTracking) return rows;
    const auto now=Clock::now();
    for (const auto& [id,client] : clients_) {
        if (id==0 || !client.tracking.headValid || client.identity.playerId.isEmpty() || now-client.trackingAt>=staleTracking) continue;
        if (const auto player=players_.find(client.identity.playerId); player!=players_.end())
            rows.emplace_back(player->second.entityId,client.tracking);
    }
    return rows;
}

void WorldSession::PublishTracking(ConnectionId recipient,const Poses& relevant)
{
    if (!vr_.replicateTracking) return;
    juce::Array<Message> rows;
    const auto now=Clock::now();
    for (const auto& [id,client] : clients_) {
        if (id==recipient || !client.tracking.headValid || client.identity.playerId.isEmpty()
            || now-client.trackingAt>=staleTracking) continue;
        const auto& entity=players_.at(client.identity.playerId).entityId;
        if (relevant.contains(entity))
            rows.add(Object({{"entity",entity},{"tracking",EncodeTracking(client.tracking)}}));
    }
    if (!rows.isEmpty() || clients_.at(recipient).sentTracking) {
        Send(recipient,Lane::state,Object({{"type","vr_players"},{"tick",static_cast<juce::int64>(world_.CurrentTick())},
            {"players",Message(rows)}}));
        clients_.at(recipient).sentTracking=!rows.isEmpty();
    }
}
}
