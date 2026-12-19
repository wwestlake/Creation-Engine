#include "GameUi.h"

#include <algorithm>
#include <cmath>
#include <set>

namespace ce::gameui
{
namespace
{
using juce::Array;

var point(Point value) { return var(Array<var>{value.x, value.y}); }
var vector(Vec3 value) { return var(Array<var>{value.x, value.y, value.z}); }
double axis(const var& value, int index, double fallback)
{
    const auto* items = value.getArray();
    if (items == nullptr || index >= items->size() || !compatible("number", (*items)[index])) return fallback;
    return static_cast<double>((*items)[index]);
}
Point readPoint(const var& value, Point fallback) { return {axis(value, 0, fallback.x), axis(value, 1, fallback.y)}; }
Vec3 readVector(const var& value, Vec3 fallback)
{
    return {axis(value, 0, fallback.x), axis(value, 1, fallback.y), axis(value, 2, fallback.z)};
}

bool nodesFrom(const var& data, std::vector<Node>& nodes, String& error)
{
    const auto* entries = data.getArray();
    if (entries == nullptr || entries->size() > maximumNodes) {
        error = "A component list is missing or exceeds the component limit.";
        return false;
    }
    for (const auto& row : *entries) {
        if (!row.isObject()) { error = "A component is missing its properties."; return false; }
        nodes.push_back({text(row, "id"), text(row, "parent"), text(row, "kind"), text(row, "style"),
                         get(row, "properties"), get(row, "events"), get(row, "bindings")});
    }
    return true;
}

var writeNodes(const std::vector<Node>& nodes)
{
    Array<var> result;
    for (const auto& node : nodes) {
        auto data = object();
        put(data, "id", node.id);
        put(data, "kind", node.kind);
        if (node.parent.isNotEmpty()) put(data, "parent", node.parent);
        if (node.style.isNotEmpty()) put(data, "style", node.style);
        if (node.properties.isObject()) put(data, "properties", node.properties);
        if (node.events.isObject()) put(data, "events", node.events);
        if (node.bindings.isObject()) put(data, "bindings", node.bindings);
        result.add(data);
    }
    return var(result);
}

bool validateNodes(const Definition& def, const std::vector<Node>& nodes, String& error)
{
    std::map<String, String> parents;
    for (const auto& node : nodes) {
        if (checkId(node.id) && parents.contains(node.id)) {
            error = "Repeated component ID " + node.id;
            return false;
        }
        if (!checkId(node.id) || !parents.emplace(node.id, node.parent).second
            || (std::find(kinds().begin(), kinds().end(), node.kind) == kinds().end()
                && !def.composites.contains(node.kind))) {
            error = "Invalid component ID or kind in " + node.id;
            return false;
        }
        if (node.style.isNotEmpty() && !get(def.styles, node.style.toRawUTF8()).isObject()) {
            error = "Missing component style " + node.style;
            return false;
        }
        for (auto value : {node.properties, node.events, node.bindings}) {
            if (!value.isVoid() && !value.isObject()) { error = "Invalid maps in " + node.id; return false; }
        }
        if (const auto* properties = node.properties.getDynamicObject()) {
            for (const auto& p : properties->getProperties()) {
                const auto type = propertyType(p.name.toString());
                if (type.isNotEmpty() && !compatible(type, p.value)) {
                    error = "Invalid property " + node.id + "." + p.name.toString();
                    return false;
                }
            }
        }
        if (const auto* events = node.events.getDynamicObject()) {
            for (const auto& e : events->getProperties()) {
                if (!e.value.isString() || !checkId(e.value.toString())) {
                    error = "Invalid event handler in " + node.id;
                    return false;
                }
            }
        }
        if (const auto* bindings = node.bindings.getDynamicObject()) {
            for (const auto& b : bindings->getProperties()) {
                const auto type = text(b.value, "type");
                const auto property = propertyType(b.name.toString());
                const auto conversion = text(b.value, "conversion");
                const bool validType = type == "text" || type == "number" || type == "bool" || type == "resource";
                if (!validType || !checkId(text(b.value, "source")) || property.isEmpty()
                    || (type != property && !(conversion == "text" && property == "text" && !flag(b.value, "write")))) {
                    error = "Incompatible binding " + node.id + "." + b.name.toString();
                    return false;
                }
            }
        }
    }
    for (const auto& [id, parent] : parents) {
        auto current = parent;
        std::set<String> visited{id};
        while (current.isNotEmpty()) {
            const auto found = parents.find(current);
            if (found == parents.end() || !visited.insert(current).second || visited.size() > 32) {
                error = "Missing parent or invalid hierarchy at " + id;
                return false;
            }
            current = found->second;
        }
    }
    return true;
}
}

var object() { return var(new juce::DynamicObject()); }
var get(const var& value, const char* key) { return key && *key ? value.getProperty(juce::Identifier(key), {}) : var{}; }
void put(var& destination, const String& key, var value)
{
    if (!destination.isObject()) destination = object();
    destination.getDynamicObject()->setProperty(juce::Identifier(key), std::move(value));
}
bool flag(const var& options, const char* key, bool fallback)
{
    const auto value = get(options, key);
    return value.isBool() ? static_cast<bool>(value) : fallback;
}
double number(const var& options, const char* key, double fallback)
{
    const auto value = get(options, key);
    return compatible("number", value) ? static_cast<double>(value) : fallback;
}
String text(const var& options, const char* key, const String& fallback)
{
    const auto value = get(options, key);
    return value.isString() ? value.toString() : fallback;
}
const std::vector<String>& kinds()
{
    static const std::vector<String> items{"panel", "label", "image", "button", "input", "checkbox", "toggle",
        "radio", "slider", "progress", "list", "scroll", "dropdown", "tabs", "dialog", "tooltip"};
    return items;
}
bool checkId(const String& value)
{
    return value.isNotEmpty() && value.length() <= 96
        && value.containsOnly("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.");
}
bool assetReference(const String& value)
{
    if (value.isEmpty()) return true;
    auto remainder = value.startsWith("asset:") ? value.substring(6) : value;
    if (remainder.startsWithChar('/') || remainder.containsAnyOf("\\:") || remainder.contains("..")) return false;
    return remainder.length() <= 512 && !remainder.containsChar(0) && remainder.trim() == remainder;
}
String appendId(const String& basis, const std::vector<Node>& nodes)
{
    const auto available = [&](const String& value) {
        return std::none_of(nodes.begin(), nodes.end(), [&](const auto& node) { return node.id == value; });
    };
    auto name = basis.substring(0, 75);
    if (available(name)) return name;
    for (int i = 2; i <= static_cast<int>(maximumNodes) + 1; ++i)
        if (auto candidate = name + "-" + String(i); available(candidate)) return candidate;
    return juce::Uuid().toString();
}
String propertyType(const String& key)
{
    static const juce::StringArray numbers{"x","y","width","height","minWidth","minHeight","maxWidth","maxHeight",
        "padding","margin","gap","columns","fontSize","radii","borderWidth","opacity","minimum","maximum","value",
        "left","top","right","bottom","rowHeight","index","selectedIndex"};
    static const juce::StringArray booleans{"visible","enabled","clip","relative","checked","modal","controlsInput",
        "autoWidth","autoHeight","virtualKeyboard","dropTarget"};
    static const juce::StringArray strings{"text","placeholder","layout","align","group","background","foreground",
        "border","request","target","description","tab","class","valueText","tooltip","dragPayload"};
    if (numbers.contains(key)) return "number";
    if (booleans.contains(key)) return "bool";
    if (strings.contains(key)) return "text";
    if (key == "font" || key == "image" || key == "icon" || key == "texture") return "resource";
    if (key == "items") return "list";
    return {};
}
bool compatible(const String& type, const var& value)
{
    if (type == "bool") return value.isBool();
    if (type == "text") return value.isString() && value.toString().length() <= 16384;
    if (type == "resource") return value.isString() && assetReference(value.toString());
    if (type == "list") {
        const auto* values = value.getArray();
        return values != nullptr && values->size() <= 512 && std::all_of(values->begin(), values->end(),
            [](const auto& item) { return compatible("text", item); });
    }
    if (type == "number") {
        if (!(value.isInt() || value.isInt64() || value.isDouble())) return false;
        const auto number = static_cast<double>(value);
        return std::isfinite(number) && std::abs(number) <= 1000000.0;
    }
    return false;
}
var defaultProperties(const String& kind)
{
    auto result = object();
    put(result, "x", 20);
    put(result, "y", 20);
    put(result, "width", kind == "panel" || kind == "dialog" ? 300 : 144);
    put(result, "height", kind == "panel" || kind == "dialog" ? 190 : 37);
    put(result, "text", kind == "panel" || kind == "image" ? String{} : kind.toUpperCase());
    if (kind == "input") { put(result, "text", ""); put(result,"placeholder","Type here"); }
    if (kind == "list" || kind == "dropdown" || kind == "tabs") put(result, "items", var(Array<var>{"First", "Second"}));
    if (kind == "dialog") put(result, "modal", true);
    return result;
}
bool validate(const Definition& definition, String& error)
{
    if (!assetReference(definition.script) || definition.interfaces.size() > 32 || definition.composites.size() > 64) {
        error = "Invalid script reference or too many interfaces or composites.";
        return false;
    }
    for (const auto& [id, nodes] : definition.composites) {
        if (!checkId(id) || std::find(kinds().begin(), kinds().end(), id) != kinds().end()
            || nodes.size() > maximumNodes || !validateNodes(definition, nodes, error)) {
            if (error.isEmpty()) error = "Invalid composite " + id;
            return false;
        }
        for (const auto& node : nodes) {
            if (definition.composites.contains(node.kind)) {
                error = "Composite " + id + " contains another composite. Use nested standard controls inside a composite.";
                return false;
            }
        }
    }
    std::set<String> ids;
    for (const auto& item : definition.interfaces) {
        if (!checkId(item.id) || !ids.insert(item.id).second || (item.mode != "screen" && item.mode != "hud" && item.mode != "world")
            || !std::isfinite(item.extent.x) || !std::isfinite(item.extent.y)
            || item.extent.x < 1 || item.extent.x > 8192 || item.extent.y < 1 || item.extent.y > 8192
            || (item.vrAttachment!="world" && item.vrAttachment!="player" && item.vrAttachment!="head"
                && item.vrAttachment!="left" && item.vrAttachment!="right")
            || !std::isfinite(item.vrScale) || item.vrScale<0.10 || item.vrScale>4
            || (item.style.isNotEmpty() && !get(definition.styles,item.style.toRawUTF8()).isObject())
            || (!item.anchor.isEmpty() && !checkId(item.anchor)) || item.nodes.size() > maximumNodes
            || !validateNodes(definition, item.nodes, error)) {
            error = error.isEmpty() ? "Invalid canvas " + item.id : "Canvas " + item.id + ": " + error;
            return false;
        }
        std::set<String> expanded;
        for (const auto& node : item.nodes) expanded.insert(node.id);
        for (const auto& node : item.nodes) {
            const auto found = definition.composites.find(node.kind);
            if (found == definition.composites.end()) continue;
            for (const auto& member : found->second) {
                const auto qualified=node.id+"."+member.id;
                if (!checkId(qualified) || !expanded.insert(qualified).second || expanded.size()>maximumNodes) {
                    error="Composite instances exceed the component limit or contain duplicate IDs.";
                    return false;
                }
            }
        }
    }
    error.clear();
    return true;
}
bool decode(const String& json, Definition& output, String& error)
{
    var data;
    if (json.getNumBytesAsUTF8() > 2 * 1024 * 1024 || !juce::JSON::parse(json, data).wasOk()
        || !data.isObject() || number(data, "version") != 1) {
        error = "Invalid or unsupported interface definition.";
        return false;
    }
    Definition parsed;
    parsed.script = text(data, "script");
    parsed.styles = get(data, "styles");
    parsed.classes = get(data, "classes");
    if (const auto composites = get(data, "composites"); composites.isObject()) {
        for (const auto& entry : composites.getDynamicObject()->getProperties()) {
            if (!nodesFrom(entry.value, parsed.composites[entry.name.toString()], error)) return false;
        }
    }
    const auto canvases = get(data, "interfaces");
    if (const auto* array = canvases.getArray()) {
        if (array->size() > 32) { error = "Too many interface definitions."; return false; }
        for (const auto& row : *array) {
            Interface item;
            item.id = text(row, "id");
            item.mode = text(row, "mode", "screen");
            item.extent = readPoint(get(row, "extent"), item.extent);
            item.layer = static_cast<int>(number(row, "layer"));
            item.automatic = flag(row, "automatic", true);
            item.stretch = flag(row, "stretch");
            item.anchor = text(row, "anchor");
            item.vrAttachment=text(row,"vrAttachment","world");
            item.vrScale=number(row,"vrScale",1);
            item.vrInteractive=flag(row,"vrInteractive",true);
            item.style = text(row, "style");
            item.plane.origin = readVector(get(row, "origin"), item.plane.origin);
            item.plane.across = readVector(get(row, "across"), item.plane.across);
            item.plane.down = readVector(get(row, "down"), item.plane.down);
            if (!nodesFrom(get(row, "nodes"), item.nodes, error)) return false;
            parsed.interfaces.push_back(std::move(item));
        }
    } else {
        error = "The package has no interfaces array.";
        return false;
    }
    if (!validate(parsed, error)) return false;
    output = std::move(parsed);
    return true;
}
String encode(const Definition& definition)
{
    auto data = object();
    put(data, "version", 1);
    if (definition.script.isNotEmpty()) put(data, "script", definition.script);
    if (definition.styles.isObject()) put(data, "styles", definition.styles);
    if (definition.classes.isObject()) put(data, "classes", definition.classes);
    auto components = object();
    for (const auto& [name, nodes] : definition.composites) put(components, name, writeNodes(nodes));
    if (!definition.composites.empty()) put(data, "composites", components);
    Array<var> items;
    for (const auto& interface : definition.interfaces) {
        auto row = object();
        put(row, "id", interface.id);
        put(row, "mode", interface.mode);
        put(row, "extent", point(interface.extent));
        put(row, "layer", interface.layer);
        put(row, "automatic", interface.automatic);
        put(row, "stretch", interface.stretch);
        if (interface.style.isNotEmpty()) put(row, "style", interface.style);
        if (interface.vrAttachment!="world") put(row,"vrAttachment",interface.vrAttachment);
        if (interface.vrScale!=1) put(row,"vrScale",interface.vrScale);
        if (!interface.vrInteractive) put(row,"vrInteractive",false);
        if (interface.mode == "world" || interface.vrAttachment!="world") {
            if (interface.anchor.isNotEmpty()) put(row, "anchor", interface.anchor);
            put(row, "origin", vector(interface.plane.origin));
            put(row, "across", vector(interface.plane.across));
            put(row, "down", vector(interface.plane.down));
        }
        put(row, "nodes", writeNodes(interface.nodes));
        items.add(row);
    }
    put(data, "interfaces", var(items));
    return juce::JSON::toString(data);
}
}
