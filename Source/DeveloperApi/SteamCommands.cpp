#include "SteamCommands.h"

#include "Json.h"

namespace ce::developer
{
namespace
{
Value Type(const char* type) { return Object({{"type", type}}); }
Value Any() { return Object({{"type", "any"}}); }
Value Struct(std::initializer_list<std::pair<const char*, Value>> fields, std::initializer_list<Value> required)
{
    return Object({{"type", "object"}, {"properties", Object(fields)}, {"required", Array(required)}, {"additionalProperties", false}});
}
Value Action() { return Object({{"enum", Array({"launch", "build", "upload"})}}); }
} // namespace

void SteamCommands::SetProvider(SteamServiceProvider provider)
{
    std::lock_guard lock(mutex_);
    provider_ = std::move(provider);
}

bool SteamCommands::Available() const
{
    std::lock_guard lock(mutex_);
    return provider_ && provider_() != nullptr;
}

const char* SteamCommands::Describe(SteamAction action)
{
    switch (action) {
        case SteamAction::status: return "Reports the Steam integration of the open game: plugin installed and enabled, configuration, validation issues per action, the Steam client and user detected on this machine, stored credentials (names only) and recent operations.";
        case SteamAction::configGet: return "Returns the Steam configuration (runtime and authoring fields) and its validation issues for launch, build and upload.";
        case SteamAction::configSet: return "Changes any subset of the Steam configuration: mode (development|production), appId, serverAppId, gamePort, queryPort, serverVersion, sdkPath, steamCmdPath, steamUser, buildOutput, buildDescription, exportProfile, depots [{id,name,target}]. Saves it with the game project and returns the result with its issues. Development mode needs no AppID or key.";
        case SteamAction::pluginEnable: return "Installs the Steam plugin into the game's code folder (idempotent) and enables or disables it for the game. Steam stays optional: a game that does not enable it never loads Steam.";
        case SteamAction::secretSet: return "Stores the Steam Web API key outside the project, encrypted for the current Windows user. Never echoed or exported.";
        case SteamAction::secretClear: return "Removes a stored Steam credential.";
        case SteamAction::validate: return "Lists what is missing or wrong for an action (launch, build or upload); development launch needs nothing beyond the plugin being enabled.";
        case SteamAction::launch: return "Exports the game with the Steam plugin and application identity (AppID 480 in development mode), starts it, and reports Steamworks initialization: client detected, user, SteamID, display name. Returns an operation to poll with steam.operation.";
        case SteamAction::buildPrepare: return "Exports the game for Steam distribution and writes the SteamPipe app and depot scripts, without uploading. Returns an operation; its result lists the files and the exact SteamCMD command.";
        case SteamAction::buildUpload: return "Prepares the build and uploads it with SteamCMD. Never publishes: the build is not set live. Needs production AppID, depots, SteamCMD and an account with upload rights; Steam Guard or a first password is entered in the SteamCMD console it opens, or by a previous interactive login (interactive=false).";
        case SteamAction::operation: return "Reads one operation (state queued|running|succeeded|failed|needs_input|cancelled, progress lines, result) or, without an id, the recent operations.";
        case SteamAction::operationCancel: return "Cancels a running operation.";
    }
    return "";
}

Value SteamCommands::Parameters(SteamAction action)
{
    const auto id = Object({{"type", "string"}, {"pattern", "^[a-zA-Z0-9_-]{1,64}$"}});
    switch (action) {
        case SteamAction::status:
        case SteamAction::configGet: return Struct({}, {});
        case SteamAction::configSet: return Struct({{"config", Any()}}, {"config"});
        case SteamAction::pluginEnable:
            return Struct({{"enabled", Type("boolean")}, {"mode", Object({{"enum", Array({"development", "production"})}})}}, {"enabled"});
        case SteamAction::secretSet:
            return Struct({{"name", Object({{"enum", Array({"webApiKey"})}})},
                           {"value", Object({{"type", "string"}, {"minLength", 8}, {"maxLength", 256}})}}, {"name", "value"});
        case SteamAction::secretClear: return Struct({{"name", Object({{"enum", Array({"webApiKey"})}})}}, {"name"});
        case SteamAction::validate: return Struct({{"action", Action()}}, {"action"});
        case SteamAction::launch:
            return Struct({{"vr", Type("boolean")}, {"closeAfter", Type("boolean")}, {"profile", Object({{"type", "string"}, {"maxLength", 96}})}}, {});
        case SteamAction::buildPrepare:
            return Struct({{"profile", Object({{"type", "string"}, {"maxLength", 96}})}}, {});
        case SteamAction::buildUpload:
            return Struct({{"profile", Object({{"type", "string"}, {"maxLength", 96}})}, {"interactive", Type("boolean")}}, {});
        case SteamAction::operation: return Struct({{"id", id}}, {});
        case SteamAction::operationCancel: return Struct({{"id", id}}, {"id"});
    }
    return Struct({}, {});
}

Value SteamCommands::Execute(SteamAction action, Access access, const Value& arguments)
{
    juce::ignoreUnused(access);
    SteamServiceProvider provider;
    {
        std::lock_guard lock(mutex_);
        provider = provider_;
    }
    const auto service = provider ? provider() : nullptr;
    if (!service) Reject("unsupported", "No game project is open in this process.", 404);
    std::string error;
    Value result;
    const auto fail = [&](const char* code = "operation_failed", int http = 400) {
        Reject(code, error.empty() ? "The Steam operation failed." : error.c_str(), http);
    };
    switch (action) {
        case SteamAction::status:
        case SteamAction::configGet: return service->Status();
        case SteamAction::configSet:
            if (!service->SetConfig(Get(arguments, "config"), result, error)) fail("invalid_input");
            return result;
        case SteamAction::pluginEnable:
            if (!service->EnablePlugin(static_cast<bool>(Get(arguments, "enabled")), Get(arguments, "mode").toString().toStdString(), result, error)) fail();
            return result;
        case SteamAction::secretSet:
            if (!service->SetSecret(Get(arguments, "name").toString().toStdString(), Get(arguments, "value").toString().toStdString(), error)) fail();
            return Object({{"stored", true}});
        case SteamAction::secretClear:
            if (!service->ClearSecret(Get(arguments, "name").toString().toStdString(), error)) fail();
            return Object({{"cleared", true}});
        case SteamAction::validate: return service->Validate(Get(arguments, "action").toString().toStdString());
        case SteamAction::launch:
        case SteamAction::buildPrepare:
        case SteamAction::buildUpload: {
            const char* kind = action == SteamAction::launch ? "launch" : action == SteamAction::buildPrepare ? "prepare" : "upload";
            if (!service->Start(kind, arguments, result, error)) fail("precondition_failed", 409);
            return result;
        }
        case SteamAction::operation: return service->Operation(Get(arguments, "id").toString().toStdString());
        case SteamAction::operationCancel:
            if (!service->Cancel(Get(arguments, "id").toString().toStdString(), error)) fail("not_found", 404);
            return Object({{"cancelled", true}});
    }
    return {};
}
} // namespace ce::developer
