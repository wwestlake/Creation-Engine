#include "GameUi.h"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace ce::gameui
{
namespace
{
using Clock = std::chrono::steady_clock;
std::int64_t elapsed(Clock::time_point start)
{
    return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-start).count();
}
void merge(var& to,const var& from)
{
    if (const auto* values=from.getDynamicObject())
        for (const auto& p : values->getProperties())
            put(to,p.name.toString(),p.value);
}
bool nodeVisible(const Node& node) { return flag(node.properties,"visible",node.kind!="tooltip"); }
}

Instance::Instance(String id, Interface source, const Definition& definition)
    : id_(std::move(id)), interface_(std::move(source)), styles_(definition.styles), classes_(definition.classes),
      composites_(definition.composites)
{
    interface_.nodes=expand(interface_.nodes,{},{},{},0);
}
std::vector<Node> Instance::expand(const std::vector<Node>& nodes, const String& prefix, const String& parent,
                                   const var& overrides, int depth) const
{
    std::vector<Node> result;
    if (depth > 2) return result;
    for (auto node : nodes) {
        const auto localId=node.id;
        node.id=prefix+node.id;
        node.parent=node.parent.isEmpty() ? parent : prefix+node.parent;
        node.properties=node.properties.isObject() ? node.properties.clone() : object();
        node.events=node.events.clone();
        node.bindings=node.bindings.clone();
        merge(node.properties,get(overrides,localId.toRawUTF8()));
        const auto found=composites_.find(node.kind);
        if (found!=composites_.end()) {
            const auto values=get(node.properties,"overrides");
            node.kind="panel";
            auto children=expand(found->second,node.id+".",node.id,values,depth+1);
            result.push_back(std::move(node));
            result.insert(result.end(),std::make_move_iterator(children.begin()),std::make_move_iterator(children.end()));
        } else {
            result.push_back(std::move(node));
        }
    }
    return result;
}

const Node* Instance::find(const String& id) const
{
    const auto found=std::find_if(interface_.nodes.begin(),interface_.nodes.end(),[&](const auto& n){ return n.id==id; });
    return found==interface_.nodes.end() ? nullptr : &*found;
}
Node* Instance::edit(const String& id) { return const_cast<Node*>(find(id)); }

var Instance::style(const Node& n) const
{
    auto result=object();
    merge(result,get(styles_,"default"));
    merge(result,get(styles_,interface_.style.toRawUTF8()));
    const auto className=text(n.properties,"class",n.kind);
    const auto classStyle=text(classes_,className.toRawUTF8());
    merge(result,get(styles_,classStyle.toRawUTF8()));
    merge(result,get(styles_,n.style.toRawUTF8()));
    merge(result,get(n.properties,"appearance"));
    const auto apply=[&](const char* state) { const auto selected=get(result,state); merge(result,selected); };
    if (n.id==hover_) apply("hovered");
    if (n.id==focus_) apply("focused");
    if (flag(n.properties,"checked")) apply("selected");
    if (n.id==capture_) apply("pressed");
    const auto box=std::find_if(boxes_.begin(),boxes_.end(),[&](const auto& b){return b.id==n.id;});
    if (!flag(n.properties,"enabled",true) || (box!=boxes_.end() && !box->enabled)) apply("disabled");
    return result;
}
bool Instance::configureVr(const var& settings)
{
    const auto placement=text(settings,"attachment",interface_.vrAttachment);
    const auto scale=number(settings,"scale",interface_.vrScale);
    if ((placement!="world" && placement!="player" && placement!="head" && placement!="left" && placement!="right")
        || scale<0.10 || scale>4) return false;
    interface_.vrAttachment=placement; interface_.vrScale=scale;
    interface_.vrInteractive=flag(settings,"interactive",interface_.vrInteractive);
    const auto offset=[&](Vec3 before,const char* key) {
        const auto value=get(settings,key);
        const auto* vector=value.getArray();
        if (!vector || vector->size()!=3 || !compatible("number",(*vector)[0])
            || !compatible("number",(*vector)[1]) || !compatible("number",(*vector)[2])) return before;
        return Vec3{static_cast<double>((*vector)[0]),static_cast<double>((*vector)[1]),static_cast<double>((*vector)[2])};
    };
    interface_.plane.origin=offset(interface_.plane.origin,"origin");
    interface_.plane.across=offset(interface_.plane.across,"across");
    interface_.plane.down=offset(interface_.plane.down,"down");
    return true;
}
void Instance::show(bool visible)
{
    if (shown_==visible) return;
    shown_=visible;
    if (!shown_) cancel();
    dirty();
}
void Instance::cancel()
{
    hover_.clear(); capture_.clear(); focus_.clear(); popup_.clear();
    ++paintRevision_;
}
bool Instance::isDescendant(const String& child,const String& ancestor) const
{
    for (String current=child; current.isNotEmpty();) {
        if (current==ancestor) return true;
        const auto* node=find(current);
        current=node ? node->parent : String{};
    }
    return false;
}
String Instance::modal() const
{
    for (auto it=boxes_.rbegin();it!=boxes_.rend();++it)
        if (const auto* n=find(it->id); n && n->kind=="dialog" && flag(n->properties,"modal",true))
            return n->id;
    return {};
}
bool Instance::interactive(const Node& node) const
{
    return (node.events.isObject() && node.events.getDynamicObject()->getProperties().size()>0) || flag(node.properties,"controlsInput") || node.kind=="button" || node.kind=="input"
        || node.kind=="checkbox" || node.kind=="toggle" || node.kind=="radio" || node.kind=="slider" ||
        node.kind=="list" || node.kind=="dropdown" || node.kind=="tabs" || node.kind=="scroll";
}
bool Instance::blocksGameplay() const
{
    const auto n=find(focus_);
    return shown_ && (capture_.isNotEmpty() || modal().isNotEmpty() || (n && n->kind=="input"));
}
String Instance::target(Point p) const
{
    if (!shown_) return {};
    const auto barrier=modal();
    for (auto b=boxes_.rbegin();b!=boxes_.rend();++b) {
        if (!b->enabled || !b->rect.contains(p) || !b->clip.contains(p) ||
            (barrier.isNotEmpty() && !isDescendant(b->id,barrier))) continue;
        if (const auto* n=find(b->id); n && interactive(*n)) return n->id;
    }
    return {};
}
std::optional<Rect> Instance::popupBounds() const
{
    if (popup_.isEmpty()) return {};
    const auto* node=find(popup_);
    const auto box=std::find_if(boxes_.begin(),boxes_.end(),[&](const auto& b){return b.id==popup_;});
    if (!node || box==boxes_.end()) return {};
    const auto items=get(node->properties,"items");
    if (!items.isArray() || items.getArray()->isEmpty()) return {};
    const auto height=std::min(interface_.extent.y,items.getArray()->size()*32.0);
    const auto below=box->rect.y+box->rect.h;
    const auto y=below+height<=interface_.extent.y ? below : std::max(0.0,box->rect.y-height);
    return Rect{box->rect.x,y,box->rect.w,height};
}
bool Instance::hasTarget(Point p) const
{
    return popup_.isNotEmpty() || target(p).isNotEmpty() || modal().isNotEmpty();
}
bool Instance::setFocus(const String& component)
{
    if (component.isEmpty()) { focus_.clear(); ++paintRevision_; return true; }
    layout();
    const auto* node=find(component);
    if (!node || !interactive(*node) || !nodeVisible(*node) ||
        std::none_of(boxes_.begin(),boxes_.end(),[&](const auto& b){return b.enabled && b.id==component;})) return false;
    focus_=component;
    ++paintRevision_;
    return true;
}
bool Instance::set(const String& component,const String& key,var value)
{
    auto* node=edit(component);
    const auto type=propertyType(key);
    if (!node || !compatible(type,value)) return false;
    if (get(node->properties,key.toRawUTF8())==value) return true;
    put(node->properties,key,std::move(value));
    if ((key=="visible" || key=="enabled") && !flag(node->properties,key.toRawUTF8(),true)
        && isDescendant(focus_,component)) cancel();
    dirty();
    return true;
}
bool Instance::setStyle(const String& component,const String& styleName)
{
    if (styleName.isNotEmpty() && !get(styles_,styleName.toRawUTF8()).isObject()) return false;
    if (component.isEmpty()) interface_.style=styleName;
    else if (auto* node=edit(component)) node->style=styleName;
    else return false;
    dirty();
    return true;
}
bool Instance::create(Node node)
{
    if (!checkId(node.id) || find(node.id) || (node.parent.isNotEmpty() && !find(node.parent))) return false;
    if (!composites_.contains(node.kind) && std::find(kinds().begin(),kinds().end(),node.kind)==kinds().end()) return false;
    if (node.style.isNotEmpty() && !get(styles_,node.style.toRawUTF8()).isObject()) return false;
    if (const auto* props=node.properties.getDynamicObject()) {
        for (const auto& p : props->getProperties()) {
            const auto type=propertyType(p.name.toString());
            if (type.isNotEmpty() && !compatible(type,p.value)) return false;
        }
    }
    auto expanded=expand({std::move(node)},{},{},{},0);
    if (interface_.nodes.size()+expanded.size()>maximumNodes) return false;
    for (const auto& item : expanded)
        if (find(item.id)) return false;
    interface_.nodes.insert(interface_.nodes.end(),std::make_move_iterator(expanded.begin()),
        std::make_move_iterator(expanded.end()));
    dirty();
    return true;
}
bool Instance::destroy(const String& component)
{
    if (!find(component)) return false;
    std::vector<String> removal;
    for (const auto& n : interface_.nodes)
        if (isDescendant(n.id,component)) removal.push_back(n.id);
    if (isDescendant(focus_,component) || isDescendant(capture_,component) || isDescendant(hover_,component)) cancel();
    for (const auto& id : removal) scroll_.erase(id);
    std::erase_if(interface_.nodes,[&](const auto& n){return std::find(removal.begin(),removal.end(),n.id)!=removal.end();});
    dirty();
    return true;
}
bool Instance::setOptions(const String& component,const String& values)
{
    juce::Array<var> array;
    for (const auto& line : juce::StringArray::fromLines(values)) array.add(line);
    return set(component,"items",var(array));
}
bool Instance::putBinding(const String& component,const String& property,var binding)
{
    auto* node=edit(component);
    if (!node || propertyType(property)!=text(binding,"type") || !checkId(text(binding,"source"))) return false;
    put(node->bindings,property,std::move(binding));
    return true;
}
bool Instance::putHandler(const String& component,const String& event,const String& handler)
{
    auto* node=edit(component);
    if (!node || !checkId(event) || !checkId(handler)) return false;
    put(node->events,event,handler);
    return true;
}
void Instance::applyBindings(const std::map<String,var>& values)
{
    for (const auto& n : interface_.nodes) {
        if (const auto* entries=n.bindings.getDynamicObject()) {
            for (const auto& item : entries->getProperties()) {
                const auto binding=item.value;
                const auto found=values.find(text(binding,"source"));
                if (found==values.end() || !compatible(text(binding,"type"),found->second)) continue;
                const auto result=text(binding,"conversion")=="text" ? var(found->second.toString()) : found->second;
                set(n.id,item.name.toString(),result);
            }
        }
    }
}
void Instance::change(Node& node,const String& key,var value,const std::function<void(const Event&)>& sink)
{
    const auto component=node.id;
    if (set(component,key,value) && sink) sink({id_,component,key,std::move(value)});
}
void Instance::trigger(const String& id,const std::function<void(const Event&)>& sink)
{
    auto* n=edit(id);
    if (!n) return;
    if (n->kind=="checkbox" || n->kind=="toggle") { change(*n,"checked",!flag(n->properties,"checked"),sink); return; }
    if (n->kind=="radio") {
        const auto group=text(n->properties,"group",n->parent);
        for (auto& other : interface_.nodes)
            if (other.kind=="radio" && other.id!=id && text(other.properties,"group",other.parent)==group)
                set(other.id,"checked",false);
        change(*n,"checked",true,sink);
        return;
    }
    if (n->kind=="dropdown") {
        popup_=popup_==id ? String{} : id;
        ++paintRevision_;
        if (!popupBounds()) popup_.clear();
        return;
    }
    if (sink) sink({id_,id,"activate",{}});
}

bool Instance::pointer(Pointer type,Point point,double wheel,const std::function<void(const Event&)>& sink)
{
    layout();
    if (type==Pointer::cancel) { const bool engaged=blocksGameplay(); cancel(); return engaged; }
    const auto hovered=target(point);
    if (hovered!=hover_ || type!=Pointer::move) ++paintRevision_;
    hover_=hovered;
    if (type==Pointer::down && popup_.isNotEmpty()) {
        if (const auto popup=popupBounds(); popup && popup->contains(point)) {
            if (auto* node=edit(popup_)) {
                const auto row=static_cast<int>((point.y-popup->y)/32.0);
                const auto items=get(node->properties,"items");
                popup_.clear();
                if (items.isArray() && row<items.getArray()->size()) change(*node,"selectedIndex",row,sink);
            }
            return true;
        }
        const auto open=std::exchange(popup_,{});
        if (hover_==open) return true;
    }
    if (type==Pointer::wheel) {
        for (auto it=boxes_.rbegin();it!=boxes_.rend();++it) {
            const auto* node=find(it->id);
            if (!node || !it->enabled || !it->rect.contains(point) || !it->clip.contains(point)) continue;
            if (node->kind=="list" || node->kind=="scroll") {
                double maximum=0;
                if (node->kind=="list") {
                    const auto items=get(node->properties,"items");
                    const auto count=items.isArray() ? items.getArray()->size() : 0;
                    maximum=std::max(0.0,count*std::max(12.0,number(node->properties,"rowHeight",32))-it->rect.h);
                } else {
                    for (const auto& child : boxes_)
                        if (child.id!=node->id && isDescendant(child.id,node->id))
                            maximum=std::max(maximum,child.rect.y+child.rect.h+scroll_[node->id]-it->rect.y-it->rect.h);
                }
                scroll_[node->id]=std::clamp(scroll_[node->id]-wheel*48,0.0,maximum);
                dirty();
                return true;
            }
        }
    }
    if (type==Pointer::down) {
        capture_=hover_;
        focus_=hover_;
    }
    const auto id=capture_;
    auto* node=edit(id);
    if (node && (type==Pointer::down || type==Pointer::move || type==Pointer::up)) {
        const auto box=std::find_if(boxes_.begin(),boxes_.end(),[&](const auto& b){return b.id==id;});
        // Drag and drop: a node with a dragPayload released over a different node marked dropTarget delivers "drop" to the target,
        // carrying where it came from and what it held.
        if (type==Pointer::up && id!=hover_ && hover_.isNotEmpty() && text(node->properties,"dragPayload").isNotEmpty()) {
            if (const auto* destination=find(hover_); destination && flag(destination->properties,"dropTarget") && sink) {
                auto dropped=object();
                put(dropped,"source",id); put(dropped,"payload",text(node->properties,"dragPayload"));
                sink({id_,hover_,"drop",var(dropped)});
            }
        }
        if (type==Pointer::up) capture_.clear();
        if (box!=boxes_.end() && node->kind=="slider") {
            const auto lo=number(node->properties,"minimum"), hi=std::max(lo,number(node->properties,"maximum",1));
            const auto ratio=std::clamp((point.x-box->rect.x)/std::max(1.0,box->rect.w),0.0,1.0);
            change(*node,"value",lo+(hi-lo)*ratio,sink);
        } else if (box!=boxes_.end() && type==Pointer::up && id==hover_) {
            if (node->kind=="list" || node->kind=="tabs") {
                const auto items=get(node->properties,"items");
                if (items.isArray() && items.getArray()->size()>0) {
                    const auto count=items.getArray()->size();
                    const bool tabs=node->kind=="tabs";
                    const auto offset=tabs ? (point.x-box->rect.x)*count/std::max(1.0,box->rect.w)
                        : (point.y-box->rect.y+scroll_[id])/std::max(12.0,number(node->properties,"rowHeight",32));
                    if ((!tabs || point.y<box->rect.y+37) && offset>=0 && offset<count)
                        change(*node,"selectedIndex",static_cast<int>(offset),sink);
                }
            } else trigger(id,sink);
        }
        return true;
    }
    return type!=Pointer::move && modal().isNotEmpty();
}
bool Instance::key(Key action,const std::function<void(const Event&)>& sink)
{
    layout();
    if (action==Key::dismiss) {
        if (popup_.isNotEmpty()) { popup_.clear(); ++paintRevision_; return true; }
        if (const auto id=modal(); id.isNotEmpty()) {
            set(id,"visible",false);
            if (sink) sink({id_,id,"dismiss",{}});
            return true;
        }
        if (focus_.isNotEmpty()) { cancel(); return true; }
        return false;
    }
    if (action==Key::next || action==Key::previous) {
        std::vector<String> focusable;
        const auto barrier=modal();
        for (const auto& b : boxes_)
            if (auto* n=find(b.id); n && b.enabled && interactive(*n) &&
                (barrier.isEmpty() || isDescendant(b.id,barrier))) focusable.push_back(b.id);
        if (focusable.empty()) return false;
        const auto found=std::find(focusable.begin(),focusable.end(),focus_);
        const auto index=static_cast<int>(std::distance(focusable.begin(),found));
        const auto count=static_cast<int>(focusable.size());
        focus_=focusable[static_cast<std::size_t>(action==Key::next ? (found==focusable.end() ? 0 : (index+1)%count)
            : (index+count-1)%count)];
        ++paintRevision_;
        return true;
    }
    auto* n=edit(focus_);
    if (!n) return false;
    if (action==Key::activate) { trigger(n->id,sink); return true; }
    if (action==Key::backspace && n->kind=="input") {
        change(*n,"text",text(n->properties,"text").dropLastCharacters(1),sink);
        return true;
    }
    return false;
}
bool Instance::type(const String& characters,const std::function<void(const Event&)>& sink)
{
    const auto* n=find(focus_);
    return n && !characters.isEmpty() && replaceInput(text(n->properties,"text")+characters,sink);
}
bool Instance::replaceInput(const String& characters,const std::function<void(const Event&)>& sink)
{
    auto* n=edit(focus_);
    if (!n || n->kind!="input") return false;
    change(*n,"text",characters.substring(0,16384),sink);
    return true;
}
double Instance::scroll(const String& id) const
{
    const auto found=scroll_.find(id);
    return found==scroll_.end() ? 0 : found->second;
}

var Instance::inspect() const
{
    auto result=object();
    put(result,"id",id_); put(result,"canvas",interface_.id); put(result,"mode",interface_.mode);
    put(result,"width",interface_.extent.x); put(result,"height",interface_.extent.y);
    put(result,"layer",interface_.layer); put(result,"visible",shown_); put(result,"focus",focus_);
    put(result,"anchor",interface_.anchor); put(result,"vrAttachment",interface_.vrAttachment);
    put(result,"vrScale",interface_.vrScale); put(result,"vrInteractive",interface_.vrInteractive); put(result,"hovered",hover_); put(result,"captured",capture_);
    put(result,"layoutUs",var(static_cast<juce::int64>(layoutMicros_)));
    juce::Array<var> nodes;
    for (const auto& n : interface_.nodes) {
        auto row=object();
        put(row,"id",n.id); put(row,"parent",n.parent); put(row,"kind",n.kind);
        put(row,"properties",n.properties); put(row,"bindings",n.bindings); put(row,"events",n.events);
        nodes.add(row);
    }
    put(result,"components",var(nodes));
    return result;
}

bool Runtime::load(Definition definition,String& error)
{
    if (!validate(definition,error)) { validation_=error; return false; }
    reset();
    definitions_=std::move(definition);
    for (const auto& item : definitions_.interfaces)
        if (item.automatic) instantiate(item.id,item.id);
    return true;
}
void Runtime::reset()
{
    definitions_={}; instances_.clear(); values_.clear(); published_.clear(); readOnly_.clear();
    validation_.clear();
    instantiationUs_=bindingUs_=inputUs_=paintUs_=requests_=accepted_=0;
}
String Runtime::instantiate(const String& definition,const String& requested)
{
    const auto start=Clock::now();
    const auto it=std::find_if(definitions_.interfaces.begin(),definitions_.interfaces.end(),
        [&](const auto& item){return item.id==definition;});
    const auto name=requested.isEmpty() ? juce::Uuid().toString() : requested;
    if (it==definitions_.interfaces.end() || !checkId(name) || instances_.size()>=32 || instances_.contains(name)) return {};
    instances_.try_emplace(name,name,*it,definitions_);
    instantiationUs_=elapsed(start);
    return name;
}
bool Runtime::destroy(const String& instance) { return instances_.erase(instance)!=0; }
const Instance* Runtime::find(const String& id) const
{
    const auto found=instances_.find(id);
    return found==instances_.end() ? nullptr : &found->second;
}
Instance* Runtime::find(const String& id) { return const_cast<Instance*>(std::as_const(*this).find(id)); }
std::vector<Instance*> Runtime::ordered()
{
    std::vector<Instance*> result;
    for (auto& [id,item] : instances_) { (void)id; if (item.shown()) result.push_back(&item); }
    std::stable_sort(result.begin(),result.end(),[](const auto* a,const auto* b){return a->interface().layer<b->interface().layer;});
    return result;
}
void Runtime::update()
{
    const auto start=Clock::now();
    auto values=values_;
    values.insert(published_.begin(),published_.end());
    for (auto& [id,item] : instances_) { (void)id; item.applyBindings(values); }
    bindingUs_=elapsed(start);
    for (auto& [id,item] : instances_) { (void)id; item.layout(); }
}
void Runtime::emit(const Event& event)
{
    auto* ui=find(event.instance);
    if (!ui) return;
    const auto* leaf=ui->find(event.component);
    if (!leaf) return;
    const auto binding=get(leaf->bindings,event.name.toRawUTF8());
    const auto source=text(binding,"source");
    if (flag(binding,"write") && values_.contains(source) && compatible(text(binding,"type"),event.value))
        putValue(source,event.value);

    String request, target;
    var arguments;
    if (event.name=="activate" || event.name=="value" || event.name=="selectedIndex"
        || event.name=="checked" || event.name=="text" || event.name=="change") {
        request=text(leaf->properties,"request");
        target=text(leaf->properties,"target");
        arguments=get(leaf->properties,"arguments");
        if (arguments.isVoid()) arguments=get(leaf->properties,"args");
    }
    std::vector<String> handlers;
    for (const auto* n=leaf; n; n=ui->find(n->parent)) {
        const auto exact=text(n->events,event.name.toRawUTF8());
        const auto fallback=event.name=="activate" || event.name=="dismiss" ? String{} : text(n->events,"change");
        const auto handler=exact.isEmpty() ? fallback : exact;
        if (handler.isNotEmpty()) handlers.push_back(handler);
    }
    const auto prior=event_;
    event_=event;
    if (request.isNotEmpty()) { ++requests_; if (submit(request,target,arguments)) ++accepted_; }
    for (const auto& name : handlers) if (handler_) handler_(name,event);
    event_=prior;
}
bool Runtime::submit(const String& action,const String& target,const var& arguments) const
{
    if (!request_ || !checkId(action) || !checkId(target)) return false;
    if (arguments.isVoid()) return request_(action,target,{});
    const auto* list=arguments.getArray();
    if (list==nullptr) return false;
    juce::Array<var> resolved;
    resolved.ensureStorageAllocated(list->size());
    for (const auto& item : *list) {
        if (item.isString()) {
            const auto token=item.toString();
            if (token=="$event.value") {
                if (!event_) return false;
                resolved.add(event_->value);
                continue;
            }
            if (token=="$event.int") {
                if (!event_ || !compatible("number",event_->value)) return false;
                resolved.add(var(static_cast<juce::int64>(std::llround(static_cast<double>(event_->value)))));
                continue;
            }
            if (token=="$event.component") {
                if (!event_) return false;
                resolved.add(var(event_->component));
                continue;
            }
            if (token.startsWith("$state.")) {
                const auto v=value(token.substring(7));
                if (v.isVoid()) return false;
                resolved.add(v);
                continue;
            }
        }
        resolved.add(item);
    }
    return request_(action,target,var(resolved));
}
bool Runtime::putValue(const String& key,var value,bool editable)
{
    if (key.startsWith("published.") || !checkId(key) || values_.size()>=512 && !values_.contains(key)
        || std::find(readOnly_.begin(),readOnly_.end(),key)!=readOnly_.end()
        || (!compatible("text",value) && !compatible("number",value) && !compatible("bool",value))) return false;
    values_.insert_or_assign(key,std::move(value));
    if (!editable) readOnly_.push_back(key);
    return true;
}
void Runtime::setPublished(const var& values)
{
    published_.clear();
    if (const auto* props=values.getDynamicObject())
        for (const auto& row : props->getProperties()) {
            const auto key="published."+row.name.toString();
            if (checkId(key) && (compatible("number",row.value) || compatible("text",row.value))) published_.emplace(key,row.value);
            // A private or published array (an inventory, a stats block) is read element by element: key.0, key.1 ... and key.length.
            else if (const auto* list=row.value.getArray(); list && checkId(key)) {
                published_.emplace(key+".length",var(list->size()));
                for (int i=0;i<list->size() && i<256;++i)
                    if (compatible("number",list->getReference(i)) || compatible("text",list->getReference(i)))
                        published_.emplace(key+"."+String(i),list->getReference(i));
            }
        }
}
var Runtime::value(const String& key) const
{
    const auto& values=key.startsWith("published.") ? published_ : values_;
    const auto found=values.find(key);
    return found==values.end() ? var{} : found->second;
}
var Runtime::inspect() const
{
    auto result=object();
    juce::Array<var> instances;
    for (const auto& [name,instance] : instances_) { (void)name; instances.add(instance.inspect()); }
    put(result,"instances",var(instances)); put(result,"validationError",validation_);
    put(result,"localValues",static_cast<int>(values_.size())); put(result,"publishedValues",static_cast<int>(published_.size()));
    put(result,"instantiateUs",static_cast<juce::int64>(instantiationUs_)); put(result,"bindingUs",static_cast<juce::int64>(bindingUs_));
    put(result,"inputUs",static_cast<juce::int64>(inputUs_)); put(result,"renderUs",static_cast<juce::int64>(paintUs_));
    put(result,"requests",static_cast<juce::int64>(requests_)); put(result,"submitted",static_cast<juce::int64>(accepted_));
    return result;
}
var Runtime::inspectSummary() const
{
    auto result=object();
    int visible=0;
    for (const auto& [name,instance] : instances_) { (void)name; if (instance.shown()) ++visible; }
    put(result,"instances",static_cast<int>(instances_.size()));
    put(result,"visible",visible);
    put(result,"requests",static_cast<juce::int64>(requests_));
    put(result,"submitted",static_cast<juce::int64>(accepted_));
    if (validation_.isNotEmpty()) put(result,"validationError",validation_);
    return result;
}
void Runtime::recordInput(std::int64_t micros) { inputUs_=micros; }
void Runtime::recordPaint(std::int64_t micros) { paintUs_=micros; }
}
