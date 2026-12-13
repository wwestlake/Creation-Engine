#include "GameplayProtocol.h"

#include <juce_cryptography/juce_cryptography.h>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>

namespace ce::gameplay
{
Message Compatibility::Encode() const
{
    juce::Array<juce::var> list;
    for (const auto& layer : layers) list.add(layer);
    return Object({{"application",application},{"version",version},{"content",content},{"layers",list}});
}
namespace
{
std::optional<juce::StringArray> Layers(const Message& value)
{
    const auto list=Get(value,"layers");
    if (!list.isArray() || list.getArray()->size()>256) return std::nullopt;
    juce::StringArray result;
    for (const auto& item : *list.getArray()) {
        if (!item.isString() || item.toString().length()>256) return std::nullopt;
        result.add(item.toString());
    }
    return result;
}
juce::String LayerName(const juce::String& identity) { return identity.upToFirstOccurrenceOf("#",false,false); }
}
bool Compatibility::Matches(const Message& value) const
{
    const auto theirs=Layers(value);
    return ExactFields(value,{"application","version","content","layers"}) && theirs && *theirs==layers &&
        Get(value,"application")==juce::var(application) &&
        Get(value,"version")==juce::var(version) && Get(value,"content")==juce::var(content);
}
juce::String Compatibility::Mismatch(const Message& value) const
{
    if (Matches(value)) return {};
    if (!value.isObject()) return "The other side sent no game identity.";
    if (Get(value,"application").toString()!=application) return "The other side runs a different application.";
    if (Get(value,"version").toString()!=version)
        return "The other side runs version "+Get(value,"version").toString()+"; this side runs "+version+".";
    const auto theirs=Layers(value);
    if (!theirs) return "The other side sent an invalid content layer list.";
    juce::StringArray onlyHere, onlyThere, differ;
    for (const auto& mine : layers) {
        const auto name=LayerName(mine), id=name.upToFirstOccurrenceOf("@",false,false);
        bool found=false;
        for (const auto& other : *theirs) {
            if (other.upToFirstOccurrenceOf("@",false,false)!=id) continue;
            found=true;
            if (other!=mine) differ.add(id+" ("+name.fromFirstOccurrenceOf("@",false,false)+" here, "+
                                        LayerName(other).fromFirstOccurrenceOf("@",false,false)+" there"+
                                        (LayerName(other)==name ? ", different files" : "")+")");
        }
        if (!found) onlyHere.add(name);
    }
    for (const auto& other : *theirs) {
        const auto id=other.upToFirstOccurrenceOf("@",false,false);
        bool found=false;
        for (const auto& mine : layers) if (mine.upToFirstOccurrenceOf("@",false,false)==id) found=true;
        if (!found) onlyThere.add(LayerName(other));
    }
    juce::StringArray parts;
    if (onlyThere.size()>0) parts.add("missing here: "+onlyThere.joinIntoString(", "));
    if (onlyHere.size()>0) parts.add("not on the other side: "+onlyHere.joinIntoString(", "));
    if (differ.size()>0) parts.add("different: "+differ.joinIntoString(", "));
    if (parts.isEmpty() && *theirs!=layers) parts.add("the same layers in a different load order");
    if (parts.isEmpty()) return "The base game content differs (a different build of the game).";
    return "Content layers do not match: "+parts.joinIntoString("; ")+".";
}
Message Object(std::initializer_list<std::pair<const char*, Message>> fields)
{
    auto object = juce::DynamicObject::Ptr(new juce::DynamicObject);
    for (const auto& [key, value] : fields) object->setProperty(key, value);
    return object.get();
}

Message Get(const Message& message, const char* property)
{
    return message.getProperty(property, {});
}

void Put(Message& message, const char* property, Message value)
{
    message.getDynamicObject()->setProperty(property, std::move(value));
}

std::optional<Message> Decode(std::string_view wire, std::size_t limit)
{
    if (wire.empty() || wire.size() > limit || wire.find('\0') != std::string_view::npos)
        return {};
    if (!juce::CharPointer_UTF8::isValidString(wire.data(), static_cast<int>(wire.size())))
        return {};

    // Bound JSON nesting before handing network input to the recursive parser.
    int depth = 0;
    bool quoted = false;
    bool escaped = false;
    bool complete = false;
    for (const char ch : wire) {
        if (complete) {
            if (ch != ' ' && ch != '\n' && ch != '\r' && ch != '\t') return {};
            continue;
        }
        if (escaped) { escaped = false; continue; }
        if (quoted && ch == '\\') { escaped = true; continue; }
        if (ch == '"') { quoted = !quoted; continue; }
        if (quoted) continue;
        if ((ch == '[' || ch == '{') && ++depth > 12) return {};
        if (ch == ']' || ch == '}') {
            if (--depth < 0) return {};
            complete = depth == 0;
        }
    }
    if (!complete || depth != 0 || quoted) return {};
    Message message;
    if (!juce::JSON::parse(juce::String::fromUTF8(wire.data(), static_cast<int>(wire.size())), message).wasOk()
        || message.getDynamicObject() == nullptr)
        return {};
    return message;
}

std::string Encode(const Message& message)
{
    return juce::JSON::toString(message, true).toStdString();
}

bool ExactFields(const Message& message, std::initializer_list<const char*> fields)
{
    const auto* object = message.getDynamicObject();
    if (object == nullptr || object->getProperties().size() != static_cast<int>(fields.size())) return false;
    for (const auto* key : fields)
        if (!object->hasProperty(key)) return false;
    return true;
}

std::optional<std::int64_t> Integer(const Message& value, std::int64_t low, std::int64_t high)
{
    if (!value.isInt() && !value.isInt64()) return {};
    const auto result = static_cast<std::int64_t>(static_cast<juce::int64>(value));
    if (result < low || result > high) return {};
    return result;
}

std::optional<juce::String> Text(const Message& value, int maximum, bool allowEmpty)
{
    if (!value.isString()) return {};
    const auto text = value.toString();
    if ((!allowEmpty && text.isEmpty()) || text.getNumBytesAsUTF8() > static_cast<std::size_t>(maximum)) return {};
    return text;
}

bool Identifier(const juce::String& value, int maximum)
{
    if (value.isEmpty() || value.length() > maximum) return false;
    for (auto position = value.getCharPointer(); !position.isEmpty();) {
        const auto c = position.getAndAdvance();
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')
              || c == '.' || c == '-' || c == '_'))
            return false;
    }
    return true;
}

std::optional<double> Number(const Message& value, double limit)
{
    if (!value.isDouble() && !value.isInt() && !value.isInt64()) return {};
    const auto result = static_cast<double>(value);
    if (!std::isfinite(result) || std::abs(result) > limit) return {};
    return result;
}

std::optional<Arguments> DecodeArguments(const Message& list, const ArgumentLimits& limits)
{
    const auto* array = list.getArray();
    if (array == nullptr || static_cast<std::size_t>(array->size()) > limits.count) return {};
    Arguments result;
    result.reserve(static_cast<std::size_t>(array->size()));
    std::size_t elements = 0, bytes = 0;
    const auto spendBytes = [&](std::size_t count) { bytes += count; return bytes <= limits.bytes; };
    for (const auto& value : *array) {
        if (value.isBool()) {
            if (!spendBytes(8)) return {};
            result.push_back(Argument::Boolean(static_cast<bool>(value)));
        } else if (value.isInt() || value.isInt64()) {
            if (!spendBytes(8)) return {};
            result.push_back(Argument::Integer(static_cast<juce::int64>(value)));
        } else if (value.isDouble()) {
            const auto number = static_cast<double>(value);
            if (!std::isfinite(number) || !spendBytes(8)) return {};
            result.push_back(Argument::Number(number));
        } else if (value.isString()) {
            const auto text = value.toString();
            const auto size = text.getNumBytesAsUTF8();
            if (size > limits.textBytes || text.containsChar(0) || !spendBytes(size)) return {};
            result.push_back(Argument::Text(text.toStdString()));
        } else if (const auto* numbers = value.getArray()) {
            const auto length = static_cast<std::size_t>(numbers->size());
            elements += length;
            if (length == 0 || elements > limits.elements || !spendBytes(length * 8)) return {};
            bool allIntegers = true;
            for (const auto& element : *numbers) {
                if (element.isInt() || element.isInt64()) continue;
                if (!element.isDouble() || !std::isfinite(static_cast<double>(element))) return {};
                allIntegers = false;
            }
            if (allIntegers) {
                std::vector<std::int64_t> integers;
                integers.reserve(static_cast<std::size_t>(numbers->size()));
                for (const auto& element : *numbers) integers.push_back(static_cast<juce::int64>(element));
                result.push_back(Argument::Integers(std::move(integers)));
            } else {
                std::vector<float> floats;
                floats.reserve(static_cast<std::size_t>(numbers->size()));
                for (const auto& element : *numbers) {
                    const auto narrowed = static_cast<float>(static_cast<double>(element));
                    if (!std::isfinite(narrowed)) return {};
                    floats.push_back(narrowed);
                }
                result.push_back(Argument::Floats(std::move(floats)));
            }
        } else {
            return {};
        }
    }
    return result;
}

Message EncodeTransientEvent(const TransientEvent& event)
{
    return Object({{"type", "event"}, {"seq", Message(static_cast<juce::int64>(event.sequence))},
                   {"tick", Message(static_cast<juce::int64>(event.tick))},
                   {"name", juce::String::fromUTF8(event.name.data(), static_cast<int>(event.name.size()))},
                   {"args", EncodeArguments(event.arguments)}});
}

std::optional<TransientEvent> DecodeTransientEvent(const Message& message, const ArgumentLimits& limits)
{
    if (!ExactFields(message, {"type", "seq", "tick", "name", "args"})) return std::nullopt;
    const auto sequence = Integer(Get(message, "seq"), 1, std::numeric_limits<std::int64_t>::max());
    const auto tick = Integer(Get(message, "tick"), 0, std::numeric_limits<std::int64_t>::max());
    const auto name = Text(Get(message, "name"), 64);
    if (!sequence || !tick || !name || !Identifier(*name)) return std::nullopt;
    auto arguments = DecodeArguments(Get(message, "args"), limits);
    if (!arguments) return std::nullopt;
    return TransientEvent{*sequence, *tick, name->toStdString(), std::move(*arguments)};
}

Message EncodeArguments(const Arguments& arguments)
{
    juce::Array<Message> list;
    for (const auto& argument : arguments) {
        using Kind = Argument::Kind;
        switch (argument.kind) {
        case Kind::integer: list.add(Message(static_cast<juce::int64>(argument.integer))); break;
        case Kind::number: list.add(Message(argument.number)); break;
        case Kind::boolean: list.add(Message(argument.boolean)); break;
        case Kind::text: list.add(Message(juce::String::fromUTF8(argument.text.data(), static_cast<int>(argument.text.size())))); break;
        case Kind::floats: {
            juce::Array<Message> values;
            for (const auto value : argument.floats) values.add(Message(static_cast<double>(value)));
            list.add(Message(values));
            break;
        }
        case Kind::integers: {
            juce::Array<Message> values;
            for (const auto value : argument.integers) values.add(Message(static_cast<juce::int64>(value)));
            list.add(Message(values));
            break;
        }
        }
    }
    return Message(list);
}

juce::String MakeProof(const juce::String& secret, const juce::String& challenge,
                        const juce::String& world, const juce::String& player)
{
    const auto text = "djehuti-gameplay-auth-v1\n" + challenge + "\n" + world + "\n" + player;
    const auto key = secret.toStdString();
    std::array<std::uint8_t, 64> block{};
    if (key.size() > block.size()) {
        const auto digest = juce::SHA256(key.data(), key.size()).getRawData();
        std::memcpy(block.data(), digest.getData(), digest.getSize());
    } else {
        std::memcpy(block.data(), key.data(), key.size());
    }

    std::array<std::uint8_t, 64> inner{}, outer{};
    for (std::size_t i = 0; i < block.size(); ++i) {
        inner[i] = block[i] ^ 0x36;
        outer[i] = block[i] ^ 0x5c;
    }
    juce::MemoryBlock first(inner.data(), inner.size());
    first.append(text.toRawUTF8(), text.getNumBytesAsUTF8());
    const auto digest = juce::SHA256(first).getRawData();
    juce::MemoryBlock second(outer.data(), outer.size());
    second.append(digest.getData(), digest.getSize());
    return juce::SHA256(second).toHexString();
}

bool VerifyProof(const juce::String& expected, const juce::String& received)
{
    const auto left = expected.toStdString();
    const auto right = received.toStdString();
    if (left.size() != 64 || right.size() != left.size()) return false;
    int difference = 0;
    for (std::size_t i = 0; i < left.size(); ++i)
        difference |= static_cast<unsigned char>(left[i]) ^ static_cast<unsigned char>(right[i]);
    return difference == 0;
}
} // namespace ce::gameplay
