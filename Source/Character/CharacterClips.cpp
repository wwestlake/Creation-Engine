#include "Character/CharacterClips.h"

#include <mutex>
#include <string>
#include <unordered_map>

#include "Animation/AnimationRetarget.h"
#include "Character/HumanoidLocomotionClips.h"

namespace ce::character
{
std::shared_ptr<std::vector<AnimationClip>> ResolveLocomotionClips(
    const scene::AssetCatalog& catalog, const juce::String& cacheKey, const scene::Skeleton& skeleton,
    const juce::Matrix3D<float>& modelSpaceBasis, std::shared_ptr<std::vector<AnimationClip>> authoredClips,
    const juce::String& libraryAssetId)
{
    if (authoredClips != nullptr && !authoredClips->empty()) return authoredClips;

    static std::mutex mutex;
    static std::unordered_map<std::string, std::shared_ptr<std::vector<AnimationClip>>> cache;
    const auto key = (cacheKey + "|" + libraryAssetId).toStdString();
    const std::lock_guard<std::mutex> lock(mutex);
    if (const auto found = cache.find(key); found != cache.end()) return found->second;

    std::shared_ptr<std::vector<AnimationClip>> resolved;
    if (const auto library = catalog.FindAnimationLibrary(libraryAssetId); library.has_value() && library->skeleton != nullptr &&
                                                                          library->clips != nullptr)
    {
        animation::RetargetConfig config;
        juce::String error;
        if (!animation::RetargetConfig::FromJson(library->retargetConfigJson, config, error))
            juce::Logger::writeToLog("Animation library " + libraryAssetId + ": " + error);
        else
        {
            resolved = animation::RetargetClips({ library->skeleton.get(), library->modelSpaceBasis }, *library->clips,
                                                { &skeleton, modelSpaceBasis }, config, error);
            if (resolved == nullptr)
                juce::Logger::writeToLog("Animation library " + libraryAssetId + " could not be retargeted: " + error);
        }
    }
    else
        juce::Logger::writeToLog("Animation library " + libraryAssetId + " is not loaded; using generated locomotion clips.");

    if (resolved == nullptr) resolved = BuildHumanoidLocomotionClips(skeleton);
    cache.emplace(key, resolved);
    return resolved;
}
} // namespace ce::character
