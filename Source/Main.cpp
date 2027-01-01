#include <JuceHeader.h>

#include <cstdlib>
#include <thread>

#include "Diagnostics/JuceLoggerBridge.h"
#include "Diagnostics/StartupStatus.h"
#include "Diagnostics/Unattended.h"
#include "Diagnostics/UiWatchdog.h"
#include "MainComponent.h"
#include "Gameplay/RemoteGameWindow.h"
#include "Project/EngineGameDocument.h"
#include "GameUi/GameUiDesigner.h"
#include "Deployment/ExportCommands.h"
#include "Runtime/GameClientWindow.h"
#include <creation/ui/CreationSuiteLogos.h>
#include <creation/ui/SuiteCommonSpacePanel.h>
#include <creation/services/SuiteVfsServiceClient.h>
#include <creation/services/SuiteVfsJsonStore.h>

namespace {
// The first reads from a storage service that has only just started take seconds. Reading the last project once on a
// worker, while the splash stays live, means the window thread's own opening of it does not wait for them. Nothing read
// here is kept, and a failure is left for that opening to report.
void WarmLastProject()
{
    juce::String error;
    const auto last = creation::services::SuiteVfsJsonStore::loadJson("engine-settings.json", error)
                          .getProperty("lastOpenedProjectId", {}).toString();
    if (last.isEmpty()) return;
    creation::suite::SuiteSettingsStore store;
    const auto settings = store.load(error);
    creation::assets::ProjectSession session;
    if (!creation::assets::ProjectWorkspaceService::openProject(settings, last, session, error)) return;
    ce::frust::PodCatalog pods;
    pods.LoadAll(session, error);
    ce::scene::ObjectDefinitionCatalog definitions;
    definitions.LoadAll(session, error);
    juce::Array<ce::project::GameDocumentInfo> games;
    ce::project::EngineGameDocumentStore::loadGames(session, games, error);
}
}

class CreationEngineApplication final : public juce::JUCEApplication {
public:
    const juce::String getApplicationName() override { return "Djehuti Engine"; }
    const juce::String getApplicationVersion() override { return "0.0.1"; }

    // Single-instance: launching the exe again (a shortcut double-click, a
    // tool relaunching it to "make sure it's running") must focus the
    // already-open window, not start a second process pointed at the same
    // project/VFS. JUCE's START_JUCE_APPLICATION macro handles the actual
    // IPC handshake -- with this false, a second launch attempt sends its
    // command line to the first instance's anotherInstanceStarted() below
    // and quits immediately, never reaching initialise() itself.
    bool moreThanOneInstanceAllowed() override {
        const juce::ArgumentList args("Djehuti Engine",getCommandLineParameters());
        return args.containsOption("--prepare-game-scripts") || args.containsOption("--join") || args.containsOption("--verify-game-ui-designer") || args.containsOption("--verify-terrain") || args.containsOption("--build-terrain-demo") || ce::deployment::IsExportCommand(args);
    }

    void initialise(const juce::String& parameters) override {
        // Installed before anything else runs so every juce::Logger::
        // writeToLog call from here on -- including ones inside
        // MainComponent's own constructor -- reaches EngineLog. See
        // JuceLoggerBridge's header comment.
        juce::Logger::setCurrentLogger(&loggerBridge_);
        juce::Logger::writeToLog("Djehuti Engine " + getApplicationVersion() + " starting: " +
            juce::File::getSpecialLocation(juce::File::currentExecutableFile).getFullPathName() + " " + parameters);
        const juce::ArgumentList arguments("Djehuti Engine", parameters);
        if (arguments.containsOption("--unattended")) ce::diagnostics::SetUnattended(true);
        // Compiled game scripts persist across sessions by default (content-keyed by the FRust host), beside the
        // shader cache next to the executable, and compile in a separate process rather than on the message thread.
        // FRUST_JIT_CACHE=0 turns it off; FRUST_JIT_CACHE_DIR picks another folder. Set before the host reads it.
        if (juce::SystemStats::getEnvironmentVariable("FRUST_JIT_CACHE_DIR", {}).isEmpty()) {
            const auto dir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getSiblingFile("script-cache");
            if (dir.createDirectory().wasOk()) {
                _putenv_s("FRUST_JIT_CACHE_DIR", dir.getFullPathName().toRawUTF8());
            }
        }
        if (!arguments.containsOption("--prepare-game-scripts") && !ce::deployment::IsExportCommand(arguments))
            watchdog_ = std::make_unique<ce::diagnostics::UiWatchdog>();
        if (const auto index = arguments.indexOfOption("--prepare-game-scripts"); index >= 0) {
            bool ok = false;
            if (index + 3 < arguments.size()) {
                juce::String error;
                ok = ce::runtime::PrepareGameClientScripts(arguments[index+1].text, arguments[index+2].text, error);
                if (!ok) juce::File(arguments[index+3].text).replaceWithText(error);
            }
            setApplicationReturnValue(ok ? 0 : 2);
            quit();
            return;
        }
        if (ce::deployment::IsExportCommand(arguments)) {
            setApplicationReturnValue(ce::deployment::RunExportCommand(arguments));
            quit();
            return;
        }
        if (arguments.containsOption("--verify-game-ui-designer") &&
            juce::SystemStats::getEnvironmentVariable("DJEHUTI_DEV_GAME_UI_FIXTURE",{})=="1") {
            juce::String error;
            const bool ok=ce::gameui::verifyDesigner(error);
            const int option=arguments.indexOfOption("--verify-game-ui-designer");
            if (option+1<arguments.size()) {
                const auto output=juce::File::getCurrentWorkingDirectory().getChildFile(arguments[option+1].text);
                output.replaceWithText(ok ? "Designer and project VFS verification passed." : error);
            }
            setApplicationReturnValue(ok ? 0 : 2);
            quit();
            return;
        }
        if (arguments.containsOption("--join")) {
            juce::String error;
            remoteWindow_ = ce::gameplay::OpenRemoteGame(arguments, error);
            if (!remoteWindow_) {
                juce::Logger::writeToLog(error);
                setApplicationReturnValue(2);
                quit();
            }
            return;
        }
        // `--verify-terrain <folder>` runs the editor normally and then drives the terrain tool through the real viewport,
        // writing captures and a report to the folder (TerrainVerification). Fixture-gated like the other verification modes.
        if (arguments.containsOption("--verify-terrain") && juce::SystemStats::getEnvironmentVariable("DJEHUTI_DEV_TERRAIN_FIXTURE", {}) == "1") {
            const int option = arguments.indexOfOption("--verify-terrain");
            if (option + 1 < arguments.size()) terrainVerifyOutput_ = juce::File::getCurrentWorkingDirectory().getChildFile(arguments[option + 1].text);
        }
        if (arguments.containsOption("--build-terrain-demo") && juce::SystemStats::getEnvironmentVariable("DJEHUTI_DEV_TERRAIN_FIXTURE", {}) == "1") {
            const int option = arguments.indexOfOption("--build-terrain-demo");
            if (option + 1 < arguments.size()) terrainDemoOutput_ = juce::File::getCurrentWorkingDirectory().getChildFile(arguments[option + 1].text);
        }
        splashWindow_ = std::make_unique<StartupSplashWindow>(getApplicationName());
        splashWindow_->report("Starting the Djehuti Suite storage service...", 0.02f);
        // The editor does not derive from SuiteJUCEApplication, so it makes the same shared startup check here: the
        // storage service is found or started, and answers, before anything opens a project. Starting it can take
        // seconds, so it happens off the window thread.
        startupWorker_ = std::thread([this] {
            serviceStatus_ = creation::services::SuiteVfsServiceClient::checkService();
            if (serviceStatus_.ready) {
                serviceChecked_ = true;   // the splash moves on to the next message
                WarmLastProject();
            }
            startupWorkDone_ = true;
        });
        continueStartupWhenReady();
    }

    void continueStartupWhenReady() {
        if (splashWindow_ == nullptr) return;
        if (!startupWorkDone_) {
            if (serviceChecked_) splashWindow_->report("Reading your project...", 0.03f);
            juce::Timer::callAfterDelay(50, [this] { continueStartupWhenReady(); });
            return;
        }
        startupWorker_.join();
        if (!serviceStatus_.ready) {
            splashWindow_.reset();
            ce::diagnostics::StartupStatus::instance().setFailed(serviceStatus_.problem.toStdString());
            if (ce::diagnostics::IsUnattended()) {
                setApplicationReturnValue(ce::diagnostics::ReportFatal(getApplicationName() + " cannot start", serviceStatus_.problem));
                quit();
                return;
            }
            juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon, getApplicationName() + " cannot start",
                serviceStatus_.problem, "Close", nullptr, juce::ModalCallbackFunction::create([this](int) { quit(); }));
            return;
        }
        splashWindow_->report("Preparing Djehuti Engine...", 0.04f);

        // Let the native splash paint before synchronous JUCE component
        // construction begins. MainComponent reports real stages below.
        juce::Timer::callAfterDelay(25, [this] { createMainWindow(); });
    }

    void anotherInstanceStarted(const juce::String&) override {
        if (mainWindow_ == nullptr) return;
        if (auto* peer = mainWindow_->getPeer(); peer != nullptr && peer->isMinimised()) peer->setMinimised(false);
        mainWindow_->toFront(true);
    }

    void shutdown() override {
        juce::Logger::writeToLog("Djehuti Engine shutting down.");
        if (startupWorker_.joinable()) startupWorker_.join();
        watchdog_ = nullptr;
        remoteWindow_ = nullptr;
        mainWindow_ = nullptr;
        splashWindow_ = nullptr;
        juce::Logger::setCurrentLogger(nullptr);
    }

    void systemRequestedQuit() override { quit(); }

private:
    class StartupSplashWindow final : public juce::DocumentWindow {
    public:
        explicit StartupSplashWindow(const juce::String& title)
            : DocumentWindow(title, juce::Colour(0xff0b0f14), 0)
        {
            auto content = std::make_unique<creation::ui::SuiteCommonSpacePanel>(creation::ui::SuiteCommonSpacePanel::Mode::splash);
            panel_ = content.get();
            panel_->setSelectedLogoId(creation::ui::SuiteLogoId::engine);
            setContentOwned(content.release(), true);
            setUsingNativeTitleBar(false);
            setAlwaysOnTop(true);
            centreWithSize(1040, 700);
            setVisible(true);
        }

        void report(const juce::String& status, float progress)
        {
            if (panel_ == nullptr) return;
            panel_->setStatusText(status);
            panel_->setProgress(progress);
            panel_->setFooterText(juce::String(juce::roundToInt(progress * 100.0f)) + "% complete");
            panel_->repaint();
            repaint();
            if (auto* peer = getPeer(); peer != nullptr)
                peer->performAnyPendingRepaintsNow();
        }

    private:
        creation::ui::SuiteCommonSpacePanel* panel_ = nullptr;
    };

    class MainWindow final : public juce::DocumentWindow {
    public:
        MainWindow(const juce::String& name, MainComponent::StartupProgressCallback startupProgressCallback)
            : DocumentWindow(name,
                              juce::Desktop::getInstance().getDefaultLookAndFeel().findColour(
                                   juce::ResizableWindow::backgroundColourId),
                              DocumentWindow::allButtons) {
            setUsingNativeTitleBar(true);
            setResizable(true, true);
            setIcon(creation::ui::getSuiteLogoImage(creation::ui::SuiteLogoId::engine));
            setContentOwned(new MainComponent(std::move(startupProgressCallback)), true);
            centreWithSize(1400, 900);
            setVisible(true);
        }

        void closeButtonPressed() override { juce::JUCEApplication::getInstance()->systemRequestedQuit(); }
    };

    void createMainWindow()
    {
        if (splashWindow_ == nullptr) return;
        auto reportProgress = [this](const juce::String& status, float progress) {
            ce::diagnostics::StartupStatus::instance().report(status.toStdString(), progress);
            juce::Logger::writeToLog("[startup] " + juce::String(juce::roundToInt(progress * 100.0f)) + "% " + status);
            if (splashWindow_ == nullptr) return;

            splashWindow_->report(status, progress);
            if (progress >= 1.0f) {
                juce::Component::SafePointer<StartupSplashWindow> splash(splashWindow_.get());
                juce::Timer::callAfterDelay(200, [this, splash] {
                    if (splash != nullptr && splashWindow_.get() == splash.getComponent())
                        splashWindow_ = nullptr;
                });
            }
        };
        mainWindow_ = std::make_unique<MainWindow>(getApplicationName(), std::move(reportProgress));
        if (terrainVerifyOutput_ != juce::File{})
            if (auto* content = dynamic_cast<MainComponent*>(mainWindow_->getContentComponent())) content->RunTerrainVerification(terrainVerifyOutput_);
        if (terrainDemoOutput_ != juce::File{})
            if (auto* content = dynamic_cast<MainComponent*>(mainWindow_->getContentComponent())) content->RunTerrainDemo(terrainDemoOutput_);
    }

    juce::File terrainVerifyOutput_, terrainDemoOutput_;
    std::unique_ptr<juce::DocumentWindow> remoteWindow_;
    std::unique_ptr<MainWindow> mainWindow_;
    std::unique_ptr<StartupSplashWindow> splashWindow_;
    std::thread startupWorker_;
    std::atomic<bool> serviceChecked_{ false }, startupWorkDone_{ false };
    creation::services::SuiteVfsServiceClient::ServiceStatus serviceStatus_;   // the worker's until startupWorkDone_
    ce::diagnostics::JuceLoggerBridge loggerBridge_;
    std::unique_ptr<ce::diagnostics::UiWatchdog> watchdog_;
};

START_JUCE_APPLICATION(CreationEngineApplication)
