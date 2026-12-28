#pragma once

#include "GameUi.h"
#include "engine/vr_gameplay.h"
#include <juce_gui_basics/juce_gui_basics.h>

namespace ce::localization { class Localizer; }
namespace ce::gameui
{
struct WorldPanel {
    String id;
    Plane plane;
    juce::Image image;
    bool screen=false;   // the desktop screen/HUD overlay: plane is in clip space and drawn over everything
};
struct Ray { Vec3 origin, direction; };

class Resources final {
public:
    using Read = std::function<bool(const String&,juce::MemoryBlock&)>;
    void setProvider(Read read) { read_=std::move(read); images_.clear(); fonts_.clear(); }
    juce::Image image(const String& name);
    juce::Font font(const String& name,float size);
    var inspect() const;
    // The game's string table (docs/LOCALIZATION.md). Shown text "@key" becomes the key's text in the current language,
    // and text with no font of its own uses the language's font. No localizer: text is shown as written.
    void setLocalizer(const localization::Localizer* localizer) { localizer_=localizer; }
    String say(const String& value) const;
    std::uint64_t textRevision() const;

private:
    const localization::Localizer* localizer_{};
    Read read_;
    std::map<String,juce::Image> images_;
    std::map<String,juce::Typeface::Ptr> fonts_;
};

void drawInterface(juce::Graphics& graphics,const Instance& item,Resources& resources);

class Surface final : public juce::Component {
public:
    using RayForPoint = std::function<std::optional<Ray>(Point)>;
    using ResolveAnchor = std::function<std::optional<Plane>(const String&,const Plane&)>;
    Surface(Runtime& runtime,Resources& resources);
    void setWorldProjection(RayForPoint ray,ResolveAnchor anchors);
    void update();
    bool blocksGameplay() const;
    void immersive(const engine::vr::Tracking&,engine::vr::Origin,bool enabled);
    bool ray(int hand,Pointer,Ray,double wheel=0,double reach=8,double* hitDistance=nullptr);
    void setVrCue(String text) { vrCue_=std::move(text); }
    std::vector<WorldPanel> worldPanels();
    var inspect() const;
    var inspectSummary() const;
    bool inject(const var& command);

    void paint(juce::Graphics&) override;
    bool hitTest(int x,int y) override;
    void mouseMove(const juce::MouseEvent&) override;
    void mouseDown(const juce::MouseEvent&) override;
    void mouseDrag(const juce::MouseEvent&) override;
    void mouseUp(const juce::MouseEvent&) override;
    void mouseWheelMove(const juce::MouseEvent&,const juce::MouseWheelDetails&) override;
    bool keyPressed(const juce::KeyPress&) override;
    void focusLost(FocusChangeType) override;

private:
    Placement placement(const Instance&) const;
    std::optional<Plane> worldPlane(const Instance&) const;
    std::optional<Plane> keyboardPlane() const;
    void configureKeyboard();
    bool typeKey(const Event&);
    std::optional<Plane> immersivePlane(const Instance&) const;
    std::optional<Point> convert(const Instance&,Point) const;
    bool pointer(Pointer type,Point,double amount=0);
    Runtime& runtime_;
    Resources& resources_;
    RayForPoint ray_;
    ResolveAnchor anchors_;
    struct Raster { std::uint64_t revision{}; juce::Image image; };
    std::map<String,Raster> worldRaster_;
    std::uint64_t textRevision_{};
    String active_;
    bool capturing_{};
    bool immersive_{};
    engine::vr::Tracking vrTracking_;
    engine::vr::Origin vrOrigin_;
    std::array<String,2> rayCapture_;
    std::array<String,2> rayHover_;
    std::unique_ptr<Instance> keyboard_;
    String keyboardOwner_, keyboardField_, keyboardOriginal_;
    bool keyboardShift_{}, keyboardSymbols_{}, keyboardRefresh_{};
    String vrCue_, rasterCue_;
    juce::Image cueRaster_;
    juce::Image screenRaster_;
    String screenRasterKey_;
};
}
