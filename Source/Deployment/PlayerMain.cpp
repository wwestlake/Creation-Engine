#include <JuceHeader.h>
#include <atomic>
#include <filesystem>
#include <memory>
#include "ClientLaunch.h"
#include "Runtime/ScriptCacheLocation.h"
#include "Audio/AudioPreviewPlayer.h"
#include "Diagnostics/Unattended.h"
#include "DeveloperApi/DeveloperApi.h"
#include "Gameplay/RemoteGameWindow.h"
#include "GameUi/GameUiSession.h"
#include "Hosting/LocalServerHost.h"
#include "Gameplay/MultiplayerClient.h"
#include "Render/ViewportComponent.h"
#include "Runtime/GameClientWindow.h"
#include "Runtime/GameDataRuntime.h"

extern "C" unsigned char __stdcall SystemFunction036(void* buffer,unsigned long length); // RtlGenRandom, the system's cryptographic generator

namespace ce::deployment
{
namespace
{
// A fresh gameplay secret: 32 bytes from the system's cryptographic generator, as 64 hex characters (the Engine asks for at least 24 bytes).
juce::String NewGameplaySecret()
{
    unsigned char bytes[32]{};
    if (SystemFunction036(bytes,static_cast<unsigned long>(sizeof(bytes)))==0) return {};
    return juce::String::toHexString(bytes,sizeof(bytes),0);
}

ViewportComponent* FindViewport(juce::Component& parent)
{
    if (auto* viewport=dynamic_cast<ViewportComponent*>(&parent)) return viewport;
    for (auto* child : parent.getChildren())
        if (auto* found=FindViewport(*child)) return found;
    return nullptr;
}

class PlayerWindow final : public juce::DocumentWindow,private juce::Timer {
public:
    PlayerWindow(ClientLaunch launch,const juce::ArgumentList& arguments)
        : DocumentWindow(launch.package->profile.title,juce::Colour(0xff161d26),allButtons),
          launch_(std::move(launch)), arguments_(arguments),
          uiResources_(launch_.package->resources,launch_.package->game)
    {
        setUsingNativeTitleBar(true);
        setResizable(true,true);
        if (const auto& icon=launch_.package->profile.icon; icon.isNotEmpty()) {
            juce::MemoryBlock bytes;
            if (uiResources_.resolve(icon,bytes)) setIcon(juce::ImageFileFormat::loadFrom(bytes.getData(),bytes.getSize()));
        }
        if (developmentRuntime && launch_.package->profile.diagnostics) {
            const auto file=Option(arguments_,"--client-output");
            const auto stop=Option(arguments_,"--stop-file");
            if (file.isNotEmpty()) output_=Writable(file);
            if (stop.isNotEmpty()) stopFile_=Writable(stop);
        }
        centreWithSize(1280,720);
        setVisible(true);
        startTimerHz(30);
    }

    void open()
    {
        juce::Logger::writeToLog("Starting "+launch_.package->profile.title+" "+launch_.package->profile.version);
        if (auto host=Option(arguments_,"--join"); host.isNotEmpty()) {
            auto request=Object();
            Put(request,"host",host); Put(request,"world",launch_.world);
            Put(request,"player",Option(arguments_,"--player"));
            Put(request,"port",Option(arguments_,"--gameplay-port").getIntValue());
            Put(request,"vr",arguments_.containsOption("--vr"));
            EnterRemote(request);
        } else if (arguments_.containsOption("--play") || launch_.package->profile.startup.isEmpty())
            EnterLocal(launch_.world,arguments_.containsOption("--vr"));
        else ShowMenu();
    }

    bool keyPressed(const juce::KeyPress& key) override
    {
        if (key!=juce::KeyPress::escapeKey || state_=="menu" || launch_.package->profile.startup.isEmpty())
            return DocumentWindow::keyPressed(key);
        juce::Component::SafePointer<PlayerWindow> owner(this);
        juce::MessageManager::callAsync([owner]{if (owner) owner->ShowMenu();});
        return true;
    }

    ~PlayerWindow() override
    {
        // The running session holds a pointer to the application store; end it before the store closes.
        clearContentComponent();
    }

    void closeButtonPressed() override
    {
        if (auto* local=dynamic_cast<runtime::GameClientContent*>(getContentComponent()); local && !local->CommitAndStop()) {
            Status(local->LastError());
            return;
        }
        if (menu_) menu_->notifyApplication("on_app_shutdown");
        juce::Logger::writeToLog("Game shutdown.");
        juce::JUCEApplication::getInstance()->quit();
    }

private:
    using String=juce::String;
    static constexpr auto localSession="local";
    juce::File Writable(const String& path) const
    {
        const auto file=launch_.data.getChildFile(path);
        return file.isAChildOf(launch_.package->directory) ? juce::File{} : file;
    }

    void Status(const String& status)
    {
        juce::Logger::writeToLog(status);
        error_=status;
        if (menu_) {
            menu_->runtime().putValue("app.error",status);
            menu_->notifyApplication("on_app_error");
        } else {
            setName(launch_.package->profile.title+" — "+status);
        }
    }

    gameui::Session::ApplicationBridge Bridge()
    {
        return [this](const String& name,const juce::var& argument) {
            auto response=Object();
            if (name=="inspect") {
                Put(response,"ok",true); Put(response,"state",state_); Put(response,"error",error_);
                Put(response,"application",launch_.package->profile.applicationId);
                Put(response,"title",launch_.package->profile.title); Put(response,"version",launch_.package->profile.version);
                Put(response,"vr",launch_.package->profile.vr());
                return response;
            }
            if (name=="audio.stop") { audio_.Stop(); Put(response,"ok",true); return response; }
            if (name=="server.launch" || name=="server.status" || name=="server.stop" || name=="server.accounts") return HostServer(name,argument);
            if (name=="server.host" || name=="server.unhost") return HostCoordinator(name,argument);
            if (name.startsWith("data.")) return ApplicationData(name,argument);
            if (gameplay::MultiplayerClient::Handles(name)) {
                if (!multiplayer_) {
                    multiplayer_=std::make_unique<gameplay::MultiplayerClient>(launch_.data.getChildFile("servers.json"));
                    // A world the player asked for is ready: join it. Deferred, because the call that led here may belong
                    // to the window being replaced.
                    multiplayer_->onEnter=[owner=juce::Component::SafePointer<PlayerWindow>(this)](const gameplay::MultiplayerClient::Entry& entry) {
                        auto request=Object();
                        Put(request,"host",entry.host); Put(request,"port",entry.port); Put(request,"world",entry.world);
                        Put(request,"player",entry.player); Put(request,"credential",entry.ticket);
                        if (owner) Put(request,"vr",owner->launch_.package->profile.vr());
                        juce::MessageManager::callAsync([owner,request] { if (owner) owner->EnterRemote(request); });
                    };
                }
                return multiplayer_->Call(name,argument);
            }
            if (name=="audio.play") { Put(response,"ok",PlayAudio(ReadString(argument,"resource"))); return response; }
            const bool supported=name=="start-local" || name=="connect" || name=="menu" || name=="quit";
            Put(response,"ok",supported);
            if (!supported) return response;
            juce::Component::SafePointer<PlayerWindow> owner(this);
            juce::MessageManager::callAsync([owner,name,argument] {
                if (!owner) return;
                if (name=="start-local") owner->EnterLocal(ReadString(argument,"world",owner->launch_.world),
                                                            static_cast<bool>(Get(argument,"vr")),Get(argument,"parameters"));
                else if (name=="connect") owner->EnterRemote(argument);
                else if (name=="menu") owner->ShowMenu();
                else owner->closeButtonPressed();
            });
            return response;
        };
    }

    juce::File HostCredentialsFile(const String& world) const
    {
        return launch_.data.getChildFile("hosted-servers").getChildFile(world).getChildFile("credentials.json");
    }

    juce::var HostAccounts(const String& world,const juce::var& argument)
    {
        auto response=Object();
        const auto fail=[&](const String& message) { Put(response,"ok",false); Put(response,"error",message); return response; };
        const auto file=HostCredentialsFile(world);
        auto stored=Object();
        if (file.existsAsFile()) {
            const auto parsed=juce::JSON::parse(file.loadFileAsString());
            if (!parsed.getDynamicObject()) return fail("The hosted world's credentials file is damaged.");
            stored=parsed;
        }
        bool changed=false;
        const auto wantedVar=Get(argument,"accounts");
        if (const auto* wanted=wantedVar.getArray()) {
            if (wanted->size()<1 || wanted->size()>16) return fail("Provide between 1 and 16 accounts.");
            for (const auto& entry : *wanted) {
                const auto id=ReadString(entry,"id");
                if (id.isEmpty() || id.length()>32 || !id.containsOnly("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_."))
                    return fail("An account name uses letters, digits, '-', '_' and '.', up to 32 characters.");
                auto account=Get(stored,id.toRawUTF8());
                if (!account.getDynamicObject()) { account=Object(); Put(account,"secret",NewGameplaySecret()); changed=true; }
                if (ReadString(account,"secret").getNumBytesAsUTF8()<24) return fail("The system could not generate a secret.");
                const auto move=Get(entry,"move").isVoid() ? true : static_cast<bool>(Get(entry,"move"));
                const auto request=Get(entry,"request").isVoid() ? true : static_cast<bool>(Get(entry,"request"));
                if (static_cast<bool>(Get(account,"move"))!=move || static_cast<bool>(Get(account,"request"))!=request || Get(account,"move").isVoid()) changed=true;
                Put(account,"move",move); Put(account,"request",request);
                Put(stored,id.toRawUTF8(),account);
            }
        }
        if (changed) {
            if (!file.getParentDirectory().createDirectory()) return fail("The hosted world's folder could not be created.");
            if (!file.replaceWithText(juce::JSON::toString(stored,false))) return fail("The credentials could not be saved.");
        }
        // The accounts just asked for come first, in the order asked, so a form can read them by position; then any others.
        juce::StringArray order;
        if (const auto* wanted=wantedVar.getArray())
            for (const auto& entry : *wanted) order.addIfNotAlreadyThere(ReadString(entry,"id"));
        if (const auto* object=stored.getDynamicObject())
            for (const auto& property : object->getProperties()) order.addIfNotAlreadyThere(property.name.toString());
        juce::Array<juce::var> list;
        for (const auto& id : order) {
            const auto account=Get(stored,id.toRawUTF8());
            if (!account.getDynamicObject()) continue;
            auto item=Object();
            Put(item,"id",id);
            Put(item,"secret",ReadString(account,"secret"));
            Put(item,"move",static_cast<bool>(Get(account,"move")));
            Put(item,"request",static_cast<bool>(Get(account,"request")));
            list.add(item);
        }
        Put(response,"ok",true);
        Put(response,"accounts",list);
        return response;
    }

    // Hosting a local dedicated server (Hosting/LocalServerHost.h): the game's own UI calls app.server.launch, app.server.status
    // and app.server.stop, then app.connect to 127.0.0.1 on the reported port. The server is a separate, detached process that
    // keeps running when this client exits; a later client adopts it through the same run directory.
    //   server.launch {world, port, maxPlayers, provider, bind, trustedNetwork, credentials, arguments:[...]}
    //   server.status {world}  -> {ok, state, port, pid, tick, error}
    //   server.stop   {world, force}
    //   server.accounts {world, accounts?:[{id, move?, request?}]} -> {ok, accounts:[{id, secret, move, request}]}
    //     The hosted world's operator identities (the dedicated server's --credentials file, hosted-servers/<world>/credentials.json
    //     under the data directory). Listed accounts are created with a fresh secret when new and keep their secret when they exist;
    //     without "accounts" it only reads. server.launch uses this file when it exists and no other credentials file is named.
    //     Secrets are returned to this local client so the host can connect and hand a guest theirs; production accounts are separate.
    // The server distribution comes from --server-package or, for a combined export, the "server" distribution beside this
    // one. Run directories live under the game's writable data directory, never in the installation.
    juce::var HostServer(const String& name,const juce::var& argument)
    {
        auto response=Object();
        const auto world=ReadString(argument,"world",launch_.world);
        String error;
        const auto respond=[&](bool ok,const hosting::LocalServerStatus& status) {
            Put(response,"ok",ok);
            if (auto* fields=status.ToVar().getDynamicObject())
                for (const auto& property : fields->getProperties()) response.getDynamicObject()->setProperty(property.name,property.value);
            if (!ok && error.isNotEmpty()) Put(response,"error",error);
            return response;
        };
        if (world.isEmpty() || !world.containsOnly("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.") || world.length()>64) {
            error="Choose a world to host.";
            return respond(false,{});
        }
        hosting::LocalServerHost host(launch_.data.getChildFile("hosted-servers").getChildFile(world));
        if (name=="server.accounts") return HostAccounts(world,argument);
        if (name=="server.status") return respond(true,host.Status());
        if (name=="server.stop") {
            const bool ok=static_cast<bool>(Get(argument,"force")) ? host.Terminate(error) : host.Stop(15000,error);
            return respond(ok,host.Status());
        }
        hosting::LocalServerConfig config;
        auto distribution=Option(arguments_,"--server-package");
        config.package=distribution.isNotEmpty() ? juce::File::getCurrentWorkingDirectory().getChildFile(distribution)
                                                 : launch_.package->directory.getSiblingFile("server");
        String packageError;
        const auto serverPackage=Package::Open(config.package,packageError);
        if (!serverPackage || serverPackage->role!="server" || serverPackage->profile.applicationId!=launch_.package->profile.applicationId) {
            error="This game has no server distribution to host with."+(packageError.isEmpty() ? String() : " "+packageError);
            return respond(false,{});
        }
        config.executable=config.package.getChildFile(hosting::ServerExecutableName());
        config.world=world;
        config.port=static_cast<int>(Get(argument,"port"));
        config.maxPlayers=static_cast<int>(Get(argument,"maxPlayers"));
        config.provider=ReadString(argument,"provider");
        config.bind=ReadString(argument,"bind","127.0.0.1");
        config.trustedNetwork=static_cast<bool>(Get(argument,"trustedNetwork"));
        config.dataDirectory=launch_.data.getChildFile("hosted-worlds");
        if (const auto credentials=ReadString(argument,"credentials"); credentials.isNotEmpty())
            config.credentials=launch_.data.getChildFile(credentials);
        else if (const auto provisioned=HostCredentialsFile(world); provisioned.existsAsFile())
            config.credentials=provisioned;
        const auto extra=Get(argument,"arguments");
        if (const auto* values=extra.getArray())
            for (const auto& value : *values) config.extraArguments.add(value.toString());
        config.sessionParameters=Get(argument,"parameters");
        // The hosted server runs this client's content layers: the player's mods folder, in this client's load order.
        StringArray layerIds;
        for (const auto& identity : launch_.package->layers) layerIds.add(identity.upToFirstOccurrenceOf("@",false,false));
        config.extraArguments.addArray({"--layer-dir",launch_.data.getChildFile("layers").getFullPathName(),
                                        "--layers",layerIds.isEmpty() ? String("none") : layerIds.joinIntoString(",")});
        if (!host.Launch(config,error)) return respond(false,host.Status());
        hosting::LocalServerStatus status;
        const auto wait=static_cast<int>(Get(argument,"waitMs"));
        if (wait>0 && !host.WaitUntilRunning(juce::jmin(wait,60000),status,error)) return respond(false,status);
        return respond(true,host.Status());
    }

    // Hosting a server with a lobby and any number of worlds (Gameplay/ServerCoordinator.h) on this computer:
    //   server.host   {name, player, password, port, lobbyScene} -> {ok, secret}   the player becomes the server's owner
    //   server.unhost {}
    // The server directory is hosted-servers/coordinator under the game's data; its worlds persist there between runs.
    juce::var HostCoordinator(const String& name,const juce::var& argument)
    {
        auto response=Object();
        const auto fail=[&](const String& message) { Put(response,"ok",false); Put(response,"error",message); return response; };
        const auto directory=launch_.data.getChildFile("hosted-servers").getChildFile("coordinator");
        hosting::LocalServerHost host(directory.getChildFile("host"));
        String error;
        if (name=="server.unhost") {
            Put(response,"ok",host.Status().live() && host.RequestStop(error));
            return response;
        }
        const auto player=ReadString(argument,"player"), password=ReadString(argument,"password"), title=ReadString(argument,"name");
        const auto port=ReadString(argument,"port").getIntValue();
        if (!Token(player,64) || password.isEmpty() || password.length()>128 || title.isEmpty() || title.length()>64 || port<1 || port>65000)
            return fail("Give a server name, a player name, a password and a port.");
        if (!directory.createDirectory()) return fail("The server's folder could not be created.");
        // The host's own account, with every permission. Its secret stays on this computer.
        const auto credentials=directory.getChildFile("credentials.json");
        auto accounts=juce::JSON::parse(credentials.loadFileAsString());
        if (!accounts.getDynamicObject()) accounts=Object();
        auto account=Get(accounts,player.toRawUTF8());
        if (!account.getDynamicObject()) {
            account=Object();
            Put(account,"secret",NewGameplaySecret()); Put(account,"move",true); Put(account,"request",true);
            Put(account,"roles",juce::Array<juce::var>{juce::var("owner")});
            Put(accounts,player.toRawUTF8(),account);
            if (!credentials.replaceWithText(juce::JSON::toString(accounts,false))) return fail("The account could not be saved.");
        }
        Put(response,"secret",ReadString(account,"secret"));
        if (host.Status().live()) { Put(response,"ok",true); return response; }
        auto access=Object();
        Put(access,"name",title); Put(access,"join","password"); Put(access,"password",password);
        Put(access,"banned",juce::Array<juce::var>{}); Put(access,"announce",true);
        const auto accessFile=directory.getChildFile("access.json");
        if (const auto saved=juce::JSON::parse(accessFile.loadFileAsString()); saved.getDynamicObject())
            Put(access,"banned",Get(saved,"banned"));
        if (!accessFile.replaceWithText(juce::JSON::toString(access,false))) return fail("The server settings could not be saved.");

        hosting::LocalServerConfig config;
        const auto distribution=Option(arguments_,"--server-package");
        config.package=distribution.isNotEmpty() ? juce::File::getCurrentWorkingDirectory().getChildFile(distribution)
                                                 : launch_.package->directory.getSiblingFile("server");
        if (!config.package.isDirectory()) return fail("This game has no server distribution to host with.");
        config.executable=config.package.getChildFile(hosting::ServerExecutableName());
        config.world="coordinator";
        config.coordinator=directory;
        config.port=port;
        config.bind="0.0.0.0"; // friends on the local network
        config.trustedNetwork=true;
        config.extraArguments.addArray({"--lobby-scene",ReadString(argument,"lobbyScene")});
        if (!host.Launch(config,error)) return fail(error);
        Put(response,"ok",true);
        return response;
    }

    // Saved servers, LAN search and the server lobby; it outlives worlds, so leaving one returns to the same lobby.
    std::unique_ptr<gameplay::MultiplayerClient> multiplayer_;

    // The game's data for this installation (GameData/GameDataHost.h), opened once on first use, before any world: authored
    // databases from the package, and the application-scope databases (player profiles, cross-save rosters, settings) under
    // <data directory>/gamedata/application. Every world of this run attaches its runtime databases to the same host, so
    // gameplay FRust (engine_data_*) and the menu UI (app.data.*) see the same records.
    std::shared_ptr<gamedata::GameDataHost> GameData()
    {
        if (gameData_ || gameDataFailed_) return gameData_;
        juce::String error;
        auto opened=runtime::OpenGameData(std::make_shared<runtime::ResourcesGameDataVfs>(launch_.package->resources),
            launch_.package->profile.applicationId,launch_.package->game,launch_.data.getChildFile("gamedata").getFullPathName(),
            launch_.package->profile.provider,false,error);
        if (opened) gameData_=opened.host;
        else juce::Logger::writeToLog(error);
        gameDataFailed_=gameData_==nullptr;
        return gameData_;
    }

    // The menu UI's access to application-scope (or any open) game databases; records are {id, version, fields}.
    //   data.get   {database, collection, id}                    -> {ok, exists, record}
    //   data.put   {database, collection, id, fields, version?}  -> {ok, version}   (version given: must match)
    //   data.erase {database, collection, id, version?}          -> {ok}
    //   data.list  {database, collection, limit?, cursor?}       -> {ok, records:[...], cursor}
    juce::var ApplicationData(const String& name,const juce::var& argument)
    {
        auto response=Object();
        const auto fail=[&](const std::string& message) { Put(response,"ok",false); Put(response,"error",String(message)); return response; };
        const auto host=GameData();
        if (!host) return fail("Game data is not available.");
        const auto store=host->Store(ReadString(argument,"database").toStdString());
        if (!store) return fail("No open database \""+ReadString(argument,"database").toStdString()+"\".");
        const auto collection=ReadString(argument,"collection").toStdString(), id=ReadString(argument,"id").toStdString();
        const auto versionArgument=Get(argument,"version");
        const auto expected=versionArgument.isVoid()||versionArgument.isUndefined() ? std::uint64_t{0}
                                                                                     : static_cast<std::uint64_t>(static_cast<juce::int64>(versionArgument));
        if (name=="data.get") {
            juce::var record;
            const auto got=store->Get(collection,id,record);
            if (!got && got.code!="not_found") return fail(got.message);
            Put(response,"ok",true); Put(response,"exists",static_cast<bool>(got));
            if (got) Put(response,"record",record);
            return response;
        }
        if (name=="data.put") {
            const auto written=store->Put(collection,id,Get(argument,"fields"),gamedata::WriteMode::upsert,{},expected);
            if (!written) return fail(written.message);
            juce::var record;
            store->Get(collection,id,record);
            Put(response,"ok",true); Put(response,"version",record.getProperty("version",0));
            return response;
        }
        if (name=="data.erase") {
            const auto erased=store->Erase(collection,id,expected);
            if (!erased && erased.code!="not_found") return fail(erased.message);
            Put(response,"ok",true);
            return response;
        }
        if (name=="data.list") {
            gamedata::QuerySpec spec;
            spec.collection=collection;
            spec.primaryOnly=true;
            spec.allowScan=true;
            const auto limit=Get(argument,"limit");
            spec.limit=limit.isVoid() ? 100 : juce::jlimit(1,1000,static_cast<int>(limit));
            spec.cursor=ReadString(argument,"cursor").toStdString();
            gamedata::QueryResult result;
            if (const auto queried=store->Query(spec,result); !queried) return fail(queried.message);
            Put(response,"ok",true); Put(response,"records",result.records); Put(response,"cursor",String(result.cursor));
            return response;
        }
        return fail("Unknown application data call.");
    }

    bool PlayAudio(const String& resource)
    {
        juce::MemoryBlock bytes;
        if (!uiResources_.resolve(resource,bytes) || bytes.getSize()>64*1024*1024) return false;
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(
            std::make_unique<juce::MemoryInputStream>(bytes,true)));
        if (!reader || reader->lengthInSamples<1 || reader->lengthInSamples>20'000'000 ||
            reader->numChannels<1 || reader->numChannels>2) return false;
        const auto count=static_cast<int>(reader->lengthInSamples);
        auto audio=std::make_shared<juce::AudioBuffer<float>>(static_cast<int>(reader->numChannels),count);
        if (!reader->read(audio.get(),0,count,0,true,true)) return false;
        audio_.Play(std::move(audio),reader->sampleRate);
        return true;
    }

    bool Leave()
    {
        if (auto* local=dynamic_cast<runtime::GameClientContent*>(getContentComponent()); local && !local->CommitAndStop()) {
            Status(local->LastError());
            return false;
        }
        api_.reset();
        if (menu_) menu_->notifyApplication("on_app_leave");
        menu_=nullptr;
        audio_.Stop();
        return true;
    }

    void ShowMenu()
    {
        if (launch_.package->profile.startup.isEmpty()) {
            if (state_!="startup") closeButtonPressed();
            return;
        }
        if (!Leave()) return;
        if (multiplayer_) multiplayer_->LeftWorld();
        class Menu final : public juce::Component {
        public:
            Menu() { addAndMakeVisible(ui.surface()); }
            void resized() override { ui.surface().setBounds(getLocalBounds()); }
            void paint(juce::Graphics& g) override { g.fillAll(juce::Colour(0xff111820)); }
            gameui::Session ui;
        };
        state_="menu";
        error_.clear();
        setName(launch_.package->profile.title);
        auto panel=std::make_unique<Menu>();
        menu_=&panel->ui;
        menu_->setApplicationBridge(Bridge());
        menu_->useStrings(uiResources_);
        gameui::Definition definition;
        String error;
        if (!uiResources_.loadAt(launch_.package->profile.startup,definition,error) ||
            !menu_->open(std::move(definition),[this](const auto& key,auto& bytes){return uiResources_.resolve(key,bytes);},false,error)) {
            menu_=nullptr;
            ShowError(error);
            return;
        }
        setContentOwned(panel.release(),false);
        menu_->notifyApplication("on_app_start");
        StartApi(menuCommands_,false);
    }

    void EnterLocal(const String& name,bool useVr,const juce::var& parameters={})
    {
        if (!Token(name,64)) { Status("Choose a valid world name."); return; }
        // Game-defined starting parameters (app.start-local {parameters:{...}}), handed to the session's FRust untouched.
        String parameterText="{}";
        if (!parameters.isVoid() && !parameters.isUndefined()) {
            if (parameters.getDynamicObject()==nullptr) { Status("Session parameters must be a JSON object."); return; }
            parameterText=juce::JSON::toString(parameters,true);
            if (parameterText.getNumBytesAsUTF8()>64*1024) { Status("Session parameters are larger than 64 KiB."); return; }
        }
        if (!Leave()) return;
        state_="loading";
        auto launch=launch_;
        launch.world=name;
        launch.sessionParameters=parameterText.toStdString();
        launch.gameData=GameData();
        const auto began=juce::Time::getMillisecondCounterHiRes();
        auto content=std::make_unique<runtime::GameClientContent>(1,juce::ValueTree{},launch.package->game,*launch.package->entry(),
            creation::assets::ProjectSession{},creation::suite::SuiteSettings{},false,useVr,launch);
        content->SetApplicationBridge(Bridge());
        auto* local=content.get();
        local->onLaunchFailed=[this](const String& error){ juce::MessageManager::callAsync([this,error]{ ShowError(error); }); };
        setContentOwned(content.release(),false);
        if (!local->Launch()) { ShowError(local->LastError()); return; }
        // The session starts once the GL context exists; the timer promotes "loading" to "local" when it is running.
        localBegan_=began;
        StartApi(local->Commands(),true);
    }

    developer::RuntimeOperations MenuOperations()
    {
        using namespace developer;
        return {
            []{return Phase::stopped;},[]{return std::uint64_t{};},
            [](Source){return false;},[]{},[]{return false;},[]{return false;},[]{},
            []{return ce::developer::Object();},
            [this]{return menu_ ? menu_->inspect() : gameui::object();},
            [this](const auto& command){return menu_ && menu_->inject(command);}
        };
    }

    void StartApi(developer::RuntimeCommands& commands,bool authored)
    {
        if (!developmentRuntime || !launch_.package->profile.diagnostics) return;
        try {
            auto config=developer::ReadSettings();
            if (config.enabled) {
                config.allowFixture=false;
                config.allowAuthored=authored;
                api_=std::make_unique<developer::DeveloperApi>(std::move(config),"client",JUCE_APPLICATION_VERSION_STRING,commands);
                api_->Start();
            }
        } catch (const developer::Failure& failure) {
            api_.reset();
            Status(String(failure.message));
        }
    }

    void EnterRemote(const juce::var& request)
    {
        const auto world=ReadString(request,"world",launch_.world);
        const auto host=ReadString(request,"host");
        const auto player=ReadString(request,"player");
        const auto port=static_cast<int>(Get(request,"port"));
        const auto credential=ReadString(request,"credential",
            juce::SystemStats::getEnvironmentVariable("DJEHUTI_GAMEPLAY_SECRET",{}));
        if (host.isEmpty() || host.length()>250 || !Token(world,64) || !Token(player,64) ||
            port<0 || port>65535 || credential.getNumBytesAsUTF8()<24) {
            Status("A server address, world, player and gameplay credential are required.");
            return;
        }
        if (!Leave()) return;
        gameplay::ClientSettings settings{host,port==0 ? launch_.package->profile.port.getIntValue() : port,world,player,credential,{}};
        state_="remote";
        auto content=gameplay::MakePackagedRemote(std::move(settings),launch_,output_,
            static_cast<bool>(Get(request,"vr")),Bridge());
        setContentOwned(content.release(),false);
    }

    void ShowError(const String& error)
    {
        state_="error";
        Status(error.isEmpty() ? String("The game could not start.") : error);
        auto panel=std::make_unique<juce::Label>();
        panel->setJustificationType(juce::Justification::centred);
        panel->setText(error_,juce::dontSendNotification);
        if (!launch_.package->profile.startup.isEmpty()) {
            panel->setTooltip("Press Escape to return to the menu.");
            auto keys=std::make_unique<ErrorKeys>(this);
            keys->setText(error_+"\n\nPress Escape to return to the menu.",juce::dontSendNotification);
            keys->setJustificationType(juce::Justification::centred);
            setContentOwned(keys.release(),false);
            getContentComponent()->grabKeyboardFocus();
        } else setContentOwned(panel.release(),false);
    }

    struct ErrorKeys final : juce::Label {
        explicit ErrorKeys(PlayerWindow* window) : owner(window) { setWantsKeyboardFocus(true); }
        bool keyPressed(const juce::KeyPress& key) override {
            if (key!=juce::KeyPress::escapeKey || !owner) return false;
            const auto target=owner;
            juce::MessageManager::callAsync([target]{if (target) target->ShowMenu();});
            return true;
        }
        juce::Component::SafePointer<PlayerWindow> owner;
    };

    void timerCallback() override
    {
        if (menu_) menu_->update();
        if (api_) api_->PumpOwner();
        if (stopFile_!=juce::File{} && stopFile_.existsAsFile()) {
            stopFile_=juce::File{};
            closeButtonPressed();
            return;
        }
        // Development runtime only: a file named capture.request beside the client output asks for a viewport capture. Its text is
        // the name; the frame the user sees is written next to it as <name>.png.
        if (output_!=juce::File{} && !capturing_->load()) {
            const auto request=output_.getSiblingFile("capture.request");
            if (request.existsAsFile()) {
                const auto name=request.loadFileAsString().trim();
                request.deleteFile();
                auto* content=getContentComponent();
                auto* viewport=content ? FindViewport(*content) : nullptr;
                if (viewport && Token(name,64)) {
                    capturing_->store(true);
                    viewport->CaptureFrame([file=output_.getSiblingFile(name+".png"),done=capturing_](juce::Image image) {
                        file.deleteFile();
                        juce::FileOutputStream stream(file);
                        if (stream.openedOk()) juce::PNGImageFormat().writeImageToStream(image,stream);
                        done->store(false);
                    });
                }
            }
        }
        if (localBegan_>=0 && state_=="loading")
            if (auto* local=dynamic_cast<runtime::GameClientContent*>(getContentComponent()); local && local->IsRunning()) {
                state_=localSession;
                loadMs_=juce::Time::getMillisecondCounterHiRes()-localBegan_;
                localBegan_=-1;
                juce::Logger::writeToLog("World ready in "+String(loadMs_,1)+" ms.");
            }
        if (output_==juce::File{} || ++frames_%6!=0 || state_=="remote") return;
        auto diagnostic=Object();
        Put(diagnostic,"state",state_); Put(diagnostic,"error",error_); Put(diagnostic,"loadMs",loadMs_);
        if (auto* local=dynamic_cast<runtime::GameClientContent*>(getContentComponent())) Put(diagnostic,"local",local->Inspect());
        if (menu_) Put(diagnostic,"gameUi",menu_->inspect());
        output_.replaceWithText(juce::JSON::toString(diagnostic,true));
    }

    ClientLaunch launch_;
    std::shared_ptr<gamedata::GameDataHost> gameData_;
    bool gameDataFailed_{};
    juce::ArgumentList arguments_;
    gameui::ProjectUi uiResources_;
    gameui::Session* menu_{};
    audio::AudioPreviewPlayer audio_;
    juce::File output_,stopFile_;
    developer::RuntimeCommands menuCommands_{MenuOperations()};
    std::unique_ptr<developer::DeveloperApi> api_;
    juce::String state_{"startup"},error_;
    std::uint64_t frames_{};
    double loadMs_{};
    double localBegan_{-1};
    std::shared_ptr<std::atomic<bool>> capturing_=std::make_shared<std::atomic<bool>>(false);
};

class Player final : public juce::JUCEApplication {
public:
    const juce::String getApplicationName() override { return title_.isEmpty() ? "Djehuti Game Player" : title_; }
    const juce::String getApplicationVersion() override { return version_; }
    bool moreThanOneInstanceAllowed() override { return true; }
    void initialise(const juce::String& command) override
    {
        const juce::ArgumentList args(getApplicationName(),command);
        if (args.containsOption("--unattended")) diagnostics::SetUnattended(true);
        juce::String error;
        const auto file=juce::File::getSpecialLocation(juce::File::currentExecutableFile);
        auto package=Package::Open(file.getParentDirectory(),error);
        if (!package || package->role!="client") { Fail(error.isEmpty() ? "Expected a client distribution." : error,args); return; }
        title_=package->profile.title;
        version_=package->profile.version;
        if (args.containsOption("--validate-package")) { Result(args,0,{}); quit(); return; }
        const auto data=ResolveDataDirectory(*package,Option(args,"--data-dir"),error);
        if (data==juce::File{}) { Fail(error,args); return; }
        // Content layers: shipped patches/DLC beside the game, the player's mods in the data directory; --layers a,b|none
        // tries a combination for one run. A refused stack does not start.
        package=WithLayers(std::move(package),data,Option(args,"--layers"),error);
        if (!package) { Fail(error,args); return; }
        if (package->profile.logging!="quiet") {
            const auto logs=data.getChildFile("logs");
            if (logs.createDirectory()) {
                log_=std::make_unique<juce::FileLogger>(logs.getChildFile("game.log"),title_,1024*1024);
                juce::Logger::setCurrentLogger(log_.get());
            }
        }
        ce::runtime::UseScriptCache(data.getChildFile("script-cache")); // compiled scripts are kept between runs
        // The child process a loading screen starts, so a first run's compile does not freeze the game's window.
        if (const int option=args.indexOfOption("--prepare-game-scripts"); option>=0) {
            const bool ok=option+1<args.size() && runtime::PreparePackageScripts(*package,error);
            if (!ok && option+1<args.size()) juce::File(args[option+1].text).replaceWithText(error);
            setApplicationReturnValue(ok ? 0 : 2);
            quit();
            return;
        }
        auto world=Option(args,"--world");
        if (world.isEmpty()) world=package->profile.world;
        const bool simulated=developmentRuntime && package->profile.diagnostics && args.containsOption("--vr-sim") && vr::SimulationEnabled();
        window_=std::make_unique<PlayerWindow>(ClientLaunch{std::move(package),data,world,simulated},args);
        window_->open();
    }
    void shutdown() override
    {
        window_.reset();
        juce::Logger::setCurrentLogger(nullptr);
        log_.reset();
    }
    void systemRequestedQuit() override { if (window_) window_->closeButtonPressed(); else quit(); }

private:
    static void Result(const juce::ArgumentList& args,int code,const juce::String& error)
    {
        const auto path=Option(args,"--result");
        if (path.isEmpty()) return;
        auto output=Object(); Put(output,"code",code); Put(output,"error",error);
        juce::File::getCurrentWorkingDirectory().getChildFile(path).replaceWithText(juce::JSON::toString(output,true));
    }
    void Fail(const juce::String& error,const juce::ArgumentList& args)
    {
        Result(args,2,error);
        setApplicationReturnValue(2);
        if (diagnostics::IsUnattended()) {
            diagnostics::ReportFatal("Could not start game",error,
                juce::File::getSpecialLocation(juce::File::currentExecutableFile).getSiblingFile("game-unattended.log"));
            quit();
        } else if (!args.containsOption("--validate-package")) {
            juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon,"Could not start game",error,"Close",nullptr,
                juce::ModalCallbackFunction::create([this](int){quit();}));
        } else quit();
    }

    juce::String title_,version_{"1"};
    std::unique_ptr<juce::FileLogger> log_;
    std::unique_ptr<PlayerWindow> window_;
};
}
}
START_JUCE_APPLICATION(ce::deployment::Player)
