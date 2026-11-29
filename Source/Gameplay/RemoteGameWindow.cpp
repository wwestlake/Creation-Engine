#include "RemoteGameWindow.h"

#include "Input/InputActionSystem.h"
#include "GameUi/GameUiSession.h"
#include "VR/GameplayVr.h"
#include "DeveloperApi/DeveloperApi.h"
#include "Interaction/EditorInteraction.h"
#include "Render/ViewportComponent.h"
#include "Scene/EngineSceneSerializer.h"
#include <creation/assets/ProjectWorkspaceService.h>
#include <creation/suite/SuiteSettings.h>
#include <creation/ui/CreationSuiteLogos.h>
#include <algorithm>

namespace ce::gameplay
{
namespace
{
juce::String Option(const juce::ArgumentList& arguments, const char* name)
{
    const auto index = arguments.indexOfOption(name);
    return index >= 0 && index + 1 < arguments.size() ? arguments[index + 1].text : juce::String{};
}

class Content final : public juce::Component, private juce::Timer {
public:
    Content(ClientSettings client, creation::assets::ProjectSession project, creation::suite::SuiteSettings suite,
            const project::GameDocumentInfo& game, juce::File diagnosticFile, bool demo,bool requestVr,bool simulated)
        : client_(std::move(client)), project_(std::move(project)), suite_(std::move(suite)), diagnosticFile_(std::move(diagnosticFile)), uiProject_(project_,game), demo_(demo)
    {
        if (project_.isValid()) input_.LoadForGame(project_, game, error_, "gameplay");
        addAndMakeVisible(viewport_);
        addAndMakeVisible(status_);
        gameUi_.attach(viewport_,world_);
        addAndMakeVisible(gameUi_.surface());
        gameUi_.runtime().setRequest([this](const auto& action,const auto& target){return client_.Request(action,target);});
        try {
            auto config=developer::ReadSettings();
            if (config.enabled) {
                config.allowAuthored=false;
                config.allowFixture=false;
                developerApi_=std::make_unique<developer::DeveloperApi>(std::move(config),"client",
                    JUCE_APPLICATION_VERSION_STRING,developerCommands_);
                developerApi_->Start();
            }
        } catch (const developer::Failure& failure) {
            error_=juce::String(failure.message);
            developerApi_.reset();
        }
        status_.setColour(juce::Label::textColourId, juce::Colours::white);
        status_.setColour(juce::Label::backgroundColourId, juce::Colour(0xc010141a));
        viewport_.SetPlaying(true);
        auto settings=game.vr;
        if ((simulated || !project_.isValid()) && requestVr) settings.presentation=engine::vr::Presentation::both;
        gameplayVr_.start(settings,requestVr || settings.presentation==engine::vr::Presentation::immersive,simulated);
        viewport_.EnterPossessedMode();
        if (!client_.Connect(error_)) status_.setText(error_, juce::dontSendNotification);
        startTimerHz(30);
    }

    void resized() override
    {
        viewport_.setBounds(getLocalBounds());
        status_.setBounds(getLocalBounds().withHeight(30).reduced(8, 0));
        gameUi_.surface().setBounds(getLocalBounds());
    }

private:
    developer::RuntimeOperations developerOperations()
    {
        using developer::Phase;
        return {[this]{return client_.ConnectionState()==GameplayClient::State::active ? Phase::running : Phase::stopped;},
            [this]{return static_cast<std::uint64_t>(client_.Tick());},
            [](developer::Source){return false;},[]{},[]{return false;},[]{return false;},[]{},
            [this]{return client_.Inspect();},[this]{return gameUi_.inspect();},
            [this](const auto& command){return gameUi_.inject(command);},
            [this]{return gameplayVr_.inspect();},
            [this](const auto& command){return gameplayVr_.inject(command);}};
    }
    void timerCallback() override
    {
        client_.Pump();
        if (developerApi_) developerApi_->PumpOwner();
        if (diagnosticFile_ != juce::File{} && (++diagnosticFrame_ % 6 == 0)) {
            auto snapshot = client_.Inspect();
            Put(snapshot, "generatedMeshes", viewport_.GeneratedMeshCount());
            Put(snapshot, "gameUi", gameUi_.inspect());
            Put(snapshot, "vr", gameplayVr_.inspect());
            diagnosticFile_.replaceWithText(Encode(snapshot));
        }
        using State = GameplayClient::State;
        if (client_.ConnectionState() != State::active) {
            if (uiReady_) { gameUi_.clear(); uiReady_=false; }
            const auto reason = client_.Reason();
            status_.setText(error_.isNotEmpty() ? error_ : reason.isNotEmpty() ? reason : "Connecting to the world...",
                            juce::dontSendNotification);
            return;
        }

        if (!uiReady_) {
            gameui::Definition ui;
            if (demo_) ui=gameui::demonstration(gameplayVr_.isSimulated());
            juce::String uiError;
            if (demo_ || uiProject_.load(ui,uiError))
                gameUi_.open(std::move(ui),[this](const auto& ref,auto& data){return uiProject_.resolve(ref,data);},demo_,uiError);
            if (uiError.isNotEmpty()) juce::Logger::writeToLog(uiError);
            uiReady_=true;
        }

        if (client_.Baseline() != installed_) {
            const auto& document = client_.Document();
            if (!scene::EngineSceneSerializer::restoreScene(world_, document)) {
                error_ = "Could not prepare the synchronized scene.";
                client_.Disconnect();
                return;
            }
            if (project_.isValid()) viewport_.ResolveProjectAssets(project_, suite_);
            interactions_.select(entt::null);
            installed_ = client_.Baseline();
        }

        const auto poses = client_.InterpolatedPoses();
        {
            std::lock_guard lock(world_.RegistryMutex());
            const auto view = world_.Registry().view<const scene::InstanceId, engine::Transform>();
            for (const auto entity : view) {
                const auto& id = view.get<const scene::InstanceId>(entity).value;
                const auto pose = poses.find(id);
                if (pose == poses.end()) continue;
                auto& transform = view.get<engine::Transform>(entity);
                transform.position = pose->second.position;
                transform.eulerRotationRadians = pose->second.rotation;
            }
        }
        const auto own = poses.find(client_.Entity());
        if (own != poses.end()) {
            const auto feet = scene::ToJuceVector3D(own->second.position);
            const auto forward = viewport_.CameraForward();
            const auto target = feet + juce::Vector3D<float>(0.0f, 1.3f, 0.0f);
            viewport_.SetPossessedFeetPosition(feet);
            viewport_.SetDirectedCameraPose(target - forward * 5.0f + juce::Vector3D<float>(0.0f, 1.0f, 0.0f), target);
        }
        gameUi_.runtime().setPublished(client_.PublishedApplication());
        std::optional<Input> immersive;
        if (own!=poses.end())
            immersive=gameplayVr_.update(own->second.position,own->second.rotation.y,{
                [this](const auto& tracking){client_.SubmitTracking(tracking);},
                [this](auto command,int hand,const auto& pose){return client_.RequestVr(command,hand,pose);},
                [this]{return client_.VrResult();}
            });
        gameUi_.update();
        const bool focused = !gameUi_.surface().blocksGameplay()
            && juce::TopLevelWindow::getActiveTopLevelWindow() == getTopLevelComponent();
        input_.PollOncePerFrame(focused);
        const auto level = [&](const char* action, int key) {
            return input_.Bindings().actions.isEmpty()
                ? (focused && juce::Process::isForegroundProcess() && juce::KeyPress::isKeyCurrentlyDown(key) ? 1000 : 0)
                : input_.GetActionValuePerMille(action);
        };
        const int x = level("MoveRight", 'D') - level("MoveLeft", 'A');
        const int z = level("MoveBackward", 'S') - level("MoveForward", 'W');
        client_.Submit(immersive.value_or(Input{x, z, input_.IsActionActive("Jump")}));
        if (!immersive && input_.WasActionPressed("Interact")) {
            juce::String target;
            {
                std::lock_guard lock(world_.RegistryMutex());
                const auto selected = interactions_.selected();
                const auto& registry = world_.Registry();
                if (registry.valid(selected))
                    if (const auto* id = registry.try_get<scene::InstanceId>(selected)) target = id->value;
            }
            if (target.isNotEmpty()) client_.Request("interact", target);
        }
        status_.setText(client_.Scene() + "   |   Tick " + juce::String(static_cast<juce::int64>(client_.Tick())),
                        juce::dontSendNotification);
        viewport_.PublishFrameSnapshot();
        viewport_.repaint();
    }

    GameplayClient client_;
    creation::assets::ProjectSession project_;
    creation::suite::SuiteSettings suite_;
    juce::String error_;
    juce::File diagnosticFile_;
    unsigned diagnosticFrame_ = 0;
    engine::World world_;
    interaction::EditorInteraction interactions_{world_};
    input::InputActionSystem input_;
    ViewportComponent viewport_{world_, interactions_, viewport_};
    juce::Label status_;
    gameui::ProjectUi uiProject_;
    gameui::Session gameUi_;
    vr::GameplayVr gameplayVr_{viewport_,gameUi_};
    bool demo_ = false, uiReady_ = false;
    developer::RuntimeCommands developerCommands_{developerOperations()};
    std::unique_ptr<developer::DeveloperApi> developerApi_;
    std::int64_t installed_ = 0;
};

class Window final : public juce::DocumentWindow {
public:
    explicit Window(std::unique_ptr<Content> content)
        : DocumentWindow("Djehuti Game Client", juce::Colours::black, DocumentWindow::allButtons)
    {
        setUsingNativeTitleBar(true);
        setResizable(true, true);
        setIcon(creation::ui::getSuiteLogoImage(creation::ui::SuiteLogoId::engine));
        setContentOwned(content.release(), true);
        centreWithSize(1280, 720);
        setVisible(true);
    }

    void closeButtonPressed() override { juce::JUCEApplication::getInstance()->systemRequestedQuit(); }
};
} // namespace

std::unique_ptr<juce::DocumentWindow> OpenRemoteGame(const juce::ArgumentList& arguments, juce::String& error)
{
    ClientSettings client{Option(arguments, "--join"), Option(arguments, "--gameplay-port").getIntValue(),
        Option(arguments, "--world"), Option(arguments, "--player"),
        juce::SystemStats::getEnvironmentVariable("DJEHUTI_GAMEPLAY_SECRET", {})};
    if (client.address.isEmpty() || !Identifier(client.world) || !Identifier(client.player)
        || client.port < 1 || client.port > 65535 || client.secret.getNumBytesAsUTF8() < 24) {
        error = "Specify --join HOST --gameplay-port PORT --world WORLD --player PLAYER and a gameplay credential.";
        return {};
    }
    creation::assets::ProjectSession projectSession;
    creation::suite::SuiteSettings suite;
    project::GameDocumentInfo game;
    if (const auto id = Option(arguments, "--project"); id.isNotEmpty()) {
        creation::suite::SuiteSettingsStore store;
        suite = store.load(error);
        if (!creation::assets::ProjectWorkspaceService::openProject(suite, id, projectSession, error)) return {};
        juce::Array<project::GameDocumentInfo> games;
        if (!project::EngineGameDocumentStore::loadGames(projectSession, games, error)) return {};
        const auto selected = Option(arguments, "--game");
        const auto found = std::find_if(games.begin(), games.end(), [&](const auto& entry) {
            return selected.isEmpty() || entry.id == selected || entry.name.equalsIgnoreCase(selected);
        });
        if (found == games.end()) { error = "The authored game was not found."; return {}; }
        game = *found;
    }
    const auto diagnostic = Option(arguments, "--client-output");
    const auto output = diagnostic.isEmpty() ? juce::File{} : juce::File::getCurrentWorkingDirectory().getChildFile(diagnostic);
    const bool simulated=arguments.containsOption("--vr-sim") && vr::SimulationEnabled();
    return std::make_unique<Window>(
        std::make_unique<Content>(std::move(client),std::move(projectSession),std::move(suite),game,output,
            arguments.containsOption("--ui-fixture")
                && juce::SystemStats::getEnvironmentVariable("DJEHUTI_DEV_GAME_UI_FIXTURE",{})=="1",
            simulated || arguments.containsOption("--vr"),simulated));
}
} // namespace ce::gameplay
