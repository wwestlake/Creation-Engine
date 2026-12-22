// Export reference scanner rules (Source/Deployment/ReferenceScan.h, docs/EXPORT_DEPENDENCY_RESOLUTION.md).
#include "Deployment/ReferenceScan.h"

#include <iostream>
#include <vector>

namespace
{
int failures = 0;
void Check(bool ok, const char* what)
{
    if (!ok) { ++failures; std::cerr << "FAIL: " << what << std::endl; }
}
}

int main()
{
    using ce::deployment::ScanReferences;
    {   // catalog references, with and without a version, in the forms authored documents use
        std::set<std::string> refs;
        ScanReferences("meshAssetId=\"asset:17026a32c07045db9391854cdf46ea82\" meshAssetVersionId=\"asset:17026a32c07045db9391854cdf46ea82@2\" "
                       "pin default string asset:fdf7b9979d92400e9fa62ca0de0f50fc;", refs, {});
        Check(refs.size() == 3, "an unversioned reference, a versioned one and a bare one are three distinct references");
        Check(refs.count("asset:17026a32c07045db9391854cdf46ea82@2") == 1, "the version number belongs to the reference");
        Check(refs.count("asset:fdf7b9979d92400e9fa62ca0de0f50fc") == 1, "a reference ends at the first non-hex character");
    }
    {   // things that only look like references are ignored
        std::set<std::string> refs;
        ScanReferences("asset:short asset:17026a32c07045db9391854cdf46ea82ff asset: asset:zz17026a32c07045db9391854cdf46ea82", refs, {});
        Check(refs.empty(), "too short, longer than an id, empty and non-hex are not references");
        ScanReferences("asset:17026a32c07045db9391854cdf46ea82@", refs, {});
        Check(refs.count("asset:17026a32c07045db9391854cdf46ea82") == 1, "an '@' without digits is not a version");
    }
    {   // names, lowercased, as gameplay data addresses object definitions and materials
        std::vector<std::string> names;
        ScanReferences("{\"object\": \"SF_Item_Belt\", \"material\": \"M_Wool\", \"id\": \"x\", \"fits\": [\"belt\"]}", *new std::set<std::string>,
                       [&](const std::string& n) { names.push_back(n); });
        const auto has = [&](const char* n) { for (const auto& s : names) if (s == n) return true; return false; };
        Check(has("sf_item_belt") && has("m_wool") && has("belt"), "names are found and lowercased");
        Check(!has("x"), "names shorter than three characters are skipped");
        std::vector<std::string> longer;
        ScanReferences(std::string(97, 'a'), *new std::set<std::string>, [&](const std::string& n) { longer.push_back(n); });
        Check(longer.empty(), "names longer than 96 characters are skipped");
    }
    {   // a large document scans in linear time (it is megabytes in practice)
        std::string big;
        for (int i = 0; i < 200000; ++i) big += "<Entity name=\"Thing_" + std::to_string(i) + "\" mesh=\"asset:17026a32c07045db9391854cdf46ea82\"/>\n";
        std::set<std::string> refs;
        std::size_t tokens = 0;
        ScanReferences(big, refs, [&](const std::string&) { ++tokens; });
        Check(refs.size() == 1 && tokens > 200000, "a document of several megabytes is scanned");
    }
    std::cout << (failures == 0 ? "ReferenceScanSmoke passed" : "ReferenceScanSmoke FAILED") << std::endl;
    return failures == 0 ? 0 : 1;
}
