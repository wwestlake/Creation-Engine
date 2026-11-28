#include "GameUiDesktop.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <set>

namespace ce::gameui
{
namespace
{
using Clock=std::chrono::steady_clock;
std::int64_t micros(Clock::time_point t)
{
    return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-t).count();
}
juce::Rectangle<float> rect(Rect r)
{
    return {static_cast<float>(r.x),static_cast<float>(r.y),static_cast<float>(r.w),static_cast<float>(r.h)};
}
juce::Colour colour(const var& p,const char* key,juce::Colour fallback)
{
    auto value=text(p,key);
    if (value.startsWithChar('#')) value=value.substring(1);
    if (value.length()==6) value="ff"+value;
    return value.length()==8 && value.containsOnly("0123456789abcdefABCDEF") ? juce::Colour::fromString(value) : fallback;
}
var options(const Instance& item,const Node& node)
{
    auto result=item.style(node);
    if (const auto* p=node.properties.getDynamicObject())
        for (const auto& property : p->getProperties()) put(result,property.name.toString(),property.value);
    return result;
}
String rowText(const var& value,int selected)
{
    const auto* rows=value.getArray();
    return rows && selected>=0 && selected<rows->size() ? (*rows)[selected].toString() : String{};
}

void fill(juce::Graphics& g,juce::Rectangle<float> area,juce::Colour color,float radius)
{
    g.setColour(color);
    g.fillRoundedRectangle(area,radius);
}
}

juce::Image Resources::image(const String& name)
{
    if (name.isEmpty() || !read_ || !assetReference(name)) return {};
    if (const auto found=images_.find(name); found!=images_.end()) return found->second;
    if (images_.size()>=64) return {};
    juce::MemoryBlock bytes;
    juce::Image decoded;
    if (read_(name,bytes) && bytes.getSize()<=8*1024*1024) {
        decoded=juce::ImageFileFormat::loadFrom(bytes.getData(),bytes.getSize());
        if (decoded.isValid() && (decoded.getWidth()>2048 || decoded.getHeight()>2048)) decoded={};
    }
    images_.emplace(name,decoded);
    return decoded;
}
juce::Font Resources::font(const String& name,float height)
{
    height=std::clamp(height,5.0f,150.0f);
    if (name.isNotEmpty() && read_ && assetReference(name) && fonts_.size()<64) {
        if (!fonts_.contains(name)) {
            juce::MemoryBlock bytes;
            juce::Typeface::Ptr face;
            if (read_(name,bytes) && bytes.getSize()<=4*1024*1024)
                face=juce::Typeface::createSystemTypefaceFor(bytes.getData(),bytes.getSize());
            fonts_.emplace(name,face);
        }
        if (auto face=fonts_.at(name)) return juce::Font(juce::FontOptions(face).withHeight(height));
    }
    return juce::Font(juce::FontOptions(height));
}
var Resources::inspect() const
{
    auto values=object();
    std::int64_t bytes=0;
    for (const auto& [name,image] : images_) { (void)name; bytes+=static_cast<std::int64_t>(image.getWidth())*image.getHeight()*4; }
    put(values,"images",static_cast<int>(images_.size()));
    put(values,"fonts",static_cast<int>(fonts_.size()));
    put(values,"imageBytes",static_cast<juce::int64>(bytes));
    return values;
}

void drawInterface(juce::Graphics& g,const Instance& item,Resources& resources)
{
    const auto blue=juce::Colour(0xff679ed5);
    String tooltip;
    Rect tooltipAnchor;
    for (const auto& box : item.boxes()) {
        const auto* node=item.find(box.id);
        if (!node) continue;
        const auto r=rect(box.rect);
        const auto p=options(item,*node);
        const auto kind=node->kind;
        const auto alpha=static_cast<float>(std::clamp(number(p,"opacity",1),0.0,1.0))*(box.enabled ? 1.0f : 0.65f);
        const auto radius=static_cast<float>(std::clamp(number(p,"radii",8),0.0,80.0));
        const auto plain=kind=="label" || kind=="image" || kind=="panel";
        auto background=colour(p,"background",plain ? juce::Colours::transparentBlack : juce::Colour(0xff263545));
        if (!plain && node->id==item.hovered() && !get(p,"background").isString()) background=background.brighter(0.2f);
        const auto fore=colour(p,"foreground",juce::Colour(0xfff0f5fb));
        const auto border=colour(p,"border",node->id==item.focus() ? blue : juce::Colours::transparentBlack);
        const auto borderWidth=static_cast<float>(std::clamp(number(p,"borderWidth",1),0.0,40.0));
        juce::Graphics::ScopedSaveState saved(g);
        g.reduceClipRegion(rect(box.clip).getSmallestIntegerContainer());
        if (kind=="dialog" && flag(p,"modal",true)) g.fillAll(juce::Colours::black.withAlpha(0.45f));
        g.reduceClipRegion(r.getSmallestIntegerContainer());
        fill(g,r,background.withMultipliedAlpha(alpha),radius);
        const auto image=resources.image(text(p,"image",text(p,"texture",text(p,"icon"))));
        if (image.isValid()) {
            g.setOpacity(alpha);
            const auto target=kind=="image" || text(p,"icon").isEmpty() ? r : r.withWidth(r.getHeight()).reduced(4);
            g.drawImage(image,target,juce::RectanglePlacement(juce::RectanglePlacement::centred));
        }
        g.setColour(border.withMultipliedAlpha(alpha));
        if (borderWidth>0) g.drawRoundedRectangle(r.reduced(borderWidth/2),radius,borderWidth);
        g.setFont(resources.font(text(p,"font"),static_cast<float>(number(p,"fontSize",16))));
        const auto label=text(p,"text");
        g.setColour(fore.withMultipliedAlpha(alpha));

        if (kind=="slider" || kind=="progress") {
            const auto lo=number(p,"minimum"), hi=number(p,"maximum",1);
            const auto portion=hi>lo ? std::clamp((number(p,"value")-lo)/(hi-lo),0.0,1.0) : 0.0;
            const auto track=r.reduced(9,6).withSizeKeepingCentre(std::max(0.0f,r.getWidth()-18),6);
            fill(g,track,fore.withAlpha(.2f),3);
            fill(g,track.withWidth(track.getWidth()*static_cast<float>(portion)),blue.withMultipliedAlpha(alpha),3);
            if (kind=="slider") {
                g.setColour(fore.withMultipliedAlpha(alpha));
                g.fillEllipse(track.getX()+track.getWidth()*static_cast<float>(portion)-6,track.getY()-3,12,12);
            }
        } else if (kind=="list" || kind=="tabs") {
            const auto values=get(p,"items");
            const auto* rows=values.getArray();
            if (rows && !rows->isEmpty()) {
                const auto count=rows->size();
                const auto selected=static_cast<int>(number(p,"selectedIndex"));
                const auto rowHeight=static_cast<float>(std::max(12.0,number(p,"rowHeight",32)));
                for (int i=0;i<count;++i) {
                    const auto width=r.getWidth()/count;
                    const auto row=kind=="tabs" ? juce::Rectangle<float>(r.getX()+i*width,r.getY(),width,37)
                        : juce::Rectangle<float>(r.getX(),r.getY()+i*rowHeight-static_cast<float>(item.scroll(node->id)),r.getWidth(),rowHeight);
                    if (!r.intersects(row)) continue;
                    if (selected==i) fill(g,row.reduced(2),blue.withAlpha(.36f*alpha),4);
                    g.setColour(fore.withMultipliedAlpha(alpha));
                    g.drawText((*rows)[i].toString(),row.reduced(8,2),juce::Justification::centredLeft,true);
                }
            }
        } else {
            auto value=label;
            auto content=r.reduced(8,2);
            auto align=juce::Justification::centredLeft;
            if (kind=="button" || kind=="tooltip") align=juce::Justification::centred;
            if (kind=="checkbox" || kind=="toggle" || kind=="radio") {
                const auto indicator=content.withSizeKeepingCentre(18,18).withX(content.getX());
                const auto checked=flag(p,"checked");
                fill(g,indicator,checked ? blue : fore.withAlpha(.18f),kind=="checkbox" ? 3.0f : 9.0f);
                if (checked && kind!="radio") {
                    g.setColour(juce::Colours::white);
                    g.drawLine(indicator.getX()+4,indicator.getY()+9,indicator.getX()+8,indicator.getBottom()-5,2);
                    g.drawLine(indicator.getX()+8,indicator.getBottom()-5,indicator.getRight()-3,indicator.getY()+4,2);
                }
                content.removeFromLeft(26);
            }
            if (kind=="input") {
                if (value.isEmpty()) value=text(p,"placeholder");
                else if (node->id==item.focus()) value+="|";
            }
            if (kind=="dropdown") {
                g.setColour(fore.withMultipliedAlpha(alpha));
                g.drawText(juce::String::charToString(0x25be),content.removeFromRight(20),juce::Justification::centred,true);
                value=rowText(get(p,"items"),static_cast<int>(number(p,"selectedIndex")));
            }
            g.setColour(fore.withMultipliedAlpha(alpha));
            g.drawFittedText(value,content.getSmallestIntegerContainer(),align,1);
        }
        if (item.hovered()==node->id) { tooltip=text(p,"tooltip"); tooltipAnchor=box.rect; }
    }
    if (const auto bounds=item.popupBounds()) {
        if (const auto* n=item.find(item.popup())) {
            const auto rows=get(n->properties,"items");
            const auto area=rect(*bounds);
            juce::Graphics::ScopedSaveState saved(g);
            g.reduceClipRegion(area.getSmallestIntegerContainer());
            fill(g,area,juce::Colour(0xf52b3e50),5);
            g.setFont(resources.font({},15));
            for (int i=0;i<rows.getArray()->size();++i) {
                const juce::Rectangle<float> row(area.getX(),area.getY()+i*32.0f,area.getWidth(),32);
                if (!area.intersects(row)) break;
                if (i==static_cast<int>(number(n->properties,"selectedIndex"))) fill(g,row,blue.withAlpha(.3f),3);
                g.setColour(juce::Colours::white);
                g.drawText(rows.getArray()->operator[](i).toString(),row.reduced(8,2),juce::Justification::centredLeft,true);
            }
        }
    }
    if (tooltip.isNotEmpty()) {
        const auto width=std::min(250.0,std::max(60.0,tooltip.length()*7.0+18));
        const auto out=rect({std::clamp(tooltipAnchor.x,0.0,std::max(0.0,item.interface().extent.x-width)),
            std::min(tooltipAnchor.y+tooltipAnchor.h+5,item.interface().extent.y-30),width,27});
        fill(g,out,juce::Colour(0xf018212a),5);
        g.setColour(juce::Colours::white);
        g.setFont(resources.font({},13));
        g.drawText(tooltip,out.reduced(7,0),juce::Justification::centredLeft,true);
    }
}

Surface::Surface(Runtime& runtime,Resources& resources) : runtime_(runtime),resources_(resources)
{
    setWantsKeyboardFocus(true);
}
void Surface::setWorldProjection(RayForPoint ray,ResolveAnchor anchors)
{
    ray_=std::move(ray);
    anchors_=std::move(anchors);
}
Placement Surface::placement(const Instance& item) const
{
    return Placement::fit({0,0,static_cast<double>(getWidth()),static_cast<double>(getHeight())},
        item.interface().extent,item.interface().stretch);
}
std::optional<Plane> Surface::worldPlane(const Instance& item) const
{
    const auto& canvas=item.interface();
    if (canvas.anchor.isEmpty()) return canvas.plane;
    return anchors_ ? anchors_(canvas.anchor,canvas.plane) : std::optional<Plane>{};
}
std::optional<Point> Surface::convert(const Instance& item,Point p) const
{
    if (item.interface().mode!="world") {
        if (getWidth()<=0 || getHeight()<=0) return {};
        return placement(item).toCanvas(p);
    }
    const auto ray=ray_ ? ray_(p) : std::optional<Ray>{};
    const auto plane=worldPlane(item);
    return ray && plane ? plane->intersect(ray->origin,ray->direction,item.interface().extent) : std::optional<Point>{};
}
void Surface::update()
{
    runtime_.update();
    repaint();
}
bool Surface::blocksGameplay() const
{
    for (const auto* item : const_cast<Runtime&>(runtime_).ordered())
        if (item->blocksGameplay() && (item->interface().mode!="world" || worldPlane(*item))) return true;
    return false;
}
std::vector<WorldPanel> Surface::worldPanels()
{
    std::vector<WorldPanel> result;
    std::set<String> used;
    for (const auto* item : runtime_.ordered()) {
        if (item->interface().mode!="world" || result.size()>=16) continue;
        const auto plane=worldPlane(*item);
        if (!plane) continue;
        const auto size=item->interface().extent;
        const auto factor=std::min(1.0,1024.0/std::max(size.x,size.y));
        used.insert(item->id());
        auto& target=worldRaster_[item->id()];
        if (!target.image.isValid() || target.revision!=item->paintRevision()) {
            juce::Image image(juce::Image::ARGB,std::max(1,juce::roundToInt(size.x*factor)),
                std::max(1,juce::roundToInt(size.y*factor)),true);
            juce::Graphics g(image);
            g.addTransform(juce::AffineTransform::scale(static_cast<float>(factor)));
            drawInterface(g,*item,resources_);
            target={item->paintRevision(),image};
        }
        result.push_back({item->id(),*plane,target.image});
    }
    std::erase_if(worldRaster_,[&](const auto& item){return !used.contains(item.first);});
    return result;
}
void Surface::paint(juce::Graphics& g)
{
    const auto start=Clock::now();
    for (const auto* item : runtime_.ordered()) {
        if (item->interface().mode=="world" || getWidth()<=0 || getHeight()<=0) continue;
        const auto p=placement(*item);
        juce::Graphics::ScopedSaveState saved(g);
        g.reduceClipRegion(rect(p.screen).getSmallestIntegerContainer());
        g.addTransform(juce::AffineTransform::scale(static_cast<float>(p.screen.w/p.extent.x),
            static_cast<float>(p.screen.h/p.extent.y)).translated(static_cast<float>(p.screen.x),static_cast<float>(p.screen.y)));
        drawInterface(g,*item,resources_);
    }
    runtime_.recordPaint(micros(start));
}
bool Surface::hitTest(int x,int y)
{
    const Point point{static_cast<double>(x),static_cast<double>(y)};
    for (const auto* item : runtime_.ordered())
        if (const auto local=convert(*item,point); local && item->hasTarget(*local)) return true;
    return false;
}
bool Surface::pointer(Pointer type,Point point,double amount)
{
    const auto start=Clock::now();
    const auto sink=[&](const Event& event){runtime_.emit(event);};
    const auto items=runtime_.ordered();
    bool handled=false;
    if (auto* selected=runtime_.find(active_); capturing_ && selected) {
        if (const auto local=convert(*selected,point)) handled=selected->pointer(type,*local,amount,sink);
        else if (type==Pointer::up) handled=selected->pointer(Pointer::cancel,{},0,sink);
    } else {
        for (auto it=items.rbegin();it!=items.rend();++it) {
            auto* item=*it;
            const auto local=convert(*item,point);
            if (!local || !item->hasTarget(*local)) continue;
            const auto id=item->id();
            handled=item->pointer(type,*local,amount,sink);
            if (type==Pointer::down) { active_=id; capturing_=true; }
            break;
        }
    }
    if (type==Pointer::up || type==Pointer::cancel) capturing_=false;
    runtime_.recordInput(micros(start));
    update();
    return handled;
}

void Surface::mouseMove(const juce::MouseEvent& e) { pointer(Pointer::move,{e.position.x,e.position.y}); }
void Surface::mouseDown(const juce::MouseEvent& e) { grabKeyboardFocus(); pointer(Pointer::down,{e.position.x,e.position.y}); }
void Surface::mouseDrag(const juce::MouseEvent& e) { mouseMove(e); }
void Surface::mouseUp(const juce::MouseEvent& e) { pointer(Pointer::up,{e.position.x,e.position.y}); }
void Surface::mouseWheelMove(const juce::MouseEvent& e,const juce::MouseWheelDetails& w)
{
    pointer(Pointer::wheel,{e.position.x,e.position.y},w.deltaY*4);
}
bool Surface::keyPressed(const juce::KeyPress& key)
{
    const auto sink=[&](const Event& event){runtime_.emit(event);};
    const auto items=runtime_.ordered();
    auto* active=runtime_.find(active_);
    if (!active && !items.empty()) active=items.back();
    if (!active) return false;
    bool used=false;
    if (key.getKeyCode()==juce::KeyPress::tabKey) used=active->key(key.getModifiers().isShiftDown() ? Key::previous : Key::next,sink);
    else if (key.getKeyCode()==juce::KeyPress::returnKey) used=active->key(Key::activate,sink);
    else if (key.getKeyCode()==juce::KeyPress::escapeKey) used=active->key(Key::dismiss,sink);
    else if (key.getKeyCode()==juce::KeyPress::backspaceKey) used=active->key(Key::backspace,sink);
    else if (key.getTextCharacter()>=32 && !key.getModifiers().isCommandDown())
        used=active->type(String::charToString(key.getTextCharacter()),sink);
    update();
    return used;
}
void Surface::focusLost(FocusChangeType)
{
    for (auto* item : runtime_.ordered()) item->cancel();
    active_.clear();
    capturing_=false;
    update();
}
var Surface::inspect() const
{
    auto values=runtime_.inspect();
    auto resourceUsage=resources_.inspect();
    std::int64_t worldBytes=0;
    for (const auto& [id,raster] : worldRaster_) {
        (void)id;
        worldBytes+=static_cast<std::int64_t>(raster.image.getWidth())*raster.image.getHeight()*4;
    }
    put(resourceUsage,"worldSurfaces",static_cast<int>(worldRaster_.size()));
    put(resourceUsage,"worldBytes",static_cast<juce::int64>(worldBytes));
    put(values,"resources",resourceUsage);
    put(values,"viewportWidth",getWidth()); put(values,"viewportHeight",getHeight());
    return values;
}
bool Surface::inject(const var& command)
{
    const auto kind=text(command,"action");
    if (kind=="click") {
        const Point p{number(command,"x"),number(command,"y")};
        return pointer(Pointer::down,p) && pointer(Pointer::up,p);
    }
    if (kind=="ray") {
        const Vec3 origin{number(command,"ox"),number(command,"oy"),number(command,"oz")};
        const Vec3 direction{number(command,"dx"),number(command,"dy"),number(command,"dz")};
        const auto items=runtime_.ordered();
        const auto sink=[&](const Event& event){runtime_.emit(event);};
        for (auto position=items.rbegin();position!=items.rend();++position) {
            auto* item=*position;
            if (item->interface().mode!="world") continue;
            const auto plane=worldPlane(*item);
            if (!plane) continue;
            const auto local=plane->intersect(origin,direction,item->interface().extent);
            if (local && item->hasTarget(*local)) {
                const auto id=item->id();
                item->pointer(Pointer::down,*local,0,sink);
                if (auto* remaining=runtime_.find(id)) remaining->pointer(Pointer::up,*local,0,sink);
                update();
                return true;
            }
        }
    }
    if (kind=="key") {
        const auto key=text(command,"key");
        if (key.length()==1)
            return keyPressed(juce::KeyPress(static_cast<int>(key[0]),{},key[0]));
        return keyPressed(juce::KeyPress::createFromDescription(key));
    }
    return false;
}
}
