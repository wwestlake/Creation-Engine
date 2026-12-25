#include "VrProtocol.h"
#include <algorithm>
#include <cmath>

namespace ce::gameplay
{
namespace
{
Message Pack(const std::optional<engine::vr::Pose>& pose)
{
    juce::Array<Message> values;
    if (pose) {
        const auto& p=*pose;
        for (auto v : {p.position.x,p.position.y,p.position.z,p.orientation.x,p.orientation.y,p.orientation.z,p.orientation.w})
            values.add(static_cast<double>(v));
    }
    return Message(values);
}
bool Unpack(const Message& value,std::optional<engine::vr::Pose>& output)
{
    const auto* fields=value.getArray();
    if (!fields) return false;
    if (fields->isEmpty()) { output.reset(); return true; }
    if (fields->size()!=7) return false;
    std::array<float,7> scalars{};
    for (int i=0;i<7;++i) {
        const auto decoded=Number((*fields)[i],i<3 ? 4.0 : 1.0);
        if (!decoded) return false;
        scalars[static_cast<std::size_t>(i)]=static_cast<float>(*decoded);
    }
    engine::vr::Pose pose{{scalars[0],scalars[1],scalars[2]}, {scalars[3],scalars[4],scalars[5],scalars[6]}};
    if (!engine::vr::ValidPose(pose,4.0f)) return false;
    const auto magnitude=std::sqrt(scalars[3]*scalars[3]+scalars[4]*scalars[4]+scalars[5]*scalars[5]+scalars[6]*scalars[6]);
    pose.orientation={scalars[3]/magnitude,scalars[4]/magnitude,scalars[5]/magnitude,scalars[6]/magnitude};
    output=pose;
    return true;
}
// Finger curl { trigger, grip }, 0..1, in hundredths: a hand's fingers need no more precision than that.
Message PackCurl(const std::array<float,2>& curl)
{
    juce::Array<Message> values;
    for (const auto v : curl) values.add(static_cast<double>(std::round(std::clamp(v,0.0f,1.0f)*100.0f)/100.0f));
    return Message(values);
}
bool UnpackCurl(const Message& value,std::array<float,2>& output)
{
    const auto* fields=value.getArray();
    if (!fields || fields->size()!=2) return false;
    for (int i=0;i<2;++i) {
        const auto decoded=Number((*fields)[i],1.0);
        if (!decoded || *decoded<0.0) return false;
        output[static_cast<std::size_t>(i)]=static_cast<float>(*decoded);
    }
    return true;
}
Message PackMotion(const std::optional<engine::vr::Motion>& motion)
{
    juce::Array<Message> values;
    if (motion)
        for (auto v : {motion->linear.x,motion->linear.y,motion->linear.z,motion->angular.x,motion->angular.y,motion->angular.z})
            values.add(static_cast<double>(v));
    return Message(values);
}
// Hand velocity is bounded: a few tens of metres per second and a few hundred radians per second are already implausible.
bool UnpackMotion(const Message& value,std::optional<engine::vr::Motion>& output)
{
    const auto* fields=value.getArray();
    if (!fields) return false;
    if (fields->isEmpty()) { output.reset(); return true; }
    if (fields->size()!=6) return false;
    std::array<float,6> scalars{};
    for (int i=0;i<6;++i) {
        const auto decoded=Number((*fields)[i],i<3 ? 40.0 : 300.0);
        if (!decoded) return false;
        scalars[static_cast<std::size_t>(i)]=static_cast<float>(*decoded);
    }
    output=engine::vr::Motion{{scalars[0],scalars[1],scalars[2]},{scalars[3],scalars[4],scalars[5]}};
    return true;
}
}
Message EncodeTracking(const engine::vr::Tracking& source)
{
    return Object({{"head",Pack(source.headValid ? std::optional(source.head) : std::nullopt)},
        {"leftAim",Pack(source.aim[0])},{"rightAim",Pack(source.aim[1])},
        {"leftGrip",Pack(source.grip[0])},{"rightGrip",Pack(source.grip[1])},
        {"leftMotion",PackMotion(source.motion[0])},{"rightMotion",PackMotion(source.motion[1])},
        {"leftCurl",PackCurl(source.curl[0])},{"rightCurl",PackCurl(source.curl[1])}});
}
bool DecodeTracking(const Message& message,engine::vr::Tracking& target)
{
    if (!ExactFields(message,{"head","leftAim","rightAim","leftGrip","rightGrip","leftMotion","rightMotion","leftCurl","rightCurl"})) return false;
    engine::vr::Tracking output;
    std::optional<engine::vr::Pose> head;
    if (!Unpack(Get(message,"head"),head) || !Unpack(Get(message,"leftAim"),output.aim[0])
        || !Unpack(Get(message,"rightAim"),output.aim[1]) || !Unpack(Get(message,"leftGrip"),output.grip[0])
        || !Unpack(Get(message,"rightGrip"),output.grip[1]) || !UnpackMotion(Get(message,"leftMotion"),output.motion[0])
        || !UnpackMotion(Get(message,"rightMotion"),output.motion[1])
        || !UnpackCurl(Get(message,"leftCurl"),output.curl[0]) || !UnpackCurl(Get(message,"rightCurl"),output.curl[1])) return false;
    if (head) {
        output.headValid=true;
        output.head=*head;
        for (const auto& hand : output.aim)
            if (hand && engine::vr::Length(engine::vr::Subtract(hand->position,head->position))>2.25f) return false;
        for (const auto& hand : output.grip)
            if (hand && engine::vr::Length(engine::vr::Subtract(hand->position,head->position))>2.25f) return false;
    } else if (output.aim[0] || output.aim[1] || output.grip[0] || output.grip[1]) return false;
    target=output;
    return true;
}
const char* CommandName(engine::vr::Command command)
{
    using engine::vr::Command;
    switch (command) {
        case Command::select:return "select";
        case Command::grab:return "grab";
        case Command::release:return "release";
        case Command::teleport:return "teleport";
        case Command::action:return "action";
    }
    return "";
}
std::optional<engine::vr::Command> ParseVrCommand(const juce::String& name)
{
    using engine::vr::Command;
    for (const auto command : {Command::select,Command::grab,Command::release,Command::teleport,Command::action})
        if (name==CommandName(command)) return command;
    return {};
}
}
