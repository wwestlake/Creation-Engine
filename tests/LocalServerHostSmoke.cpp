// Local dedicated server hosting (Source/Hosting): configure, launch detached, monitor, adopt from a new host, stop gracefully,
// force-terminate. The "server" is this executable in --fake-server mode, speaking the same status/stop-file contract as
// DjehutiEngineServer, so the test needs no game content.
#include "Hosting/LocalServerHost.h"
#include "Hosting/LocalServerProcess.h"

#include <iostream>

namespace
{
int failures = 0;
void Check(bool condition, const char* what)
{
    if (!condition) { std::cerr << "FAILED: " << what << std::endl; ++failures; }
}

juce::String Option(const juce::StringArray& args, const char* name)
{
    const auto index = args.indexOf(name);
    return index >= 0 && index + 1 < args.size() ? args[index + 1] : juce::String{};
}

int FakeServer(const juce::StringArray& args)
{
    ce::hosting::ServerStatusWriter status(juce::File(Option(args, "--status-file")));
    const juce::File stop(Option(args, "--stop-file"));
    const auto world = Option(args, "--world");
    const int port = Option(args, "--gameplay-port").getIntValue();
    status.Publish(ce::hosting::ServerState::starting, 0, world, 0);
    juce::Thread::sleep(200);
    std::int64_t tick = 0;
    status.Publish(ce::hosting::ServerState::running, port, world, tick);
    while (!stop.existsAsFile()) {
        ++tick;
        status.Heartbeat(port, world, tick);
        juce::Thread::sleep(20);
    }
    status.Publish(ce::hosting::ServerState::stopping, port, world, tick);
    juce::Thread::sleep(100);
    status.Publish(ce::hosting::ServerState::stopped, port, world, tick);
    return 0;
}
} // namespace

int main(int argc, char* argv[])
{
    juce::StringArray args;
    for (int i = 1; i < argc; ++i) args.add(juce::CharPointer_UTF8(argv[i]));
    if (args.contains("--fake-server")) return FakeServer(args);

    using namespace ce::hosting;
    const auto self = juce::File::getSpecialLocation(juce::File::currentExecutableFile);
    const auto root = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("ce-local-server-host-" + juce::String(juce::Time::currentTimeMillis()));
    const auto run = root.getChildFile("run");

    // Quoting follows CommandLineToArgvW.
    Check(process::QuoteWindowsArgument("plain") == "plain", "plain argument is not quoted");
    Check(process::QuoteWindowsArgument("a b") == "\"a b\"", "space is quoted");
    Check(process::QuoteWindowsArgument("C:\\x y\\") == "\"C:\\x y\\\\\"", "trailing backslash doubled inside quotes");
    Check(process::QuoteWindowsArgument("say \"hi\"") == "\"say \\\"hi\\\"\"", "quotes escaped");

    // Configuration is validated before anything starts.
    LocalServerConfig config;
    config.executable = self;
    config.world = "reception";
    config.port = 27640;
    config.extraArguments = {"--fake-server"};
    juce::String error;
    {
        auto bad = config; bad.world = "../x";
        Check(BuildServerArguments(bad, run, error).isEmpty(), "invalid world refused");
        bad = config; bad.bind = "0.0.0.0";
        Check(BuildServerArguments(bad, run, error).isEmpty(), "public bind without trustedNetwork refused");
        bad = config; bad.package = root; // run directory inside the "distribution"
        Check(BuildServerArguments(bad, run, error).isEmpty(), "run directory inside the distribution refused");
        bad = config; bad.sessionParameters = juce::JSON::parse("[1,2]");
        Check(BuildServerArguments(bad, run, error).isEmpty(), "session parameters that are not an object refused");
        const auto good = BuildServerArguments(config, run, error);
        Check(good.contains("--status-file") && good.contains("--stop-file") && good.contains("--log-file"), "status, stop and log files passed");
        Check(good.contains("--gameplay-port") && good.contains("27640") && good.contains("--fake-server"), "port and extra arguments passed");
    }

    config.sessionParameters = juce::JSON::parse(R"({"start":"reception","seed":42})");
    Check(BuildServerArguments(config, run, error).contains("--session-params"), "session parameters passed as a file");
    LocalServerStatus status;
    {
        LocalServerHost host(run);
        Check(host.Status().state == ServerState::absent, "nothing hosted yet");
        Check(host.Launch(config, error), ("launch: " + error).toRawUTF8());
        Check(host.WaitUntilRunning(10000, status, error), ("running: " + error).toRawUTF8());
        Check(status.port == 27640 && status.world == "reception" && status.processId > 0, "status reports port, world and process");
        const auto parameters = juce::JSON::parse(run.getChildFile(sessionParametersFileName).loadFileAsString());
        Check(parameters["start"].toString() == "reception" && static_cast<int>(parameters["seed"]) == 42, "session parameters written for the server");
        Check(!host.Launch(config, error), "a second launch into a live run directory is refused");
    } // the host (the "client") goes away; the server must not

    {
        LocalServerHost adopted(run);
        juce::Thread::sleep(1500);
        status = adopted.Status();
        Check(status.state == ServerState::running, "server outlives its host and is adopted by a new one");
        Check(status.tick > 0, "heartbeat advances");
        Check(adopted.Stop(5000, error), ("graceful stop: " + error).toRawUTF8());
        status = adopted.Status();
        Check(status.state == ServerState::stopped, "graceful stop ends in stopped");
        Check(!process::IsAlive(status.processId), "process gone after stop");
    }

    {
        LocalServerHost host(run);
        Check(host.Launch(config, error), ("relaunch: " + error).toRawUTF8());
        Check(host.WaitUntilRunning(10000, status, error), ("running again: " + error).toRawUTF8());
        Check(host.Terminate(error), ("terminate: " + error).toRawUTF8());
        const auto ended = host.Status();
        Check(ended.state == ServerState::failed && !process::IsAlive(status.processId), "force-terminate ends the process and says so");
    }

    root.deleteRecursively();
    if (failures == 0) std::cout << "LocalServerHostSmoke: all checks passed" << std::endl;
    return failures == 0 ? 0 : 1;
}
