#include "VrProtocol.h"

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
}
Message EncodeTracking(const engine::vr::Tracking& source)
{
    return Object({{"head",Pack(source.headValid ? std::optional(source.head) : std::nullopt)},
        {"leftAim",Pack(source.aim[0])},{"rightAim",Pack(source.aim[1])},
        {"leftGrip",Pack(source.grip[0])},{"rightGrip",Pack(source.grip[1])}});
}
bool DecodeTracking(const Message& message,engine::vr::Tracking& target)
{
    if (!ExactFields(message,{"head","leftAim","rightAim","leftGrip","rightGrip"})) return false;
    engine::vr::Tracking output;
    std::optional<engine::vr::Pose> head;
    if (!Unpack(Get(message,"head"),head) || !Unpack(Get(message,"leftAim"),output.aim[0])
        || !Unpack(Get(message,"rightAim"),output.aim[1]) || !Unpack(Get(message,"leftGrip"),output.grip[0])
        || !Unpack(Get(message,"rightGrip"),output.grip[1])) return false;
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
    }
    return "";
}
std::optional<engine::vr::Command> ParseVrCommand(const juce::String& name)
{
    using engine::vr::Command;
    for (const auto command : {Command::select,Command::grab,Command::release,Command::teleport})
        if (name==CommandName(command)) return command;
    return {};
}
}
