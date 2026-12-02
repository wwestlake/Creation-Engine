#include "GameUiDesigner.h"
#include "VR/GameplayVrDemo.h"
#include <juce_gui_extra/juce_gui_extra.h>
#include <creation/assets/ProjectWorkspaceService.h>
#include <creation/suite/SuiteSettings.h>

#include <algorithm>
#include <cmath>

namespace ce::gameui
{
namespace
{
constexpr auto background=0xff151c25u;
constexpr auto ink=0xffe7eef4u;
constexpr auto accent=0xff69a9daU;

juce::Rectangle<float> toRect(Rect r)
{
    return {static_cast<float>(r.x),static_cast<float>(r.y),static_cast<float>(r.w),static_cast<float>(r.h)};
}

class Canvas final : public juce::Component, public juce::DragAndDropTarget {
public:
    std::function<void(Point)> select;
    std::function<void(Point)> start;
    std::function<void(Point)> move;
    std::function<void()> end;
    std::function<void(const String&,Point)> add;
    std::function<void(juce::Graphics&)> draw;
    bool isInterestedInDragSource(const SourceDetails& e) override { return e.description.isString(); }
    void itemDropped(const SourceDetails& e) override
    { add(e.description.toString(),{static_cast<double>(e.localPosition.x),static_cast<double>(e.localPosition.y)}); }
    void paint(juce::Graphics& g) override { draw(g); }
    void mouseDown(const juce::MouseEvent& e) override { select({e.position.x,e.position.y}); start({e.position.x,e.position.y}); }
    void mouseDrag(const juce::MouseEvent& e) override { move({e.position.x,e.position.y}); }
    void mouseUp(const juce::MouseEvent&) override { end(); }
};
class Rows final : public juce::ListBoxModel {
public:
    juce::StringArray rows;
    std::function<void(int)> select,activate;
    bool draggable{};
    int getNumRows() override { return rows.size(); }
    void paintListBoxItem(int row,juce::Graphics& g,int w,int h,bool chosen) override
    {
        if (chosen) g.fillAll(juce::Colour(0xff294359));
        g.setColour(juce::Colour(ink));
        g.setFont(juce::FontOptions(14.0f));
        g.drawText(rows[row],9,0,w-15,h,juce::Justification::centredLeft,true);
    }
    void selectedRowsChanged(int row) override { if (select) select(row); }
    juce::var getDragSourceDescription(const juce::SparseSet<int>& candidates) override
    { return draggable && candidates.size() ? var(rows[candidates[0]]) : var{}; }
    void listBoxItemDoubleClicked(int row,const juce::MouseEvent&) override
    { if (activate) activate(row); }
};

class Designer final : public juce::Component, public juce::DragAndDropContainer {
public:
    Designer(creation::assets::ProjectSession project,project::GameDocumentInfo game)
        : store_(std::move(project),std::move(game)), palette_("Components",&paletteModel_),
          hierarchy_("Hierarchy",&hierarchyModel_)
    {
        setWantsKeyboardFocus(true);
        const auto button=[&](juce::TextButton& b,const char* label,std::function<void()> action) {
            b.setButtonText(label); b.onClick=std::move(action); addAndMakeVisible(b);
        };
        button(save_,"Save",[this]{ save(); });
        button(reopen_,"Reopen",[this]{ reopen(); });
        button(addCanvas_,"New Canvas",[this]{ addCanvas(); });
        button(demo_,"Load Demo",[this]{ checkpoint(); document_=demonstration(); selectedCanvas_=0; selection_={}; refresh(); });
        button(undo_,"Undo",[this]{ restore(undoHistory_,redoHistory_); });
        button(redo_,"Redo",[this]{ restore(redoHistory_,undoHistory_); });
        button(preview_,"Preview",[this]{ togglePreview(); });
        button(copy_,"Duplicate",[this]{ duplicate(); });
        button(remove_,"Delete",[this]{ remove(); });
        button(up_,"Raise",[this]{ reorder(1); });
        button(down_,"Lower",[this]{ reorder(-1); });
        button(composite_,"Make Composite",[this]{ makeComposite(); });
        button(apply_,"Assign",[this]{ assign(); });
        button(setProperty_,"Set Property",[this]{ setProperty(); });
        button(setEvent_,"Set Event",[this]{ setEvent(); });
        button(setBinding_,"Set Binding",[this]{ setBinding(); });
        button(setStyle_,"Set Style",[this]{ setStyle(); });
        button(color_,"Color...",[this]{ chooseColor(); });
        button(configuration_,"Canvas...",[this]{ configure(); });
        propertyKey_.setTextWhenNothingSelected("Choose a property");
        propertyKey_.addItemList({"text","x","y","width","height","left","right","top","bottom","relative","autoWidth",
            "autoHeight","minWidth","minHeight","maxWidth","maxHeight","padding","margin","layout","gap","align","columns",
            "rowHeight","fontSize","image","font","background","foreground","border","borderWidth","radii","opacity",
            "minimum","maximum","value","checked","visible","enabled","clip","class","group","tab","tooltip","items","request",
            "target","controlsInput","modal","selectedIndex","dragPayload","dropTarget"},1);
        propertyKey_.onChange=[this]{ showProperty(); };
        compositePart_.setTextWhenNothingSelected("Composite property target");
        compositePart_.onChange=[this]{ showProperty(); };
        bool_.setButtonText("Editable binding");
        propertyValue_.setTextToShowWhenEmpty("Value",juce::Colours::grey);
        styleName_.setTextToShowWhenEmpty("Style name",juce::Colours::grey);
        eventName_.setTextToShowWhenEmpty("FRust handler name",juce::Colours::grey);
        source_.setTextToShowWhenEmpty("State source",juce::Colours::grey);
        events_.addItemList({"activate","change","dismiss","text","checked","value","selectedIndex"},1);
        events_.setSelectedId(1);
        events_.onChange=[this]{ showEvent(); };
        bindingType_.addItemList({"text","number","bool","resource"},1);
        bindingType_.setSelectedId(1);
        state_.addItemList({"normal","hovered","pressed","focused","selected","disabled"},1);
        state_.setSelectedId(1);
        numWidth_.setInputRestrictions(4,"0123456789");
        numHeight_.setInputRestrictions(4,"0123456789");
        resources_.setProvider([this](const String& name,juce::MemoryBlock& bytes) { return store_.resolve(name,bytes); });
        canvases_.onChange=[this] {
            if (canvases_.getSelectedId()>0) { selectedCanvas_=canvases_.getSelectedId()-1; selection_={}; refresh(); }
        };
        modes_.addItemList({"screen","hud","world"},1);
        modes_.onChange=[this] {
            if (auto* current=canvas(); current && modes_.getText()!=current->mode) {
                checkpoint(); current->mode=modes_.getText(); refresh();
            }
        };
        auto updateDimensions=[this] {
            auto* current=canvas();
            if (!current) return;
            const auto width=numWidth_.getText().getIntValue(), height=numHeight_.getText().getIntValue();
            if (width>0 && height>0 && width<=8192 && height<=8192 && (current->extent.x!=width || current->extent.y!=height)) {
                checkpoint(); current->extent={static_cast<double>(width),static_cast<double>(height)}; refresh();
            }
        };
        numWidth_.onReturnKey=updateDimensions;
        numHeight_.onReturnKey=updateDimensions;
        paletteModel_.draggable=true;
        paletteModel_.activate=[this](int i){ if (i>=0) insert(paletteModel_.rows[i],{60,55}); };
        hierarchyModel_.select=[this](int i) {
            if (i>=0 && i<static_cast<int>(order_.size())) { selection_=order_[static_cast<std::size_t>(i)]; fillInspector(); design_.repaint(); }
        };
        design_.select=[this](Point p){ choose(p); };
        design_.start=[this](Point p){ beginDrag(p); };
        design_.move=[this](Point p){ drag(p); };
        design_.end=[this]{ dragStart_.reset(); };
        design_.add=[this](const auto& name,Point p){ insert(name,placement().toCanvas(p)); };
        design_.draw=[this](juce::Graphics& g){ draw(g); };
        for (auto* component : std::vector<juce::Component*>{&canvases_,&modes_,&numWidth_,&numHeight_,
             &palette_,&hierarchy_,&design_,&style_,&parent_,&resource_,&status_,&title_,&propertyKey_,&propertyValue_,
             &styleName_,&state_,&events_,&eventName_,&source_,&bindingType_,&bool_,&compositePart_}) addAndMakeVisible(component);
        status_.setColour(juce::Label::textColourId,juce::Colour(0xffa8bac9));
        title_.setText("Game Interface Designer",juce::dontSendNotification);
        title_.setFont(juce::FontOptions(19.0f,juce::Font::bold));
        addChildComponent(previewSession_.surface());
        reopen();
    }

    void resized() override
    {
        auto area=getLocalBounds().reduced(12);
        auto heading=area.removeFromTop(37);
        title_.setBounds(heading.removeFromLeft(265));
        for (auto* c : std::vector<juce::Component*>{&save_,&reopen_,&addCanvas_,&demo_,&undo_,&redo_,&preview_})
            c->setBounds(heading.removeFromLeft(87).reduced(3,4));
        auto row=area.removeFromTop(35);
        canvases_.setBounds(row.removeFromLeft(170).reduced(3,3));
        modes_.setBounds(row.removeFromLeft(105).reduced(3,3));
        numWidth_.setBounds(row.removeFromLeft(64).reduced(3,3));
        numHeight_.setBounds(row.removeFromLeft(64).reduced(3,3));
        configuration_.setBounds(row.removeFromLeft(106).reduced(3,3));
        status_.setBounds(area.removeFromBottom(29));
        auto lists=area.removeFromLeft(182);
        palette_.setBounds(lists.removeFromTop(lists.getHeight()/2).reduced(3,5));
        hierarchy_.setBounds(lists.reduced(3,5));
        auto inspect=area.removeFromRight(312).reduced(5,5);
        auto row1=inspect.removeFromTop(32);
        for (auto* c : {&copy_,&remove_,&up_,&down_}) c->setBounds(row1.removeFromLeft(74).reduced(2,2));
        style_.setBounds(inspect.removeFromTop(33).reduced(2,2));
        parent_.setBounds(inspect.removeFromTop(33).reduced(2,2));
        resource_.setBounds(inspect.removeFromTop(33).reduced(2,2));
        auto place=[&](juce::Component& item){item.setBounds(inspect.removeFromTop(32).reduced(2,2));};
        auto edit=inspect.removeFromTop(34);
        apply_.setBounds(edit.removeFromRight(100).reduced(2,2));
        composite_.setBounds(edit.removeFromLeft(130).reduced(2,2));
        place(compositePart_);
        place(propertyKey_);
        place(propertyValue_);
        auto editProperty=inspect.removeFromTop(32);
        color_.setBounds(editProperty.removeFromLeft(80).reduced(2,2));
        setProperty_.setBounds(editProperty.removeFromRight(126).reduced(2,2));
        auto styleRow=inspect.removeFromTop(32);
        styleName_.setBounds(styleRow.removeFromLeft(170).reduced(2,2));
        state_.setBounds(styleRow.reduced(2,2));
        place(setStyle_);
        place(events_);
        place(eventName_);
        place(setEvent_);
        auto bind=inspect.removeFromTop(32);
        bindingType_.setBounds(bind.removeFromLeft(111).reduced(2,2));
        bool_.setBounds(bind.reduced(2,2));
        place(source_);
        place(setBinding_);
        design_.setBounds(area.reduced(4));
        previewSession_.surface().setBounds(design_.getBounds());
    }
    void paint(juce::Graphics& g) override { g.fillAll(juce::Colour(background)); }
    bool keyPressed(const juce::KeyPress& e) override
    {
        if (!e.getModifiers().isCommandDown()) return false;
        if (e.getTextCharacter()=='z') { restore(undoHistory_,redoHistory_); return true; }
        if (e.getTextCharacter()=='y') { restore(redoHistory_,undoHistory_); return true; }
        if (e.getTextCharacter()=='s') { save(); return true; }
        return false;
    }

    bool verify(String& error)
    {
        setBounds(0,0,1180,740);
        addCanvas();
        const auto screen=placement();
        const auto where=screen.toScreen({32,32,0,0});
        design_.add("panel",{where.x,where.y});
        const auto panel=selection_;
        const auto* initial=selectedBox();
        if (!initial || initial->rect.x<31) { error="Palette insertion failed."; return false; }
        const auto hit=screen.toScreen({50,50,0,0});
        design_.select({hit.x,hit.y}); design_.start({hit.x,hit.y});
        const auto moved=screen.toScreen({82,90,0,0});
        design_.move({moved.x,moved.y}); design_.end();
        if (!selectedBox() || selectedBox()->rect.x<60) { error="Canvas drag failed."; return false; }
        const auto size=screen.toScreen(selectedBox()->rect);
        design_.select({size.x+size.w,size.y+size.h}); design_.start({size.x+size.w,size.y+size.h});
        design_.move({size.x+size.w+23,size.y+size.h+18}); design_.end();
        if (!selectedBox() || selectedBox()->rect.w<=300) { error="Canvas resize failed."; return false; }

        const auto insertion=screen.toScreen({100,98,0,0});
        design_.add("button",{insertion.x,insertion.y});
        const auto button=selection_;
        parent_.setText(panel,juce::dontSendNotification);
        assign();
        if (!node() || node()->parent!=panel) { error="Hierarchy edit failed."; return false; }
        duplicate();
        if (!node() || selection_==button) { error="Duplicate failed."; return false; }
        reorder(-1);
        remove();
        const auto count=canvas()->nodes.size();
        restore(undoHistory_,redoHistory_);
        if (canvas()->nodes.size()!=count+1) { error="Undo failed."; return false; }
        restore(redoHistory_,undoHistory_);
        if (canvas()->nodes.size()!=count) { error="Redo failed."; return false; }

        demo_.onClick();
        const auto find=std::find_if(order_.begin(),order_.end(),[](const auto& id){return id=="settings";});
        if (find==order_.end()) { error="The demonstration was not loaded."; return false; }
        hierarchy_.selectRow(static_cast<int>(std::distance(order_.begin(),find)),true,true);
        selection_="settings";
        fillInspector();
        propertyKey_.setText("text",juce::dontSendNotification);
        propertyValue_.setText("Open Settings",false);
        setProperty();
        eventName_.setText("open_settings",false);
        setEvent();
        propertyKey_.setText("background",juce::dontSendNotification);
        propertyValue_.setText("246287",false);
        styleName_.setText("fixture-accent",false);
        setStyle();
        resource_.setText("ui/sample.png",juce::dontSendNotification);
        propertyKey_.setText("image",juce::dontSendNotification);
        assign();
        if (!node() || text(node()->properties,"image")!="ui/sample.png") { error="VFS resource selection failed."; return false; }
        propertyKey_.setText("text",juce::dontSendNotification);
        source_.setText("published.total",false);
        bindingType_.setText("number",juce::dontSendNotification);
        bool_.setToggleState(false,juce::dontSendNotification);
        setBinding();
        save();
        auto expected=encode(document_);
        reopen();
        if (encode(document_)!=expected) { error="Saved definitions changed on VFS reopen."; return false; }
        togglePreview();
        if (text(previewSession_.inspect(),"scriptError").isNotEmpty()) {
            error=text(previewSession_.inspect(),"scriptError"); return false;
        }
        const auto area=previewSession_.surface().getLocalBounds();
        const auto transform=Placement::fit({0,0,static_cast<double>(area.getWidth()),static_cast<double>(area.getHeight())},{800,450});
        const auto target=transform.toScreen({153,166,0,0});
        auto click=object();
        put(click,"action","click"); put(click,"x",target.x); put(click,"y",target.y);
        if (!previewSession_.inject(click) || !previewSession_.runtime().find("settings")) {
            error="A saved FRust handler did not run in interactive preview."; return false;
        }
        togglePreview();
        return true;
    }

private:
    Interface* canvas() { return selectedCanvas_>=0 && selectedCanvas_<static_cast<int>(document_.interfaces.size())
        ? &document_.interfaces[static_cast<std::size_t>(selectedCanvas_)] : nullptr; }
    Node* node()
    {
        if (const auto* c=canvas())
            for (auto& n : const_cast<Interface*>(c)->nodes)
                if (n.id==selection_) return &n;
        return nullptr;
    }
    void updateStatus(String text) { status_.setText(std::move(text),juce::dontSendNotification); }
    void checkpoint()
    {
        if (undoHistory_.size()>=64) undoHistory_.erase(undoHistory_.begin());
        undoHistory_.push_back(encode(document_));
        redoHistory_.clear();
    }
    void restore(std::vector<String>& from,std::vector<String>& to)
    {
        if (from.empty()) return;
        Definition restored;
        String error;
        if (!decode(from.back(),restored,error)) { updateStatus(error); return; }
        to.push_back(encode(document_));
        document_=std::move(restored);
        from.pop_back();
        selectedCanvas_=document_.interfaces.empty() ? -1 : std::clamp(selectedCanvas_,0,static_cast<int>(document_.interfaces.size())-1);
        refresh();
    }
    void reopen()
    {
        String error;
        Definition proposed;
        if (!store_.load(proposed,error)) { updateStatus(error); return; }
        document_=std::move(proposed);
        resourceNames_=store_.resources();
        undoHistory_.clear(); redoHistory_.clear();
        selectedCanvas_=document_.interfaces.empty() ? -1 : 0;
        selection_={};
        refresh();
        updateStatus("Project interface definitions loaded.");
    }
    void save()
    {
        String error;
        if (document_.script=="ui/demo.frust") {
            Definition demo;
            if (!store_.installDemo(demo,error)) { updateStatus(error); return; }
        }
        updateStatus(store_.save(document_,error) ? "Saved to the project VFS." : error);
    }
    void addCanvas()
    {
        if (document_.interfaces.size()>=32) return;
        checkpoint();
        Interface file;
        for (int i=1;;++i) {
            file.id="canvas-"+String(i);
            if (std::none_of(document_.interfaces.begin(),document_.interfaces.end(),[&](const auto& c){return c.id==file.id;})) break;
        }
        document_.interfaces.push_back(std::move(file));
        selectedCanvas_=static_cast<int>(document_.interfaces.size())-1;
        selection_={};
        refresh();
    }
    void refresh()
    {
        canvases_.clear(juce::dontSendNotification);
        for (std::size_t i=0;i<document_.interfaces.size();++i)
            canvases_.addItem(document_.interfaces[i].id,static_cast<int>(i)+1);
        canvases_.setSelectedId(selectedCanvas_+1,juce::dontSendNotification);
        if (const auto* current=canvas()) {
            modes_.setText(current->mode,juce::dontSendNotification);
            numWidth_.setText(String(current->extent.x,0),false);
            numHeight_.setText(String(current->extent.y,0),false);
        }
        paletteModel_.rows.clear();
        for (const auto& type : kinds()) paletteModel_.rows.add(type);
        for (const auto& [name,definition] : document_.composites) { (void)definition; paletteModel_.rows.add(name); }
        palette_.updateContent();
        hierarchyModel_.rows.clear();
        order_.clear();
        if (const auto* current=canvas()) {
            const auto branch=[&](const auto& self,const String& parent,int depth)->void {
                if (depth>32) return;
                for (const auto& n : current->nodes)
                    if (n.parent==parent) {
                        hierarchyModel_.rows.add(String::repeatedString("   ",depth)+n.id);
                        order_.push_back(n.id);
                        self(self,n.id,depth+1);
                    }
            };
            branch(branch,{},0);
        }
        hierarchy_.updateContent();
        fillInspector();
        redraw();
    }
    void fillInspector()
    {
        style_.clear(juce::dontSendNotification);
        parent_.clear(juce::dontSendNotification);
        resource_.clear(juce::dontSendNotification);
        style_.setTextWhenNothingSelected("Assigned style");
        parent_.setTextWhenNothingSelected("Parent component");
        resource_.setTextWhenNothingSelected("Choose a VFS resource");
        compositePart_.clear(juce::dontSendNotification);
        compositePart_.addItem("Component root",1);
        const auto* selected=node();
        if (!selected) { propertyValue_.clear(); eventName_.clear(); source_.clear(); return; }
        if (const auto* styles=document_.styles.getDynamicObject()) {
            int i=1;
            for (const auto& row : styles->getProperties()) style_.addItem(row.name.toString(),i++);
        }
        style_.addItem("Inherit",512);
        style_.setText(selected->style.isEmpty() ? "Inherit" : selected->style,juce::dontSendNotification);
        parent_.addItem("Canvas",1);
        int i=2;
        for (const auto& id : order_) if (id!=selection_) parent_.addItem(id,i++);
        parent_.setText(selected->parent.isEmpty() ? "Canvas" : selected->parent,juce::dontSendNotification);
        resource_.addItemList(resourceNames_,1);
        if (const auto definition=document_.composites.find(selected->kind); definition!=document_.composites.end()) {
            int index=2;
            for (const auto& part : definition->second) compositePart_.addItem(part.id,index++);
        }
        compositePart_.setSelectedId(1,juce::dontSendNotification);
        styleName_.setText(selected->style,false);
        showProperty();
        showEvent();
    }
    void assign()
    {
        auto* selected=node();
        if (!selected) return;
        checkpoint();
        selected->parent=parent_.getText()=="Canvas" ? String{} : parent_.getText();
        selected->style=style_.getText()=="Inherit" ? String{} : style_.getText();
        const auto resource=resource_.getText();
        if (resource.isNotEmpty()) {
            juce::MemoryBlock bytes;
            if (!store_.resolve(resource,bytes)) { restore(undoHistory_,redoHistory_); updateStatus("The selected VFS resource is unavailable."); return; }
            const auto key=propertyKey_.getText()=="font" || resource.endsWithIgnoreCase(".ttf") || resource.endsWithIgnoreCase(".otf")
                ? "font" : "image";
            put(selected->properties,key,resource);
        }
        String error;
        if (!validate(document_,error)) { restore(undoHistory_,redoHistory_); updateStatus(error); return; }
        refresh();
        updateStatus("Component updated.");
    }
    void showProperty()
    {
        const auto* selected=node();
        if (!selected) return;
        const auto name=propertyKey_.getText();
        auto value=get(selected->properties,name.toRawUTF8());
        if (compositePart_.getSelectedId()>1) {
            const auto part=compositePart_.getText();
            const auto overrides=get(selected->properties,"overrides");
            value=get(get(overrides,part.toRawUTF8()),name.toRawUTF8());
            if (value.isVoid())
                if (const auto entry=document_.composites.find(selected->kind); entry!=document_.composites.end())
                    for (const auto& candidate : entry->second)
                        if (candidate.id==part) value=get(candidate.properties,name.toRawUTF8());
        }
        if (const auto* list=value.getArray()) {
            juce::StringArray lines;
            for (const auto& row : *list) lines.add(row.toString());
            propertyValue_.setText(lines.joinIntoString("|"),false);
        } else propertyValue_.setText(value.toString(),false);
        const auto binding=get(selected->bindings,name.toRawUTF8());
        source_.setText(text(binding,"source"),false);
        bool_.setToggleState(flag(binding,"write"),juce::dontSendNotification);
        auto type=text(binding,"type",propertyType(name));
        bindingType_.setText(type,juce::dontSendNotification);
    }
    void showEvent()
    {
        if (const auto* selected=node())
            eventName_.setText(text(selected->events,events_.getText().toRawUTF8()),false);
    }
    std::optional<var> typedValue(const String& property)
    {
        const auto type=propertyType(property), entry=propertyValue_.getText();
        if (type=="text" || type=="resource") return compatible(type,entry) ? std::optional<var>(entry) : std::nullopt;
        if (type=="list") {
            juce::Array<var> values;
            for (const auto& row : juce::StringArray::fromTokens(entry,"|",{})) values.add(row);
            return var(values);
        }
        if (type=="number" || type=="bool") {
            var value;
            if (juce::JSON::parse("["+entry+"]",value).wasOk() && value.isArray()
                && value.getArray()->size()==1 && compatible(type,(*value.getArray())[0]))
                return (*value.getArray())[0];
        }
        return {};
    }
    void setProperty()
    {
        auto* selected=node();
        const auto key=propertyKey_.getText();
        const auto value=typedValue(key);
        if (!selected || !value) { updateStatus("Choose a property and enter a value of the required type."); return; }
        checkpoint();
        if (compositePart_.getSelectedId()>1) {
            const auto part=compositePart_.getText();
            auto overrides=get(selected->properties,"overrides");
            auto selectedPart=get(overrides,part.toRawUTF8());
            put(selectedPart,key,*value);
            put(overrides,part,selectedPart);
            put(selected->properties,"overrides",overrides);
        } else put(selected->properties,key,*value);
        refresh();
        updateStatus("Property updated.");
    }
    void setEvent()
    {
        auto* selected=node();
        const auto event=events_.getText(), name=eventName_.getText().trim();
        if (!selected || event.isEmpty() || (name.isNotEmpty() && !checkId(name))) {
            updateStatus("Choose an event and enter a FRust handler name.");
            return;
        }
        checkpoint();
        if (name.isEmpty()) {
            if (auto* events=selected->events.getDynamicObject()) events->removeProperty(event);
        } else put(selected->events,event,name);
        refresh();
    }
    void setBinding()
    {
        auto* selected=node();
        const auto property=propertyKey_.getText(), source=source_.getText().trim();
        const auto type=bindingType_.getText(), propertyKind=propertyType(property);
        const bool editable=bool_.getToggleState();
        if (!selected || !checkId(source) || type.isEmpty() || propertyKind.isEmpty()
            || (type!=propertyKind && (propertyKind!="text" || editable))) {
            updateStatus("Choose a property and a compatible binding type.");
            return;
        }
        if (editable && source.startsWith("published.")) {
            updateStatus("Published authoritative values are read-only.");
            return;
        }
        auto binding=object();
        put(binding,"source",source); put(binding,"type",type); put(binding,"write",editable);
        if (type!=propertyKind) put(binding,"conversion","text");
        checkpoint();
        put(selected->bindings,property,binding);
        refresh();
    }
    void setStyle()
    {
        const auto name=styleName_.getText().trim();
        const auto key=propertyKey_.getText();
        const auto value=typedValue(key);
        if (!checkId(name) || !value) { updateStatus("Enter a style name, then choose a property and value."); return; }
        checkpoint();
        auto style=get(document_.styles,name.toRawUTF8());
        if (state_.getText()=="normal") put(style,key,*value);
        else {
            const auto state=state_.getText();
            auto overrides=get(style,state.toRawUTF8());
            put(overrides,key,*value);
            put(style,state,overrides);
        }
        put(document_.styles,name,style);
        if (auto* selected=node()) {
            selected->style=name;
            const auto componentClass=text(selected->properties,"class");
            if (checkId(componentClass)) put(document_.classes,componentClass,name);
        }
        refresh();
    }
    void chooseColor()
    {
        class ColorPicker final : public juce::Component {
        public:
            ColorPicker(juce::Colour start,std::function<void(juce::Colour)> changed) {
                selector.setCurrentColour(start);
                addAndMakeVisible(selector);
                addAndMakeVisible(ok);
                ok.onClick=[this,changed=std::move(changed)] {
                    changed(selector.getCurrentColour());
                    if (auto* box=findParentComponentOfClass<juce::CallOutBox>()) box->dismiss();
                };
                setSize(275,320);
            }
            void resized() override {
                auto area=getLocalBounds();
                ok.setBounds(area.removeFromBottom(30).reduced(6,3));
                selector.setBounds(area);
            }
            juce::ColourSelector selector;
            juce::TextButton ok{"Use Color"};
        };
        juce::Component::SafePointer<Designer> self(this);
        auto picker=std::make_unique<ColorPicker>(juce::Colour::fromString(propertyValue_.getText().removeCharacters("#")),
            [self](juce::Colour selected){ if (self) self->propertyValue_.setText(selected.toString(),false); });
        juce::CallOutBox::launchAsynchronously(std::move(picker),color_.getScreenBounds(),nullptr);
    }
    void configure()
    {
        const auto* current=canvas();
        if (!current) return;
        const auto xyz=[](Vec3 v){return String(v.x,3)+", "+String(v.y,3)+", "+String(v.z,3);};
        auto* dialog=new juce::AlertWindow("Canvas settings","Configure placement and the optional VFS script.",juce::MessageBoxIconType::NoIcon);
        dialog->addTextEditor("script",document_.script,"FRust script");
        dialog->addTextEditor("style",current->style,"Canvas style");
        dialog->addTextEditor("layer",String(current->layer),"Layer");
        dialog->addTextEditor("origin",xyz(current->plane.origin),"World origin x, y, z");
        dialog->addTextEditor("across",xyz(current->plane.across),"World width vector");
        dialog->addTextEditor("down",xyz(current->plane.down),"World height vector");
        dialog->addComboBox("startup",{"Show at startup","Instantiate on demand"},"Activation");
        dialog->getComboBoxComponent("startup")->setSelectedId(current->automatic ? 1 : 2);
        dialog->addComboBox("scaling",{"Fit viewport","Stretch to viewport"},"Scaling");
        dialog->getComboBoxComponent("scaling")->setSelectedId(current->stretch ? 2 : 1);
        dialog->addTextEditor("anchor",current->anchor,"World entity ID");
        dialog->addComboBox("vrPlacement",{"Default","Player","Headset","Left controller","Right controller"},"VR attachment");
        const juce::StringArray attachments{"world","player","head","left","right"};
        dialog->getComboBoxComponent("vrPlacement")->setSelectedId(attachments.indexOf(current->vrAttachment)+1);
        dialog->addTextEditor("vrScale",String(current->vrScale,3),"VR scale");
        dialog->addComboBox("vrPointer",{"Interactive","Display only"},"VR pointer");
        dialog->getComboBoxComponent("vrPointer")->setSelectedId(current->vrInteractive ? 1 : 2);
        dialog->addButton("Apply",1,juce::KeyPress(juce::KeyPress::returnKey));
        dialog->addButton("Cancel",0,juce::KeyPress(juce::KeyPress::escapeKey));
        const auto id=current->id;
        juce::Component::SafePointer<Designer> self(this);
        dialog->enterModalState(true,juce::ModalCallbackFunction::create([self,dialog,id,attachments](int response) {
            if (!self || response!=1 || !self->canvas() || self->canvas()->id!=id) return;
            const auto read=[&](const char* key,Vec3& value) {
                var data;
                if (!juce::JSON::parse("["+dialog->getTextEditorContents(key)+"]",data).wasOk()
                    || !data.isArray() || data.getArray()->size()!=3) return false;
                const auto& axes=*data.getArray();
                for (const auto& axis : axes) if (!compatible("number",axis)) return false;
                value={static_cast<double>(axes[0]),static_cast<double>(axes[1]),static_cast<double>(axes[2])};
                return true;
            };
            auto plane=self->canvas()->plane;
            const auto script=dialog->getTextEditorContents("script").trim();
            const auto anchor=dialog->getTextEditorContents("anchor").trim();
            const auto style=dialog->getTextEditorContents("style").trim();
            const auto scale=dialog->getTextEditorContents("vrScale").getDoubleValue();
            const auto attachment=dialog->getComboBoxComponent("vrPlacement")->getSelectedId()-1;
            if (!assetReference(script) || (anchor.isNotEmpty() && !checkId(anchor))
                || (style.isNotEmpty() && !get(self->document_.styles,style.toRawUTF8()).isObject())
                || !std::isfinite(scale) || scale<0.1 || scale>4 || !juce::isPositiveAndBelow(attachment,attachments.size())
                || !read("origin",plane.origin) || !read("across",plane.across) || !read("down",plane.down)) {
                self->updateStatus("Canvas settings are invalid."); return;
            }
            self->checkpoint();
            auto* changed=self->canvas();
            changed->plane=plane; changed->anchor=anchor; changed->style=style;
            changed->vrScale=scale; changed->vrAttachment=attachments[attachment];
            changed->vrInteractive=dialog->getComboBoxComponent("vrPointer")->getSelectedId()==1;
            changed->layer=dialog->getTextEditorContents("layer").getIntValue();
            changed->automatic=dialog->getComboBoxComponent("startup")->getSelectedId()==1;
            changed->stretch=dialog->getComboBoxComponent("scaling")->getSelectedId()==2;
            self->document_.script=script;
            self->refresh();
        }),true);
    }
    Definition previewDefinition()
    {
        auto definition=document_;
        const auto* chosen=canvas();
        if (!chosen) return {};
        for (auto& item : definition.interfaces) if (item.id==chosen->id) { item.mode="screen"; item.automatic=true; }
        return definition;
    }
    void togglePreview()
    {
        previewing_=!previewing_;
        preview_.setButtonText(previewing_ ? "Design" : "Preview");
        design_.setVisible(!previewing_);
        previewSession_.surface().setVisible(previewing_);
        if (previewing_) {
            String error;
            const auto provider=[this](const String& reference,juce::MemoryBlock& bytes){return store_.resolve(reference,bytes);};
            juce::MemoryBlock script;
            const bool embedded=document_.script=="ui/demo.frust" && !store_.resolve(document_.script,script);
            previewSession_.open(previewDefinition(),provider,embedded,error);
            if (error.isNotEmpty()) updateStatus(error);
            else if (const auto scriptError=text(previewSession_.inspect(),"scriptError"); scriptError.isNotEmpty()) updateStatus(scriptError);
            else updateStatus("Interactive preview runs in an independent UI session.");
            if (previewSession_.surface().isShowing()) previewSession_.surface().grabKeyboardFocus();
        } else previewSession_.clear();
    }
    void redraw()
    {
        Definition d=previewDefinition();
        d.script.clear();
        String error;
        if (designRuntime_.load(std::move(d),error)) designRuntime_.update();
        else updateStatus(error);
        design_.repaint();
    }
    Placement placement()
    {
        const auto* c=canvas();
        return Placement::fit({18,18,static_cast<double>(std::max(1,design_.getWidth()-36)),
             static_cast<double>(std::max(1,design_.getHeight()-36))},c ? c->extent : Point{800,450});
    }
    const Box* selectedBox()
    {
        const auto* c=canvas();
        const auto* ui=c ? designRuntime_.find(c->id) : nullptr;
        if (ui)
            for (const auto& b : ui->boxes()) if (b.id==selection_) return &b;
        return nullptr;
    }
    void draw(juce::Graphics& g)
    {
        g.fillAll(juce::Colour(0xff0f161e));
        const auto p=placement();
        auto screen=toRect(p.screen);
        g.setColour(juce::Colour(0xff222e3b));
        g.fillRect(screen);
        g.setColour(juce::Colour(0xff354759));
        g.drawRect(screen);
        if (auto* c=canvas())
            if (auto* ui=designRuntime_.find(c->id)) {
                juce::Graphics::ScopedSaveState saved(g);
                g.reduceClipRegion(screen.getSmallestIntegerContainer());
                g.addTransform(juce::AffineTransform::scale(static_cast<float>(p.screen.w/p.extent.x),
                    static_cast<float>(p.screen.h/p.extent.y)).translated(screen.getX(),screen.getY()));
                drawInterface(g,*ui,resources_);
            }
        if (const auto* box=selectedBox()) {
            const auto selection=toRect(p.toScreen(box->rect));
            g.setColour(juce::Colour(accent));
            g.drawRect(selection,1.5f);
            g.fillRect(selection.getRight()-4.0f,selection.getBottom()-4.0f,9.0f,9.0f);
            if (dragStart_) {
                g.drawVerticalLine(juce::roundToInt(selection.getX()),screen.getY(),screen.getBottom());
                g.drawHorizontalLine(juce::roundToInt(selection.getY()),screen.getX(),screen.getRight());
            }
        }
    }
    void choose(Point screen)
    {
        if (const auto* b=selectedBox()) {
            const auto resize=placement().toScreen(b->rect);
            if (std::abs(resize.x+resize.w-screen.x)<9 && std::abs(resize.y+resize.h-screen.y)<9) return;
        }
        selection_={};
        if (auto* c=canvas())
            if (auto* ui=designRuntime_.find(c->id)) {
                const auto p=placement().toCanvas(screen);
                for (auto b=ui->boxes().rbegin(); b!=ui->boxes().rend(); ++b)
                    if (b->rect.contains(p) && b->clip.contains(p)) {
                        for (const auto& candidate : c->nodes)
                            if (candidate.id==b->id || b->id.startsWith(candidate.id+".")) { selection_=candidate.id; break; }
                        if (selection_.isNotEmpty()) break;
                    }
            }
        const auto found=std::find(order_.begin(),order_.end(),selection_);
        if (found!=order_.end()) hierarchy_.selectRow(static_cast<int>(std::distance(order_.begin(),found)),true,true);
        fillInspector();
        design_.repaint();
    }
    void beginDrag(Point screen)
    {
        const auto* n=node();
        const auto* b=selectedBox();
        if (!n || !b) return;
        const auto placementValue=placement();
        const auto view=placementValue.toScreen(b->rect);
        resizing_=std::abs(view.x+view.w-screen.x)<9 && std::abs(view.y+view.h-screen.y)<9;
        dragStart_=placementValue.toCanvas(screen);
        starting_={number(n->properties,"x"),number(n->properties,"y"),b->rect.w,b->rect.h};
        savedDrag_=false;
    }
    void drag(Point screen)
    {
        auto* n=node();
        if (!dragStart_ || !n) return;
        const auto p=placement().toCanvas(screen);
        auto dx=p.x-dragStart_->x, dy=p.y-dragStart_->y;
        if (!savedDrag_) { checkpoint(); savedDrag_=true; }
        const auto snap=[](double a){return 8*std::round(a/8);};
        if (resizing_) {
            put(n->properties,"width",std::max(16.0,snap(starting_.w+dx)));
            put(n->properties,"height",std::max(16.0,snap(starting_.h+dy)));
        } else {
            auto options=n->properties;
            if (auto* writable=options.getDynamicObject())
                for (const auto* property : {"left","right","top","bottom","relative"}) writable->removeProperty(property);
            put(n->properties,"x",snap(starting_.x+dx)); put(n->properties,"y",snap(starting_.y+dy));
        }
        fillInspector();
        redraw();
    }
    void insert(const String& kind,Point position)
    {
        if (!canvas()) addCanvas();
        auto* current=canvas();
        if (!current || kind.isEmpty() || current->nodes.size()>=maximumNodes) return;
        checkpoint();
        selection_=appendId(kind,current->nodes);
        auto options=defaultProperties(kind);
        put(options,"x",std::max(0.0,position.x)); put(options,"y",std::max(0.0,position.y));
        current->nodes.push_back({selection_,{},kind,{},options,{}, {}});
        refresh();
    }
    std::vector<Node> subtree(const Interface& current)
    {
        std::vector<Node> result;
        const auto append=[&](const auto& self,const String& id,int depth)->void {
            if (depth>32) return;
            for (const auto& n : current.nodes) if (n.id==id) { result.push_back(n); break; }
            for (const auto& n : current.nodes) if (n.parent==id) self(self,n.id,depth+1);
        };
        append(append,selection_,0);
        return result;
    }
    void duplicate()
    {
        auto* current=canvas();
        if (!current || !node()) return;
        auto copies=subtree(*current);
        if (copies.empty() || current->nodes.size()+copies.size()>maximumNodes) return;
        checkpoint();
        std::map<String,String> ids;
        for (auto& copy : copies) {
            const auto old=copy.id;
            copy.id=appendId(copy.id,current->nodes);
            ids[old]=copy.id;
            if (const auto found=ids.find(copy.parent); found!=ids.end()) copy.parent=found->second;
            copy.properties=copy.properties.clone(); copy.events=copy.events.clone(); copy.bindings=copy.bindings.clone();
            current->nodes.push_back(copy);
        }
        selection_=copies.front().id;
        refresh();
    }
    void remove()
    {
        auto* current=canvas();
        if (!current || !node()) return;
        checkpoint();
        const auto removals=subtree(*current);
        std::erase_if(current->nodes,[&](const auto& n){
            return std::any_of(removals.begin(),removals.end(),[&](const auto& candidate){return candidate.id==n.id;});});
        selection_={};
        refresh();
    }
    void reorder(int direction)
    {
        auto* current=canvas();
        auto* selected=node();
        if (!current || !selected) return;
        const int index=static_cast<int>(selected-current->nodes.data());
        for (int neighbor=index+direction;neighbor>=0 && neighbor<static_cast<int>(current->nodes.size());neighbor+=direction)
            if (current->nodes[static_cast<std::size_t>(neighbor)].parent==selected->parent) {
                checkpoint();
                std::swap(*selected,current->nodes[static_cast<std::size_t>(neighbor)]);
                refresh();
                return;
            }
    }
    void makeComposite()
    {
        auto* current=canvas();
        if (!current || !node()) return;
        auto selected=subtree(*current);
        if (selected.empty()) return;
        for (const auto& n : selected)
            if (document_.composites.contains(n.kind)) { updateStatus("A composite contains standard controls."); return; }
        checkpoint();
        auto name=selection_+"-component";
        while (document_.composites.contains(name)) name+="x";
        selected.front().parent={};
        selected.front().properties=selected.front().properties.clone();
        put(selected.front().properties,"x",0); put(selected.front().properties,"y",0);
        document_.composites[name]=std::move(selected);
        refresh();
        updateStatus("The composite is available in the component palette.");
    }

    ProjectUi store_;
    Definition document_;
    Session previewSession_;
    Runtime designRuntime_;
    Resources resources_;
    juce::TextButton save_,reopen_,addCanvas_,demo_,undo_,redo_,preview_,copy_,remove_,up_,down_,composite_,apply_;
    juce::TextButton configuration_,setProperty_,setStyle_,setEvent_,setBinding_,color_;
    juce::ComboBox canvases_,modes_,style_,parent_,resource_,propertyKey_,state_,events_,bindingType_,compositePart_;
    juce::TextEditor numWidth_,numHeight_,propertyValue_,styleName_,eventName_,source_;
    juce::ToggleButton bool_;
    juce::StringArray resourceNames_;
    juce::Label title_,status_;
    Rows paletteModel_,hierarchyModel_;
    juce::ListBox palette_,hierarchy_;
    Canvas design_;
    int selectedCanvas_=-1;
    String selection_;
    std::vector<String> order_,undoHistory_,redoHistory_;
    std::optional<Point> dragStart_;
    Rect starting_;
    bool previewing_{},resizing_{},savedDrag_{};
};

class Window final : public juce::DocumentWindow {
public:
    Window(creation::assets::ProjectSession project,project::GameDocumentInfo game)
        : DocumentWindow("Game Interface Designer",juce::Colour(background),allButtons)
    {
        setUsingNativeTitleBar(true);
        setContentOwned(new Designer(std::move(project),std::move(game)),true);
        setResizable(true,true);
        centreWithSize(1180,740);
        setVisible(true);
    }
    void closeButtonPressed() override { setVisible(false); }
};
}
std::unique_ptr<juce::DocumentWindow> openDesigner(creation::assets::ProjectSession project,project::GameDocumentInfo game)
{
    return std::make_unique<Window>(std::move(project),std::move(game));
}

bool verifyDesigner(String& error)
{
    creation::suite::SuiteSettingsStore store;
    auto settings=store.load(error);
    if (error.isNotEmpty()) return false;
    creation::assets::ProjectSession project;
    if (!creation::assets::ProjectWorkspaceService::createProject(settings,creation::assets::SuiteAppDomain::engine,
         "ENG-009 interface verification "+juce::Uuid().toString().substring(0,8),"1.0","0.0.1",project,error)) return false;
    const auto id=project.getProjectId();
    ce::project::GameDocumentInfo game;
    game.id="verification";
    game.name="Interface Verification";
    juce::Image sample(juce::Image::ARGB,16,16,true);
    {
        juce::Graphics paint(sample);
        paint.fillAll(juce::Colour(0xff367fa9));
    }
    juce::MemoryOutputStream bytes;
    bool succeeded=false;
    if (juce::PNGImageFormat().writeImageToStream(sample,bytes) &&
        project.writeEntry(game.assetRoot()+"ui/sample.png",bytes.getMemoryBlock())) {
        {
            Designer designer(project,game);
            succeeded=designer.verify(error);
        }
    } else error="The fixture could not store an image in the project VFS.";
    if (succeeded) {
        project::GameDocumentInfo demo;
        project::SceneDocumentInfo scene;
        succeeded=vr::InstallDemo(project,demo,scene,error);
        creation::assets::ProjectSession reopened;
        juce::Array<project::GameDocumentInfo> games;
        Definition interfaces;
        juce::ValueTree content;
        juce::MemoryBlock script;
        if (succeeded) succeeded=creation::assets::ProjectWorkspaceService::openProject(settings,id,reopened,error)
            && project::EngineGameDocumentStore::loadGames(reopened,games,error)
            && std::any_of(games.begin(),games.end(),[&](const auto& game) {
                return game.id==demo.id && game.vr.presentation==engine::vr::Presentation::both
                    && game.vr.replicateTracking && game.playerSlots.size()==2;
            })
            && project::EngineGameDocumentStore::readSceneState(reopened,demo,scene,content,error)
            && content.getChildWithName("Entities").getNumChildren()>=5
            && ProjectUi(reopened,demo).load(interfaces,error)
            && ProjectUi(reopened,demo).resolve(interfaces.script,script)
            && std::any_of(interfaces.interfaces.begin(),interfaces.interfaces.end(),[](const auto& canvas) {
                return canvas.vrAttachment=="left";
            });
        if (!succeeded && error.isEmpty()) error="The OpenXR Gameplay Lab could not be reopened from the project VFS.";
    }
    String cleanup;
    if (!creation::assets::ProjectContainerService::deleteProject(settings,id,cleanup)) {
        if (error.isNotEmpty()) error+=" ";
        error+="Could not remove verification project "+id+". "+cleanup;
        return false;
    }
    return succeeded;
}
}
