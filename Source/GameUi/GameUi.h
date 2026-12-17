#pragma once

#include <juce_core/juce_core.h>

#include <array>
#include <functional>
#include <map>
#include <optional>
#include <vector>

namespace ce::gameui
{
using juce::String;
using juce::var;

struct Point { double x{}, y{}; };
struct Vec3 { double x{}, y{}, z{}; };
struct Rect {
    double x{}, y{}, w{}, h{};
    [[nodiscard]] bool contains(Point point) const;
    [[nodiscard]] Rect intersect(Rect other) const;
};

// The axes describe the full width and height of the plane in world units.
// Coordinates from either a screen pointer or a ray enter the same UI event path.
struct Plane {
    Vec3 origin{}, across{1, 0, 0}, down{0, -1, 0};
    [[nodiscard]] std::optional<Point> intersect(Vec3 rayOrigin, Vec3 rayDirection, Point dimensions) const;
};
struct Placement {
    Rect screen;
    Point extent;
    [[nodiscard]] Point toCanvas(Point screenPoint) const;
    [[nodiscard]] Rect toScreen(Rect canvasRect) const;
    static Placement fit(Rect viewport, Point extent, bool stretch = false);
};

struct Node {
    String id, parent, kind, style;
    var properties, events, bindings;
};
struct Interface {
    String id;
    String mode = "screen";
    Point extent{800, 450};
    int layer{};
    bool automatic = true;
    bool stretch = false;
    String anchor, style;
    String vrAttachment="world";
    double vrScale=1;
    bool vrInteractive=true;
    Plane plane;
    std::vector<Node> nodes;
};
struct Definition {
    var styles;
    var classes;
    std::map<String, std::vector<Node>> composites;
    std::vector<Interface> interfaces;
    String script;
};

constexpr std::size_t maximumNodes = 512;
const std::vector<String>& kinds();
bool checkId(const String& text);
bool assetReference(const String& text);
var get(const var& object, const char* key);
void put(var& object, const String& key, var value);
var object();
bool flag(const var& options, const char* key, bool fallback = false);
double number(const var& options, const char* key, double fallback = 0);
String text(const var& options, const char* key, const String& fallback = {});
String appendId(const String& basis, const std::vector<Node>& nodes);
var defaultProperties(const String& kind);
String propertyType(const String& key);
bool compatible(const String& type, const var& value);

bool decode(const String& json, Definition& result, String& error);
String encode(const Definition& definition);
bool validate(const Definition& definition, String& error);

struct Box {
    String id;
    Rect rect, clip;
    bool enabled{};
};
struct Event {
    String instance, component, name;
    var value;
};
enum class Pointer { move, down, up, wheel, cancel };
enum class Key { next, previous, activate, backspace, dismiss };

class Instance final {
public:
    Instance(String name, Interface source, const Definition& definition);
    const String& id() const { return id_; }
    const Interface& interface() const { return interface_; }
    const std::vector<Box>& boxes() const { return boxes_; }
    const Node* find(const String& id) const;
    var style(const Node& node) const;
    const String& focus() const { return focus_; }
    const String& hovered() const { return hover_; }
    const String& pressed() const { return capture_; }
    double scroll(const String& id) const;
    std::optional<Rect> popupBounds() const;
    const String& popup() const { return popup_; }
    std::uint64_t paintRevision() const { return paintRevision_; }
    bool shown() const { return shown_; }
    void show(bool shown);
    bool configureVr(const var&);
    bool blocksGameplay() const;
    bool isModal() const { return shown_ && modal().isNotEmpty(); }
    bool hasTarget(Point point) const;
    void layout();
    void cancel();
    bool pointer(Pointer type, Point point, double wheel, const std::function<void(const Event&)>& sink);
    bool key(Key key, const std::function<void(const Event&)>& sink);
    bool type(const String& text, const std::function<void(const Event&)>& sink);
    bool replaceInput(const String& text, const std::function<void(const Event&)>& sink);
    bool set(const String& component, const String& key, var value);
    bool create(Node node);
    bool destroy(const String& component);
    bool setStyle(const String& component, const String& style);
    bool setFocus(const String& component);
    bool setOptions(const String& component, const String& newlineSeparatedOptions);
    bool putBinding(const String& component, const String& property, var binding);
    bool putHandler(const String& component, const String& event, const String& handler);
    void applyBindings(const std::map<String, var>& values);
    var inspect() const;

private:
    void arrange(const String& parent, Rect area, Rect clip, bool enabled, int depth);
    std::vector<Node> expand(const std::vector<Node>& nodes, const String& prefix, const String& parent,
                             const var& overrides, int depth) const;
    String target(Point point) const;
    String modal() const;
    bool isDescendant(const String& child, const String& ancestor) const;
    bool interactive(const Node& node) const;
    void trigger(const String& id, const std::function<void(const Event&)>& sink);
    void change(Node& node, const String& key, var value, const std::function<void(const Event&)>& sink);
    Node* edit(const String& id);
    void dirty() { dirty_ = true; ++paintRevision_; }

    String id_;
    Interface interface_;
    var styles_, classes_;
    std::map<String, std::vector<Node>> composites_;
    std::vector<Box> boxes_;
    std::map<String, double> scroll_;
    String focus_, hover_, capture_, popup_;
    std::uint64_t paintRevision_{};
    bool dirty_ = true, shown_ = true;
    std::int64_t layoutMicros_{};
};

class Runtime final {
public:
    using Handler = std::function<void(const String&, const Event&)>;
    using Request = std::function<bool(const String&, const String&, const var&)>;
    bool load(Definition definition, String& error);
    void reset();
    String instantiate(const String& definition, const String& instance = {});
    bool destroy(const String& instance);
    Instance* find(const String& instance);
    const Instance* find(const String& instance) const;
    std::vector<Instance*> ordered();
    void update();
    void emit(const Event& event);
    void setHandler(Handler handler) { handler_ = std::move(handler); }
    void setRequest(Request request) { request_ = std::move(request); }
    bool submit(const String& action, const String& target, const var& arguments = {}) const;
    bool putValue(const String& key, var value, bool editable = true);
    void setPublished(const var& entries);
    var value(const String& key) const;
    const Definition& definitions() const { return definitions_; }
    const Event* currentEvent() const { return event_ ? &*event_ : nullptr; }
    var inspect() const;
    var inspectSummary() const;
    void recordInput(std::int64_t us);
    void recordPaint(std::int64_t us);

private:
    Definition definitions_;
    std::map<String, Instance> instances_;
    std::map<String, var> values_;
    std::map<String, var> published_;
    std::vector<String> readOnly_;
    Handler handler_;
    Request request_;
    std::optional<Event> event_;
    String validation_;
    std::int64_t instantiationUs_{}, bindingUs_{}, inputUs_{}, paintUs_{}, requests_{}, accepted_{};
};
}
