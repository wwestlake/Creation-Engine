#pragma once

#include <string>
#include <vector>

// Export profile include/exclude rule matching (CE order 2026-12-22, section 5). Pure functions, no JUCE, so the
// precedence can be tested in isolation (tests/ExportRulesSmoke.cpp).
//
// A rule is one of
//   asset:<id>[@<version>]   a catalog asset (an id without a version matches every version of it)
//   <path>                   one VFS path
//   <dir>/                   everything under a VFS directory
//
// Precedence, applied identically on every export of the same project and profile:
//   1. Required content always ships: anything a packaged scene, the game document, UI, pack, asset dependency or
//      `asset:` reference needs. An exclude rule that matches required content is a CONFLICT and fails the export;
//      the message names the rule, the item and what required it. Nothing required is ever dropped silently.
//   2. Otherwise `exclude` wins over `include` directory rules and over the authored-folder sweep (and over the
//      neighbour files swept in beside a model). It is recorded in the manifest under "excluded".
//   3. An exact `include` (asset: or single path) that an `exclude` rule also matches is a CONFLICT, not a silent loss.
namespace ce::deployment::rules
{
inline bool SamePath(const std::string& rule, const std::string& path)
{
    return !rule.empty() && rule.back() != '/' && rule == path;
}
inline bool UnderDirectory(const std::string& rule, const std::string& path)
{
    return rule.size() > 1 && rule.back() == '/' && path.compare(0, rule.size(), rule) == 0;
}
inline bool MatchesPath(const std::string& rule, const std::string& path)
{
    if (rule.compare(0, 6, "asset:") == 0) return false;
    return SamePath(rule, path) || UnderDirectory(rule, path);
}
inline std::string StripAssetPrefix(const std::string& value)
{
    return value.compare(0, 6, "asset:") == 0 ? value.substr(6) : value;
}
// Catalog ids and version ids may carry their own "asset:" prefix; a rule is written with exactly one.
inline bool MatchesAsset(const std::string& rule, const std::string& rawId, const std::string& rawVersionId)
{
    if (rule.compare(0, 6, "asset:") != 0) return false;
    const std::string id = StripAssetPrefix(rawId);
    const std::string versionId = StripAssetPrefix(rawVersionId);
    const std::string target = rule.substr(6);
    const auto at = target.find('@');
    if (at == std::string::npos) return target == id || (!versionId.empty() && versionId.compare(0, target.size() + 1, target + "@") == 0);
    return target == versionId;
}
// First rule in `list` (declaration order) that matches, or nullptr.
inline const std::string* FirstPathMatch(const std::vector<std::string>& list, const std::string& path)
{
    for (const auto& r : list) if (MatchesPath(r, path)) return &r;
    return nullptr;
}
inline const std::string* FirstAssetMatch(const std::vector<std::string>& list, const std::string& id, const std::string& versionId)
{
    for (const auto& r : list) if (MatchesAsset(r, id, versionId)) return &r;
    return nullptr;
}
}
