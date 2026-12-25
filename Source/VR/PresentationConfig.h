#pragma once
#include "engine/vr_gameplay.h"
#include <juce_data_structures/juce_data_structures.h>

namespace ce::vr
{
// The tunable stick-locomotion fields: catalog attribute name, member, and the accepted range (values outside are clamped).
struct LocomotionField { const char* name; float engine::vr::GameplaySettings::* member; float low, high; };
inline constexpr LocomotionField kLocomotionFields[]{
    {"moveSpeed",&engine::vr::GameplaySettings::moveSpeed,0.25f,5.5f},
    {"moveDeadzone",&engine::vr::GameplaySettings::moveDeadzone,0.0f,0.6f},
    {"moveCurve",&engine::vr::GameplaySettings::moveCurve,1.0f,3.0f},
    {"accelerationTime",&engine::vr::GameplaySettings::accelerationTime,0.0f,2.0f},
    {"decelerationTime",&engine::vr::GameplaySettings::decelerationTime,0.0f,2.0f},
    {"turnDegrees",&engine::vr::GameplaySettings::turnDegrees,10.0f,90.0f},
    {"snapThreshold",&engine::vr::GameplaySettings::snapThreshold,0.3f,0.95f},
    {"snapCooldown",&engine::vr::GameplaySettings::snapCooldown,0.0f,1.0f},
    {"turnRate",&engine::vr::GameplaySettings::turnRate,15.0f,180.0f},
    {"turnDeadzone",&engine::vr::GameplaySettings::turnDeadzone,0.0f,0.6f},
    {"turnCurve",&engine::vr::GameplaySettings::turnCurve,1.0f,3.0f},
    {"pressThreshold",&engine::vr::GameplaySettings::pressThreshold,0.3f,0.95f},
    {"comfortMove",&engine::vr::GameplaySettings::comfortMove,0.0f,1.0f},
    {"comfortTurn",&engine::vr::GameplaySettings::comfortTurn,0.0f,1.0f},
    {"comfortTeleport",&engine::vr::GameplaySettings::comfortTeleport,0.0f,1.0f},
    {"comfortOnset",&engine::vr::GameplaySettings::comfortOnset,0.02f,1.0f},
    {"comfortRecovery",&engine::vr::GameplaySettings::comfortRecovery,0.05f,2.0f},
    {"hapticStrength",&engine::vr::GameplaySettings::hapticStrength,0.0f,1.0f},
    {"releaseThreshold",&engine::vr::GameplaySettings::releaseThreshold,0.05f,0.9f},
};
inline void ReadLocomotion(const juce::ValueTree& node,engine::vr::GameplaySettings& output)
{
    for (const auto& field : kLocomotionFields) {
        auto& value=output.*field.member;
        const float candidate=node.getProperty(field.name,value);
        if (std::isfinite(candidate)) value=std::clamp(candidate,field.low,field.high);
    }
}

// Which controller moves the player, how its stick moves (turn or strafe), and which controller(s) point and select.
// "name=button[:left|right];..." -> bindings. Unknown buttons and bad names are dropped, so a typo cannot bind the wrong button.
inline std::vector<engine::vr::ActionBinding> ParseActions(const juce::String& text)
{
    using namespace engine::vr;
    std::vector<ActionBinding> bindings;
    for (const auto& entry : juce::StringArray::fromTokens(text,";",{})) {
        const auto parts=juce::StringArray::fromTokens(entry.trim(),"=",{});
        if (parts.size()!=2) continue;
        const auto name=parts[0].trim();
        const auto where=juce::StringArray::fromTokens(parts[1].trim(),":",{});
        const auto buttonName=where[0].trim();
        if (name.isEmpty() || name.length()>32 || !name.containsOnly("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_")) continue;
        ActionBinding binding;
        binding.name=name.toStdString();
        if (buttonName=="trigger") binding.button=Button::trigger;
        else if (buttonName=="grip") binding.button=Button::grip;
        else if (buttonName=="primary") binding.button=Button::primary;
        else if (buttonName=="secondary") binding.button=Button::secondary;
        else if (buttonName=="menu") binding.button=Button::menu;
        else continue;
        if (where.size()>1) {
            const auto hand=where[1].trim();
            if (hand=="left") binding.hand=0;
            else if (hand=="right") binding.hand=1;
            else if (hand!="any" && hand.isNotEmpty()) continue;
        }
        if (std::any_of(bindings.begin(),bindings.end(),[&](const auto& other){return other.name==binding.name;})) continue;
        if (bindings.size()<16) bindings.push_back(std::move(binding));
    }
    return bindings;
}
inline juce::String WriteActions(const std::vector<engine::vr::ActionBinding>& bindings)
{
    using namespace engine::vr;
    juce::StringArray entries;
    for (const auto& binding : bindings) {
        const char* button=binding.button==Button::trigger ? "trigger" : binding.button==Button::grip ? "grip"
            : binding.button==Button::primary ? "primary" : binding.button==Button::secondary ? "secondary" : "menu";
        entries.add(juce::String(binding.name)+"="+button+(binding.hand==0 ? ":left" : binding.hand==1 ? ":right" : ""));
    }
    return entries.joinIntoString(";");
}
inline void ReadControls(const juce::ValueTree& node,engine::vr::GameplaySettings& output)
{
    using namespace engine::vr;
    const auto token=[&](const char* name){return node.getProperty(name).toString();};
    if (token("moveHand")=="right") output.moveHand=Hand::right;
    if (token("moveHand")=="left") output.moveHand=Hand::left;
    if (token("moveStyle")=="turn") output.moveTurns=true;
    if (token("moveStyle")=="strafe") output.moveTurns=false;
    if (token("pointerHand")=="left") output.pointerHand=Hands::left;
    if (token("pointerHand")=="right") output.pointerHand=Hands::right;
    if (token("pointerHand")=="both") output.pointerHand=Hands::both;
}

inline engine::vr::GameplaySettings ReadSettings(const juce::ValueTree& node)
{
    using namespace engine::vr;
    GameplaySettings output;
    const auto token=[&](const char* name){return node.getProperty(name).toString();};
    const auto boolean=[&](const char* name,bool value){return static_cast<bool>(node.getProperty(name,value));};
    const auto number=[&](const char* name,float value,float low,float high){
        const float candidate=node.getProperty(name,value);
        return std::isfinite(candidate) ? std::clamp(candidate,low,high) : value;
    };
    const auto button=[&](const char* name,Button fallback){
        const auto value=token(name);
        if (value=="trigger") return Button::trigger;
        if (value=="grip") return Button::grip;
        if (value=="primary") return Button::primary;
        if (value=="secondary") return Button::secondary;
        if (value=="menu") return Button::menu;
        return fallback;
    };
    if (token("presentation")=="both") output.presentation=Presentation::both;
    if (token("presentation")=="vr") output.presentation=Presentation::immersive;
    if (token("heading")=="world") output.heading=Heading::world;
    if (token("heading")=="controller") output.heading=Heading::controller;
    if (token("mirror")=="right") output.mirror=Mirror::right;
    if (token("mirror")=="off") output.mirror=Mirror::off;
    output.seated=boolean("seated",output.seated);
    output.continuous=boolean("continuous",output.continuous);
    output.roomScale=boolean("roomScale",output.roomScale);
    output.snap=boolean("snap",output.snap);
    output.teleportEnabled=boolean("teleport",output.teleportEnabled);
    output.teleportPreview=boolean("teleportPreview",output.teleportPreview);
    output.haptics=boolean("haptics",output.haptics);
    output.interactionHaptics=boolean("interactionHaptics",output.interactionHaptics);
    output.replicateTracking=boolean("replicateTracking",output.replicateTracking);
    output.pointerVisible=boolean("pointerVisible",output.pointerVisible);
    output.height=number("height",output.height,0.75f,2.3f);
    ReadLocomotion(node,output);
    output.reach=number("reach",output.reach,0.5f,8);
    output.nearReach=number("nearReach",output.nearReach,0.15f,1);
    output.travel=number("travel",output.travel,1,12);
    output.interactionOffset=number("interactionOffset",output.interactionOffset,-0.25f,0.25f);
    if (token("desktopCamera")=="follow") output.desktopFirstPerson=false;
    if (token("desktopCamera")=="first") output.desktopFirstPerson=true;
    output.lookSensitivity=number("lookSensitivity",output.lookSensitivity,0.02f,1.0f);
    output.firstPersonBody=boolean("firstPersonBody",output.firstPersonBody);
    output.eyeUp=number("eyeUp",output.eyeUp,-0.3f,0.4f);
    output.eyeAhead=number("eyeAhead",output.eyeAhead,-0.3f,0.4f);
    output.crouchDepth=number("crouchDepth",output.crouchDepth,0.0f,0.8f);
    output.leanDistance=number("leanDistance",output.leanDistance,0.0f,0.6f);
    output.select=button("select",output.select);
    output.grab=button("grab",output.grab);
    output.teleport=button("teleportButton",output.teleport);
    output.systemMenu=button("systemMenu",output.systemMenu);
    ReadControls(node,output);
    output.actions=ParseActions(node.getProperty("actions").toString());
    return output;
}
inline juce::ValueTree WriteSettings(const engine::vr::GameplaySettings& s)
{
    using namespace engine::vr;
    juce::ValueTree node("GameplayPresentation");
    const auto write=[&](const char* key,juce::var value){node.setProperty(key,std::move(value),nullptr);};
    const auto button=[](Button v) {
        switch (v) {
            case Button::trigger: return "trigger";
            case Button::grip: return "grip";
            case Button::primary: return "primary";
            case Button::secondary: return "secondary";
            case Button::menu: return "menu";
        }
        return "trigger";
    };
    write("presentation",juce::String(Description(s.presentation).data()));
    write("heading",s.heading==Heading::world ? "world" : s.heading==Heading::controller ? "controller" : "headset");
    write("mirror",s.mirror==Mirror::off ? "off" : s.mirror==Mirror::right ? "right" : "left");
    write("seated",s.seated); write("continuous",s.continuous); write("roomScale",s.roomScale);
    write("snap",s.snap); write("teleport",s.teleportEnabled); write("teleportPreview",s.teleportPreview); write("haptics",s.haptics); write("interactionHaptics",s.interactionHaptics);
    write("replicateTracking",s.replicateTracking); write("pointerVisible",s.pointerVisible);
    write("height",s.height);
    for (const auto& field : kLocomotionFields) write(field.name,s.*field.member);
    write("reach",s.reach); write("nearReach",s.nearReach); write("travel",s.travel); write("interactionOffset",s.interactionOffset);
    write("select",button(s.select)); write("grab",button(s.grab)); write("teleportButton",button(s.teleport));
    write("systemMenu",button(s.systemMenu));
    write("actions",WriteActions(s.actions));
    write("moveHand",s.moveHand==Hand::right ? "right" : "left");
    write("moveStyle",s.moveTurns ? "turn" : "strafe");
    write("pointerHand",s.pointerHand==Hands::left ? "left" : s.pointerHand==Hands::right ? "right" : "both");
    write("desktopCamera",s.desktopFirstPerson ? "first" : "follow");
    write("lookSensitivity",s.lookSensitivity);
    write("firstPersonBody",s.firstPersonBody);
    write("eyeUp",s.eyeUp); write("eyeAhead",s.eyeAhead);
    write("crouchDepth",s.crouchDepth); write("leanDistance",s.leanDistance);
    return node;
}
}
