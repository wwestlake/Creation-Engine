#include "GameplayVr.h"

#include "GameUi/GameUiSession.h"
#include "Render/ViewportComponent.h"
#include "PresentationConfig.h"
#include "Character/CharacterMotion.h"

namespace ce::vr
{
namespace v=engine::vr;
using namespace gameui;
namespace
{
using Clock=std::chrono::steady_clock;
Vec3 ToUi(engine::Vec3 p) { return {p.x,p.y,p.z}; }
var Vector(engine::Vec3 p) { return juce::Array<var>{p.x,p.y,p.z}; }

std::optional<v::Pose> ReadPose(const var& value)
{
    const auto* values=value.getArray();
    if (!values || values->size()!=7) return {};
    float parts[7];
    for (int i=0;i<7;++i) {
        if (!gameui::compatible("number",(*values)[i])) return {};
        parts[i]=static_cast<float>((*values)[i]);
    }
    const v::Pose pose{{parts[0],parts[1],parts[2]},{parts[3],parts[4],parts[5],parts[6]}};
    return v::ValidPose(pose,6) ? std::optional<v::Pose>(pose) : std::nullopt;
}

var Report(bool ok)
{
    auto result=object();
    put(result,"ok",ok);
    return result;
}

var Dimensions(const v::View& eye)
{
    auto result=object();
    put(result,"width",static_cast<int>(eye.renderWidth));
    put(result,"height",static_cast<int>(eye.renderHeight));
    const auto& fov=eye.frustumTangents;
    put(result,"frustum",juce::Array<var>{fov[0],fov[1],fov[2],fov[3]});
    return result;
}
}

bool SimulationEnabled()
{
    return juce::SystemStats::getEnvironmentVariable("DJEHUTI_DEV_VR_FIXTURE",{})=="1";
}

GameplayVr::GameplayVr(ViewportComponent& viewport,Session& ui) : viewport_(viewport),ui_(ui)
{
    ui_.setVrBridge([this](const auto& operation,const auto& arguments){return command(operation,arguments);});
    ui_.setSystemHandler(SystemMenu::handlerPrefix,[this](const auto& handler,const auto& event){systemEvent(handler,event);});
}

void GameplayVr::applyPreferences(v::GameplaySettings& settings) const
{
    if (!preferences_.load) return;
    const auto saved=juce::ValueTree::fromXml(preferences_.load());
    if (!saved.isValid()) return;
    ReadLocomotion(saved,settings);
    ReadControls(saved,settings);
    if (saved.hasProperty("snap")) settings.snap=static_cast<bool>(saved.getProperty("snap"));
}

void GameplayVr::savePreferences()
{
    if (!preferences_.save) return;
    juce::ValueTree saved("VrControls");
    const auto all=WriteSettings(rig_.settings());
    for (const auto* name : {"moveHand","moveStyle","pointerHand","snap"}) saved.setProperty(name,all.getProperty(name),nullptr);
    for (const auto& field : kLocomotionFields) saved.setProperty(field.name,all.getProperty(field.name),nullptr);
    preferences_.save(saved.toXmlString());
}

void GameplayVr::toggleSystemMenu(engine::Vec3 anchor)
{
    auto& runtime=ui_.runtime();
    if (!menu_.isOpen(runtime) && controls_.tracking.headValid) {
        // Place the menu a metre in front of where the player looks, in the player's frame so it stays put in the room.
        const auto yaw=controls_.origin.yaw;
        const auto head=v::Rotate(v::Yaw(-yaw),v::Subtract(controls_.tracking.head.position,anchor));
        const auto facing=v::PlanarYaw(controls_.tracking.head.orientation)-yaw;
        const auto forward=v::Rotate(v::Yaw(facing),{0,0,-1});
        const auto across=v::Rotate(v::Yaw(facing),{1.0f,0,0});
        const engine::Vec3 down{0,-0.711f,0};
        const auto centre=v::Add(v::Add(head,v::Scale(forward,1.0f)),{0,-0.12f,0});
        const auto origin=v::Subtract(centre,v::Add(v::Scale(across,0.5f),v::Scale(down,0.5f)));
        menu_.toggle(runtime,rig_.settings());
        // A game canvas attached to a hand or the head keeps its own placement.
        if (auto* item=runtime.find(SystemMenu::instance); item && item->interface().vrAttachment=="player") {
            auto layout=object();
            put(layout,"attachment","player");
            put(layout,"origin",Vector(origin));
            put(layout,"across",Vector(across));
            put(layout,"down",Vector(down));
            item->configureVr(layout);
        }
    } else menu_.toggle(runtime,rig_.settings());
    ui_.update();
}

void GameplayVr::systemEvent(const String& handler,const gameui::Event& event)
{
    if (!handler.startsWith(SystemMenu::handlerPrefix)) return;
    auto settings=rig_.settings();
    switch (menu_.handle(ui_.runtime(),handler,event,settings)) {
        case SystemMenu::Action::none: break;
        case SystemMenu::Action::recenter: rig_.recenter(); break;
        case SystemMenu::Action::restore:
            settings=defaults_;
            rig_.setLocomotion(settings);
            viewport_.UpdateGameplayVRSettings(rig_.settings());
            if (preferences_.save) preferences_.save({});
            menu_.refresh(ui_.runtime(),rig_.settings());
            break;
        case SystemMenu::Action::changed:
            rig_.setLocomotion(settings);
            viewport_.UpdateGameplayVRSettings(rig_.settings());
            savePreferences();
            menu_.refresh(ui_.runtime(),rig_.settings());
            break;
    }
}

void GameplayVr::start(v::GameplaySettings settings,bool requested,bool simulated)
{
    requested_=requested && settings.presentation!=v::Presentation::desktop;
    simulated_=requested_ && simulated && SimulationEnabled();
    defaults_=settings;
    if (requested_) applyPreferences(settings);
    rig_.configure(settings);
    lastUpdate_={};
    viewport_.ConfigureGameplayVR(requested_,simulated_,settings);
    if (simulated_) {
        auto sample=object();
        put(sample,"action","sample");
        inject(sample);
    }
}

void GameplayVr::stop()
{
    start({},false,false);
    fixture_={};
    frame_={};
    bodyTracking_={};
    controls_={};
    pointers_={};
    receipt_=var{};
    display_=false;
    processingUs_=0;
    ui_.surface().immersive({}, {},false);
}

std::optional<gameplay::Input> GameplayVr::update(engine::Vec3 anchor,float yaw,const Hooks& hooks)
{
    if (!requested_) { bodyTracking_={}; return {}; }
    const auto begin=Clock::now();
    frame_=viewport_.GameplayVRFrame();
    const auto wasDisplayed=display_;
    display_=frame_.state==v::SessionState::running;
    // The headset is put on after the game starts: calibrate to where the player stands then, not to where the headset lay.
    if (display_ && !wasDisplayed) rig_.recenter();
    const auto period=lastUpdate_==Clock::time_point{} ? 1.0f/30.0f : std::chrono::duration<float>(begin-lastUpdate_).count();
    lastUpdate_=begin;
    controls_=rig_.update(frame_.tracking,anchor,yaw,std::clamp(period,0.001f,0.1f));
    bodyTracking_=guard_.Filter(controls_.tracking,std::clamp(period,0.001f,0.1f));
    ui_.surface().immersive(controls_.tracking,{anchor,controls_.origin.yaw},display_ && controls_.active);
    pointers_={};
    if (controls_.menuPressed && display_) toggleSystemMenu(anchor);
    auto relative=controls_.tracking;
    if (relative.headValid) relative.head=v::Relative(relative.head,anchor);
    for (std::size_t i=0;i<2;++i) {
        if (relative.aim[i]) {
            relative.aim[i]=v::Relative(*relative.aim[i],anchor);
            const auto direction=v::Rotate(relative.aim[i]->orientation,{0,0,-1});
            relative.aim[i]->position=v::Add(relative.aim[i]->position,
                v::Scale(direction,rig_.settings().interactionOffset));
        }
        if (relative.grip[i]) relative.grip[i]=v::Relative(*relative.grip[i],anchor);
    }
    for (std::size_t i=0;i<2;++i) {
        const auto& controller=i==0 ? frame_.tracking.leftController : frame_.tracking.rightController;
        if (controller.connected && controls_.active)
            relative.curl[i]={std::clamp(controller.trigger,0.0f,1.0f),std::clamp(controller.squeeze,0.0f,1.0f)};
    }
    if (hooks.tracking) hooks.tracking(relative);
    juce::String cue;
    for (int hand=0;hand<2;++hand) {
        const auto i=static_cast<std::size_t>(hand);
        const auto& controller=i==0 ? frame_.tracking.leftController : frame_.tracking.rightController;
        auto& pointer=pointers_[i];
        if (controller.connected && controls_.active)
            pointer.hand=controls_.tracking.grip[i] ? controls_.tracking.grip[i] : controls_.tracking.aim[i];
        pointer.trigger=std::clamp(controller.trigger,0.0f,1.0f);
        pointer.grip=std::clamp(controller.squeeze,0.0f,1.0f);
        if (!controls_.tracking.aim[i] || !controls_.pointing[i]) {
            hovering_[i]=false; teleportValid_[i]=false;
            ui_.surface().ray(hand,Pointer::cancel,{});
            if (hooks.request && controls_.grabReleased[i]) hooks.request(v::Command::release,hand,relative);
            continue;
        }
        const auto aim=*controls_.tracking.aim[i];
        const auto direction=v::Unit(v::Rotate(aim.orientation,{0,0,-1}));
        const auto start=v::Add(aim.position,v::Scale(direction,rig_.settings().interactionOffset));
        const auto reach=rig_.settings().reach;
        const auto surface=hooks.surface ? hooks.surface(start,direction,reach) : std::nullopt;
        const double distance=surface ? surface->distance : reach;
        const Ray ray{ToUi(start),ToUi(direction)};
        double panel=-1.0;
        ui_.surface().ray(hand,Pointer::move,ray,0,distance,&panel);
        const bool interfaceHit=panel>=0;
        pointer.from=start;
        pointer.to=v::Add(start,v::Scale(direction,static_cast<float>(interfaceHit ? panel : distance)));
        pointer.visible=rig_.settings().pointerVisible;
        pointer.hit=surface.has_value() || interfaceHit;
        pointer.target=interfaceHit || (surface && surface->actionable);
        pointer.pressed=controls_.select[i];
        // A light pulse the moment a target comes under the pointer (not every frame it stays there).
        const bool acquired=pointer.target && !hovering_[i];
        hovering_[i]=pointer.target;
        if (acquired && rig_.settings().interactionHaptics) viewport_.QueueGameplayHaptic(hand,.16f,.02f);
        // Teleport aiming: while the button is held an arc is drawn from the controller; releasing teleports if it lands
        // somewhere the authority would accept (the authority re-checks everything, including clearance and permissions).
        auto& preview=pointer.teleport;
        const bool previewing=rig_.settings().teleportPreview && rig_.settings().teleportEnabled && controls_.teleportHeld[i]
            && hooks.surface && !interfaceHit && !ui_.surface().blocksGameplay();
        if (previewing) {
            const auto arc=v::TeleportArc(start,direction);
            preview.active=true;
            preview.count=static_cast<int>(arc.size());
            preview.arc=arc;
            preview.valid=false;
            for (std::size_t k=0;k+1<arc.size();++k) {
                const auto segment=v::Subtract(arc[k+1],arc[k]);
                const auto length=v::Length(segment);
                if (length<=0.0001f) continue;
                const auto segmentDirection=v::Scale(segment,1.0f/length);
                if (const auto landing=hooks.surface(arc[k],segmentDirection,length)) {
                    const auto point=v::Add(arc[k],v::Scale(segmentDirection,landing->distance));
                    preview.landing=point;
                    preview.count=static_cast<int>(k+2);
                    preview.arc[k+1]=point;
                    preview.valid=v::TeleportLandingAllowed(landing->normalY,landing->movable,point,anchor,rig_.settings().travel);
                    break;
                }
            }
        }
        const bool wasValid=teleportValid_[i];
        teleportValid_[i]=previewing && preview.valid;
        if (interfaceHit) cue="Trigger   Select";
        else if (cue.isEmpty() && surface && surface->actionable)
            cue=surface->grabbable ? "Trigger   Interact     |     Grip   Grab" : "Trigger   Interact";
        const bool userInterface=controls_.selectPressed[i] && ui_.surface().ray(hand,Pointer::down,ray,0,distance);
        if (userInterface && interfaceHit && rig_.settings().interactionHaptics) viewport_.QueueGameplayHaptic(hand,.36f,.035f);
        if (controls_.selectReleased[i]) ui_.surface().ray(hand,Pointer::up,ray,0,distance);
        if (controls_.scroll[i]!=0)
            ui_.surface().ray(hand,Pointer::wheel,ray,controls_.scroll[i]*0.22,distance);
        if (!hooks.request) continue;
        if (controls_.grabReleased[i]) hooks.request(v::Command::release,hand,relative);
        if (userInterface || interfaceHit || ui_.surface().blocksGameplay()) continue;
        const bool aimMode=rig_.settings().teleportPreview && rig_.settings().teleportEnabled;
        // Aiming: release over a valid landing teleports; while the button is held nothing else fires from this hand.
        if (aimMode && controls_.teleportReleased[i] && wasValid) { hooks.request(v::Command::teleport,hand,relative); continue; }
        if (aimMode && controls_.teleportHeld[i]) continue;
        if (!aimMode && controls_.teleportPressed[i]) hooks.request(v::Command::teleport,hand,relative);
        else if (surface && !surface->actionable) continue;
        else if (controls_.grabPressed[i] && !claimed_[i]) hooks.request(v::Command::grab,hand,relative);
        else if (controls_.selectPressed[i]) hooks.request(v::Command::select,hand,relative);
    }
    // Game-declared semantic actions (GameplayPresentation `actions`): each press reaches the game's script as vr.action.<name>.
    if (hooks.action && !ui_.surface().blocksGameplay()) {
        const auto& declared=rig_.settings().actions;
        for (const auto& event : controls_.actionEvents)
            if (event.pressed && event.action<declared.size())
                hooks.action(juce::String(declared[event.action].name),static_cast<int>(event.hand),relative);
    }
    ui_.surface().setVrCue(std::move(cue));
    viewport_.PublishGameplayVR(controls_.origin,pointers_,controls_.comfort);
    if (hooks.receipt) {
        auto result=hooks.receipt();
        if (result.isObject() && result!=receipt_) {
            receipt_=std::move(result);
            if (flag(receipt_,"ok") && rig_.settings().interactionHaptics) {
                // Grab is the strongest, a release or select lighter, a teleport a soft long pulse.
                const auto action=text(receipt_,"action");
                const auto hand=static_cast<int>(number(receipt_,"hand"));
                if (action=="grab") viewport_.QueueGameplayHaptic(hand,.55f,.07f);
                else if (action=="release") viewport_.QueueGameplayHaptic(hand,.25f,.04f);
                else if (action=="teleport") viewport_.QueueGameplayHaptic(hand,.3f,.12f);
                else viewport_.QueueGameplayHaptic(hand,.42f,.05f);
            }
            ui_.notifyVr("on_vr_interaction");
        }
    }
    if (display_) ui_.notifyVr("on_vr_frame");
    processingUs_=std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-begin).count();
    if (!display_) {
        if (rig_.settings().presentation==v::Presentation::immersive && !desktopFallback_) return gameplay::Input{};
        return {};
    }
    if (!controls_.active || ui_.surface().blocksGameplay()) return gameplay::Input{};
    // The session scales a full-strength (1000) input to the character's run speed (Character/CharacterMotion.h).
    const auto perMille=[](float metres){return juce::jlimit(-1000,1000,juce::roundToInt(metres/character::kRunSpeed*1000));};
    // The stick's movement and the room-scale follow (the body walking to where the player physically stepped) are one
    // authoritative movement, collision-checked like any other, limited to the run speed.
    auto movement=v::Add(controls_.movement,controls_.follow);
    if (const auto speed=v::Length(movement); speed>character::kRunSpeed) movement=v::Scale(movement,character::kRunSpeed/speed);
    return gameplay::Input{perMille(movement.x),perMille(movement.z),false};
}

var GameplayVr::inspect(bool includeUi) const
{
    auto out=object();
    const auto& raw=frame_.tracking;
    put(out,"requested",requested_); put(out,"simulated",simulated_); put(out,"presentation",display_ ? "vr" : "desktop");
    put(out,"configured",String(v::Description(rig_.settings().presentation).data()));
    put(out,"session",String(v::Description(frame_.state).data()));
    put(out,"runtime",String(frame_.runtime)); put(out,"runtimeDiscovered",!frame_.runtime.empty());
    put(out,"referenceSpace",String(frame_.referenceSpace)); put(out,"error",String(frame_.error));
    put(out,"headTracked",controls_.tracking.headValid);
    put(out,"leftTracked",controls_.tracking.aim[0].has_value());
    put(out,"rightTracked",controls_.tracking.aim[1].has_value());
    put(out,"tracking",gameplay::EncodeTracking(controls_.tracking));
    put(out,"origin",Vector(controls_.origin.position)); put(out,"yaw",controls_.origin.yaw); put(out,"follow",Vector(controls_.follow));
    put(out,"leftEye",Dimensions(raw.leftEye)); put(out,"rightEye",Dimensions(raw.rightEye));
    put(out,"displayPeriodMs",raw.displayPeriodSeconds*1000);
    put(out,"predictedDisplayTime",raw.predictedDisplayTimeSeconds);
    put(out,"samples",static_cast<juce::int64>(frame_.samples));
    put(out,"frames",static_cast<juce::int64>(frame_.frames));
    put(out,"eyePasses",static_cast<juce::int64>(frame_.eyePasses));
    put(out,"missed",static_cast<juce::int64>(frame_.missed));
    put(out,"prepareUs",static_cast<juce::int64>(frame_.preparationUs));
    put(out,"submitUs",static_cast<juce::int64>(frame_.submissionUs));
    put(out,"gpuUs",static_cast<juce::int64>(frame_.gpuUs));
    put(out,"processUs",static_cast<juce::int64>(processingUs_)); put(out,"interaction",receipt_);
    juce::Array<var> actions;
    for (int i=0;i<2;++i) {
        const auto j=static_cast<std::size_t>(i);
        const auto& hand=i==0 ? raw.leftController : raw.rightController;
        auto a=object();
        put(a,"select",controls_.select[j]); put(a,"selectPressed",controls_.selectPressed[j]);
        put(a,"grabPressed",controls_.grabPressed[j]); put(a,"grabReleased",controls_.grabReleased[j]);
        put(a,"teleportPressed",controls_.teleportPressed[j]); put(a,"teleportHeld",controls_.teleportHeld[j]);
        put(a,"teleportAiming",pointers_[j].teleport.active); put(a,"teleportValid",pointers_[j].teleport.valid); put(a,"trigger",hand.trigger);
        put(a,"grip",hand.squeeze); put(a,"stick",Vector(hand.thumbstick));
        if (pointers_[j].visible) {
            put(a,"rayStart",Vector(pointers_[j].from)); put(a,"rayEnd",Vector(pointers_[j].to));
        }
        actions.add(a);
    }
    put(out,"actions",actions);
    put(out,"controls",WriteSettings(rig_.settings()).toXmlString());   // the settings in effect, after player choices
    put(out,"uiSummary",ui_.surface().inspectSummary());
    if (includeUi) put(out,"ui",ui_.surface().inspect());
    return out;
}

var GameplayVr::inspectSummary() const
{
    auto out=object();
    const auto& raw=frame_.tracking;
    put(out,"requested",requested_); put(out,"simulated",simulated_);
    put(out,"presentation",display_ ? "vr" : "desktop");
    put(out,"session",String(v::Description(frame_.state).data()));
    if (!frame_.error.empty()) put(out,"error",String(frame_.error));
    put(out,"headTracked",controls_.tracking.headValid);
    put(out,"leftTracked",controls_.tracking.aim[0].has_value());
    put(out,"rightTracked",controls_.tracking.aim[1].has_value());
    put(out,"origin",Vector(controls_.origin.position));
    put(out,"yaw",controls_.origin.yaw);
    put(out,"frames",static_cast<juce::int64>(frame_.frames));
    juce::Array<var> actions;
    for (int i=0;i<2;++i) {
        const auto j=static_cast<std::size_t>(i);
        const auto& hand=i==0 ? raw.leftController : raw.rightController;
        auto a=object();
        put(a,"select",controls_.select[j]);
        put(a,"trigger",hand.trigger);
        put(a,"grip",hand.squeeze);
        actions.add(a);
    }
    put(out,"actions",actions);
    put(out,"uiSummary",ui_.surface().inspectSummary());
    return out;
}

var GameplayVr::command(const String& operation,const var& arguments)
{
    if (operation=="inspect") return inspect();
    if (!requested_) return Report(false);
    if (operation=="recenter") { rig_.recenter(); return Report(true); }
    if (operation=="haptic") {
        const auto hand=number(arguments,"hand",-1);
        return Report((hand==0 || hand==1) && viewport_.QueueGameplayHaptic(static_cast<int>(hand),
            static_cast<float>(std::clamp(number(arguments,"amplitude",.4),0.0,1.0)),
            static_cast<float>(std::clamp(number(arguments,"seconds",.08),.01,1.0))));
    }
    if (operation=="locomotion") {
        auto options=WriteSettings(rig_.settings());
        const auto take=[&](const char* name){
            if (const auto value=get(arguments,name); !value.isVoid()) options.setProperty(name,value,nullptr);
        };
        for (const auto* name : {"heading","continuous","roomScale","snap","teleport","moveHand","moveStyle","pointerHand"})
            take(name);
        for (const auto& field : kLocomotionFields) take(field.name);
        rig_.setLocomotion(ReadSettings(options));
        return Report(true);
    }
    return Report(false);
}

bool GameplayVr::inject(const var& command)
{
    if (!simulated_) return false;
    const auto action=text(command,"action");
    if (action=="recenter") { rig_.recenter(); return true; }
    if (action!="sample") return false;
    auto next=fixture_;
    ++next.frameIndex;
    if (flag(command,"resetSpace")) ++next.referenceSpaceGeneration;
    next.floorOrigin=flag(command,"floor",true);
    next.headTracked=!flag(command,"lost");
    next.shouldRender=next.headTracked;
    next.displayPeriodSeconds=1.0/90.0;
    next.predictedDisplayTimeSeconds=static_cast<double>(next.frameIndex)*next.displayPeriodSeconds;
    next.head={{0,1.7f,0},{}};
    if (const auto value=get(command,"head"); !value.isVoid()) {
        const auto pose=ReadPose(value);
        if (!pose) return false;
        next.head=*pose;
    }
    const auto map=[&](const char* name,const char* gripName,const char* x,const char* y,const char* select,
                       const char* grip,const char* primary,const char* secondary,const char* menu,v::ControllerState& hand) {
        hand={};
        const auto value=get(command,name);
        if (value.isVoid()) return true;
        const auto aim=ReadPose(value);
        if (!aim) return false;
        hand.connected=next.headTracked;
        hand.pose=*aim;
        const auto gripValue=get(command,gripName);
        const auto gripPose=gripValue.isVoid() ? aim : ReadPose(gripValue);
        if (!gripPose) return false;
        hand.gripPose=*gripPose; hand.gripTracked=hand.connected;
        hand.selectPressed=flag(command,select); hand.gripPressed=flag(command,grip);
        hand.primaryPressed=flag(command,primary); hand.menuPressed=flag(command,menu);
        hand.secondaryPressed=flag(command,secondary);
        hand.trigger=hand.selectPressed ? 1.0f : 0.0f;
        hand.squeeze=hand.gripPressed ? 1.0f : 0.0f;
        hand.thumbstick={static_cast<float>(std::clamp(number(command,x),-1.0,1.0)),
            static_cast<float>(std::clamp(number(command,y),-1.0,1.0)),0};
        return true;
    };
    if (!map("left","leftGrip","leftX","leftY","leftSelect","leftGrab","leftPrimary","leftSecondary","leftMenu",next.leftController) ||
        !map("right","rightGrip","rightX","rightY","rightSelect","rightGrab","rightPrimary","rightSecondary","rightMenu",next.rightController))
        return false;
    next.leftEye.pose=next.rightEye.pose=next.head;
    const auto offset=v::Rotate(next.head.orientation,{.032f,0,0});
    next.leftEye.pose.position=v::Subtract(next.head.position,offset);
    next.rightEye.pose.position=v::Add(next.head.position,offset);
    next.leftEye.frustumTangents={-1.12f,.95f,-1.0f,1.05f};
    next.rightEye.frustumTangents={-.95f,1.12f,-1.0f,1.05f};
    fixture_=next;
    viewport_.InjectGameplayVR(next);
    return true;
}
}
