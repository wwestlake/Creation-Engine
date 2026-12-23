// Export include/exclude rule matching and profile round trip (CE order 2026-12-22, section 5).
#include "Deployment/ExportRules.h"

#include <iostream>
#include <string>
#include <vector>

namespace r = ce::deployment::rules;
static int failures = 0;
static void expect(bool ok, const char* what) { if (!ok) { std::cout << "FAIL: " << what << '\n'; ++failures; } }

int main()
{
    expect(r::MatchesPath("game/ui/hud.json", "game/ui/hud.json"), "exact path matches");
    expect(!r::MatchesPath("game/ui/hud.json", "game/ui/hud.json.bak"), "exact path is not a prefix match");
    expect(r::MatchesPath("game/debug/", "game/debug/a/b.txt"), "directory rule matches descendants");
    expect(!r::MatchesPath("game/debug/", "game/debugger/a.txt"), "directory rule respects the boundary");
    expect(!r::MatchesPath("game/debug/", "game/debug"), "directory rule does not match the bare name");
    expect(!r::MatchesPath("asset:abc", "asset:abc"), "asset rules are not path rules");
    expect(!r::MatchesPath("", "x"), "empty rule matches nothing");

    expect(r::MatchesAsset("asset:abc", "abc", "abc@3"), "bare id matches the asset");
    expect(r::MatchesAsset("asset:abc", "abc", ""), "bare id matches an asset without a version id");
    expect(r::MatchesAsset("asset:abc@3", "abc", "abc@3"), "versioned rule matches that version");
    expect(!r::MatchesAsset("asset:abc@2", "abc", "abc@3"), "versioned rule does not match another version");
    expect(!r::MatchesAsset("asset:ab", "abc", "abc@3"), "a shorter id is not a prefix match");
    expect(!r::MatchesAsset("game/x.json", "abc", "abc@3"), "path rules are not asset rules");
    expect(r::MatchesAsset("asset:abc", "asset:abc", "asset:abc@3"), "catalog ids that carry their own asset: prefix match a rule");
    expect(r::MatchesAsset("asset:abc@3", "asset:abc", "asset:abc@3"), "a versioned rule matches a prefixed version id");
    expect(!r::MatchesAsset("asset:abc@2", "asset:abc", "asset:abc@3"), "a versioned rule does not match another prefixed version");

    const std::vector<std::string> list{"game/a/", "asset:abc", "game/b.json"};
    const auto* first = r::FirstPathMatch(list, "game/a/x");
    expect(first && *first == "game/a/", "first matching path rule in declaration order");
    expect(r::FirstPathMatch(list, "game/c.json") == nullptr, "no match returns null");
    const auto* asset = r::FirstAssetMatch(list, "abc", "abc@1");
    expect(asset && *asset == "asset:abc", "asset rule found");

    std::cout << (failures == 0 ? "Export rule matching passed.\n" : "Export rule matching FAILED.\n");
    return failures == 0 ? 0 : 1;
}
