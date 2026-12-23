#include <JuceHeader.h>
#include "ExportCommands.h"
#include <array>
#include <map>
#include <thread>

namespace ce::deployment
{
namespace
{
class ExportDialog final : public juce::Component {
public:
    ExportDialog(creation::assets::ProjectSession project,project::GameDocumentInfo game)
        : project_(std::move(project)),game_(std::move(game))
    {
        juce::String error;
        LoadProfiles(project_,game_,profiles_,error);
        addAndMakeVisible(select_);
        select_.onChange=[this]{load(select_.getSelectedItemIndex());};
        addAndMakeVisible(properties_);
        addAndMakeVisible(path_);
        path_.setTextToShowWhenEmpty("New distribution directory",juce::Colours::darkgrey);
        configure("New profile",new_,[this] {
            auto profile=DefaultProfile(game_);
            profile.id="export-"+juce::Uuid().toString().substring(0,8);
            profiles_.push_back(std::move(profile));
            refresh(static_cast<int>(profiles_.size()-1));
        });
        configure("Save profile",save_,[this]{save();});
        configure("Choose folder",browse_,[this]{browse();});
        configure("Validate",validate_,[this]{run(true);});
        configure("Export game",export_,[this]{run(false);});
        configure("Open output",reveal_,[this]{lastOutput_.revealToUser();});
        configure("Launch game",launch_,[this]{launch();});
        addAndMakeVisible(log_);
        log_.setMultiLine(true,true);
        log_.setReadOnly(true);
        log_.setScrollbarsShown(true);
        if (profiles_.empty()) profiles_.push_back(DefaultProfile(game_));
        refresh(0);
        if (error.isNotEmpty()) report(error);
        setSize(790,735);
    }

    void resized() override
    {
        auto area=getLocalBounds().reduced(18);
        auto row=area.removeFromTop(30);
        save_.setBounds(row.removeFromRight(112));
        new_.setBounds(row.removeFromRight(120).reduced(4,0));
        select_.setBounds(row);
        area.removeFromTop(9);
        auto decisions=area.removeFromBottom(34);
        launch_.setBounds(decisions.removeFromRight(120));
        reveal_.setBounds(decisions.removeFromRight(120).reduced(4,0));
        export_.setBounds(decisions.removeFromRight(130).reduced(4,0));
        validate_.setBounds(decisions.removeFromRight(100).reduced(4,0));
        area.removeFromBottom(8);
        log_.setBounds(area.removeFromBottom(174));
        area.removeFromBottom(8);
        auto location=area.removeFromBottom(33);
        browse_.setBounds(location.removeFromRight(118));
        path_.setBounds(location.reduced(0,2).withTrimmedRight(7));
        area.removeFromBottom(8);
        properties_.setBounds(area);
    }

private:
    using String=juce::String;
    template<class Function>
    void configure(const char* name,juce::TextButton& button,Function action)
    {
        button.setButtonText(name);
        button.onClick=std::move(action);
        addAndMakeVisible(button);
    }

    void refresh(int index)
    {
        select_.clear(juce::dontSendNotification);
        for (std::size_t i=0;i<profiles_.size();++i) select_.addItem(profiles_[i].id,static_cast<int>(i+1));
        select_.setSelectedItemIndex(index,juce::dontSendNotification);
        load(index);
        reveal_.setEnabled(lastOutput_.isDirectory());
        launch_.setEnabled(lastOutput_.getChildFile("client/DjehutiGamePlayer.exe").existsAsFile());
    }

    void load(int index)
    {
        if (index<0 || index>=static_cast<int>(profiles_.size())) return;
        properties_.clear();
        values_.clear();
        const auto profile=ToJson(profiles_[static_cast<size_t>(index)]);
        juce::Array<juce::PropertyComponent*> fields;
        const auto entry=[&](const char* key,const char* label,int width,const juce::StringArray& choices={}) {
            auto& item=values_[key];
            item=Get(profile,key);
            if (choices.isEmpty()) fields.add(new juce::TextPropertyComponent(item,label,width,false));
            else {
                juce::Array<juce::var> options;
                for (const auto& option : choices) options.add(option);
                fields.add(new juce::ChoicePropertyComponent(item,label,choices,options));
            }
        };
        entry("id","Profile ID",96);
        entry("title","Game title",120);
        entry("applicationId","Application identifier",96);
        entry("publisher","Publisher",120);
        entry("version","Version",48);
        entry("target","Distribution",32,{"desktop","vr","desktop-vr","server","combined"});
        entry("architecture","Architecture",8,{"x64"});
        entry("configuration","Runtime build",8,{"Debug","Release"});
        entry("icon","Game-relative icon path",400);
        entry("startup","Startup UI VFS path",400);
        entry("entryScene","Entry scene ID (blank uses game default)",96);
        properties_.addSection("Application and target",fields);
        fields.clear();
        entry("world","Default world",64);
        entry("port","Default multiplayer port",5);
        entry("provider","Persistence provider",16,{"memory","sqlite","rocksdb"});
        entry("regionSize","Region size in meters",7);
        entry("streamRadius","Streaming radius in cells",2);
        entry("neighborhood","Region neighborhood",20,{"cube","face-distance"});
        entry("logging","Logging",16,{"quiet","info","debug"});
        for (const auto& [key,label] : std::array<std::pair<const char*,const char*>,2>{{
                 {"archive","Create downloadable ZIP"},{"diagnostics","Enable local developer diagnostics"}}}) {
            auto& item=values_[key];
            item=Get(profile,key);
            fields.add(new juce::BooleanPropertyComponent(item,label,"Enabled"));
        }
        include_=profiles_[static_cast<size_t>(index)].include.joinIntoString("\n");
        fields.add(new juce::TextPropertyComponent(include_,"Explicit VFS includes (one per line)",16000,true));
        exclude_=profiles_[static_cast<size_t>(index)].exclude.joinIntoString("\n");
        fields.add(new juce::TextPropertyComponent(exclude_,"Exclusions (asset:<id>, path, or dir/; required content is never dropped)",16000,true));
        properties_.addSection("Runtime and resources",fields);
    }

    bool editProfile(Profile& result)
    {
        auto row=Object();
        for (const auto& [key,value] : values_) Put(row,key.toRawUTF8(),value.getValue());
        juce::Array<juce::var> rules;
        auto lines=juce::StringArray::fromLines(include_.toString());
        lines.trim();
        lines.removeEmptyStrings();
        for (const auto& line : lines) rules.add(line);
        Put(row,"include",rules);
        juce::Array<juce::var> excluded;
        auto excludeLines=juce::StringArray::fromLines(exclude_.toString());
        excludeLines.trim();
        excludeLines.removeEmptyStrings();
        for (const auto& line : excludeLines) excluded.add(line);
        Put(row,"exclude",excluded);
        String error;
        if (FromJson(row,result,error)) return true;
        report(error);
        return false;
    }

    void save()
    {
        const auto index=select_.getSelectedItemIndex();
        Profile value;
        if (index<0 || !editProfile(value)) return;
        auto saved=profiles_;
        saved[static_cast<size_t>(index)]=std::move(value);
        String error;
        if (!SaveProfiles(project_,game_,saved,error)) { report(error); return; }
        profiles_=std::move(saved);
        refresh(index);
        report("Export profile saved to the project.");
    }

    void browse()
    {
        chooser_=std::make_unique<juce::FileChooser>("Choose the parent folder for this distribution");
        juce::Component::SafePointer<ExportDialog> self(this);
        chooser_->launchAsync(juce::FileBrowserComponent::openMode|juce::FileBrowserComponent::canSelectDirectories,
            [self](const juce::FileChooser& chooser) {
                if (!self || !chooser.getResult().isDirectory()) return;
                Profile p;
                if (self->editProfile(p))
                    self->path_.setText(chooser.getResult().getChildFile(p.applicationId+"-"+p.version+"-"+p.id).getFullPathName());
            });
    }

    void report(const String& message)
    {
        log_.moveCaretToEnd();
        if (log_.getText().length()>200000) log_.clear();
        log_.insertTextAtCaret(message+"\n");
    }

    void run(bool validating)
    {
        if (active_) return;
        ExportRequest request;
        if (!editProfile(request.profile)) return;
        if (!validating && !juce::File::isAbsolutePath(path_.getText().trim())) {
            report("Enter an absolute path for a new output directory.");
            return;
        }
        request.project=project_;
        request.game=game_;
        if (!validating) request.output=juce::File(path_.getText().trim());
        active_=true;
        validate_.setEnabled(false); export_.setEnabled(false); save_.setEnabled(false);
        juce::Component::SafePointer<ExportDialog> self(this);
        job_=std::jthread([self,request=std::move(request),validating] {
            juce::var result;
            String error;
            const auto ok=ExportGame(request,validating,result,error,[self](const auto& stage) {
                juce::MessageManager::callAsync([self,stage]{if (self) self->report(stage);});
            });
            juce::MessageManager::callAsync([self,result,error,ok,validating,output=request.output] {
                if (!self) return;
                self->active_=false;
                self->validate_.setEnabled(true); self->export_.setEnabled(true); self->save_.setEnabled(true);
                if (!ok) { self->report(error); return; }
                if (!validating) self->lastOutput_=output;
                self->reveal_.setEnabled(self->lastOutput_.isDirectory());
                self->launch_.setEnabled(self->lastOutput_.getChildFile("client/DjehutiGamePlayer.exe").existsAsFile());
                const auto entries=Get(result,"resources");
                self->report(validating ? "Validation passed." : "Distribution published.");
                self->report("Content ID "+ReadString(result,"contentId"));
                if (const auto* rows=entries.getArray())
                    for (const auto& entry : *rows) self->report(ReadString(entry,"path"));
            });
        });
    }

    void launch()
    {
        const auto exe=lastOutput_.getChildFile("client/DjehutiGamePlayer.exe");
        if (!exe.existsAsFile() || !exe.startAsProcess({})) report("Could not start the exported game.");
    }

    creation::assets::ProjectSession project_;
    project::GameDocumentInfo game_;
    std::vector<Profile> profiles_;
    std::map<String,juce::Value> values_;
    juce::Value include_, exclude_;
    juce::ComboBox select_;
    juce::PropertyPanel properties_;
    juce::TextEditor path_,log_;
    juce::TextButton new_,save_,browse_,validate_,export_,reveal_,launch_;
    std::unique_ptr<juce::FileChooser> chooser_;
    juce::File lastOutput_;
    bool active_{};
    std::jthread job_;
};
}

void ShowExportDialog(creation::assets::ProjectSession session,project::GameDocumentInfo game)
{
    juce::DialogWindow::LaunchOptions options;
    options.dialogTitle="Standalone Game Export";
    options.content.setOwned(new ExportDialog(std::move(session),std::move(game)));
    options.useNativeTitleBar=true;
    options.resizable=true;
    options.launchAsync();
}
}
