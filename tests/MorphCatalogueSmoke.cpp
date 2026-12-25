// Morph catalogue (CHR-3) and clothing proxy fitting (CHR-2): data-driven modifiers over sparse targets, bounded
// profiles and caches, landmark joints, and garments re-evaluated from the morphed body.
#include "Character/ClothingFit.h"
#include "Character/MorphCatalogue.h"
#include "Character/MorphCatalogueIo.h"
#include "Character/ProxyGarment.h"

#include <cmath>
#include <cstdio>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <psapi.h>
#pragma comment(lib, "psapi.lib")
#endif

using namespace ce::character;

namespace
{
int failures = 0;
void Check(bool ok, const char* what, double value = 0.0)
{
    std::printf("%s %s (%.5f)\n", ok ? "PASS" : "FAIL", what, value);
    if (!ok) ++failures;
}
size_t WorkingSetBytes()
{
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS counters{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters))) return counters.WorkingSetSize;
#endif
    return 0;
}

// A 4-vertex body: a unit square in z = 0 whose far edge (vertices 2, 3) is the "height".
const float kRest[12] = { 0, 0, 0, 1, 0, 0, 0, 0, 2, 1, 0, 2 };
}

int main()
{
    MorphCatalogue catalogue;
    {
        // A seam: two vertices at one position (different authored normals) on two triangles facing +z and +x.
        std::vector<ce::Vertex> seam(6);
        const float pos[6][3] = { {0,0,0}, {1,0,0}, {0,1,0}, {0,0,0}, {0,1,0}, {0,0,1} };
        for (int i = 0; i < 6; ++i) for (int k = 0; k < 3; ++k) { seam[i].position[k] = pos[i][k]; seam[i].normal[k] = 0.0f; }
        ce::character::RecomputeNormalsWelded(seam, { 0, 1, 2, 3, 4, 5 });
        float dot = 0.0f;
        for (int k = 0; k < 3; ++k) dot += seam[0].normal[k] * seam[3].normal[k];
        Check(dot > 0.999f, "seam duplicates share one normal", dot);
        Check(std::fabs(seam[0].normal[2]) > 0.5f && std::fabs(seam[0].normal[0]) > 0.5f, "seam normal blends both faces", seam[0].normal[2]);
    }
    Check(catalogue.AddTarget({ "taller", { 2, 3 }, { 0, 0, 0.5f, 0, 0, 0.5f } }), "target added");
    Check(catalogue.AddTarget({ "shorter", { 2, 3 }, { 0, 0, -0.5f, 0, 0, -0.5f } }), "second target added");
    Check(catalogue.AddTarget({ "wider", { 1, 3 }, { 0.25f, 0, 0, 0.25f, 0, 0 } }), "third target added");
    Check(!catalogue.AddTarget({ "taller", {}, {} }), "duplicate target refused");
    Check(!catalogue.AddTarget({ "bad", { 0 }, { 1, 2 } }), "mismatched delta refused");
    Check(!catalogue.AddTarget({ "nan", { 0 }, { std::nanf(""), 0, 0 } }), "non-finite delta refused");
    Check(catalogue.AddModifier({ "height", 0.0f, 0.5f, 1.0f, "taller", "shorter" }), "modifier added");
    Check(catalogue.AddModifier({ "width", 0.0f, 0.0f, 1.0f, "wider", "" }), "one-sided modifier added");
    Check(!catalogue.AddModifier({ "ghost", 0.0f, 0.5f, 1.0f, "missing", "" }), "unknown target refused");
    Check(!catalogue.AddModifier({ "range", 1.0f, 0.5f, 0.0f, "", "" }), "inverted range refused");

    std::vector<float> out;
    MorphProfile neutral;
    catalogue.Apply(neutral, kRest, 4, out);
    bool same = true;
    for (int i = 0; i < 12; ++i) same = same && out[std::size_t(i)] == kRest[i];
    Check(same, "an empty profile leaves the rest body");

    MorphProfile tall;
    tall.values["height"] = 1.0f;
    catalogue.Apply(tall, kRest, 4, out);
    Check(std::abs(out[8] - 2.5f) < 1e-6f && std::abs(out[11] - 2.5f) < 1e-6f && out[2] == 0.0f, "positive side blends its target at full weight", out[8]);
    tall.values["height"] = 0.75f;
    catalogue.Apply(tall, kRest, 4, out);
    Check(std::abs(out[8] - 2.25f) < 1e-6f, "half way to maximum blends half the target", out[8]);
    tall.values["height"] = 0.0f;
    catalogue.Apply(tall, kRest, 4, out);
    Check(std::abs(out[8] - 1.5f) < 1e-6f, "negative side blends the other target", out[8]);

    MorphProfile mixed;
    mixed.values["height"] = 1.0f;
    mixed.values["width"] = 1.0f;
    mixed.values["unknown"] = 3.0f;
    mixed.values["height2"] = 3.0f;
    const int changed = catalogue.Normalize(mixed);
    Check(changed == 2 && mixed.values.size() == 2, "unknown modifiers are dropped", changed);
    MorphProfile over;
    over.values["height"] = 9.0f;
    catalogue.Normalize(over);
    Check(over.values["height"] == 1.0f, "out-of-range values are clamped", over.values["height"]);

    MorphProfile a, b;
    a.values["height"] = 0.5f;
    b.values["height"] = 0.5f;
    b.values["width"] = 0.0f;
    Check(catalogue.ProfileKey(a) == catalogue.ProfileKey(b) && catalogue.ProfileKey(a) == catalogue.ProfileKey({}), "neutral entries do not change the key");
    b.values["width"] = 0.4f;
    Check(catalogue.ProfileKey(a) != catalogue.ProfileKey(b), "a different body has a different key");

    MorphCatalogue other;
    other.AddTarget({ "taller", { 2 }, { 0, 0, 0.5f } });
    other.AddModifier({ "height", 0.0f, 0.5f, 1.0f, "taller", "" });
    Check(other.Identity() != catalogue.Identity(), "catalogue identity follows content", 0.0);

    MorphProfile skip;
    skip.values["height"] = 1.0f;
    const size_t skipped = catalogue.Apply(skip, kRest, 3, out);
    Check(skipped > 0 && out.size() == 9, "deltas beyond the mesh are skipped, not written", double(skipped));

    float p[3];
    catalogue.Apply(tall = MorphProfile{}, kRest, 4, out);
    Check(MorphCatalogue::LandmarkPosition({ "head", { 2, 3 } }, kRest, 4, p) && std::abs(p[0] - 0.5f) < 1e-6f && std::abs(p[2] - 2.0f) < 1e-6f, "landmark is the mean of its vertices", p[2]);
    MorphProfile grown;
    grown.values["height"] = 1.0f;
    catalogue.Apply(grown, kRest, 4, out);
    Check(MorphCatalogue::LandmarkPosition({ "head", { 2, 3 } }, out.data(), 4, p) && std::abs(p[2] - 2.5f) < 1e-6f, "landmark follows the morphed body", p[2]);
    Check(!MorphCatalogue::LandmarkPosition({ "none", { 99 } }, kRest, 4, p), "landmark with no valid vertex is refused");

    MorphMeshCache cache(3);
    for (std::uint64_t k = 1; k <= 3; ++k) cache.Store(k, std::vector<float>(12, float(k)));
    Check(cache.Find(1) != nullptr, "cache hit");
    cache.Store(4, std::vector<float>(12, 4.0f));
    Check(cache.Size() == 3 && cache.Find(2) == nullptr && cache.Find(1) != nullptr, "least recently used entry is evicted", double(cache.Size()));

    // CHR-2: clothing fit. Garment vertices bound to body vertices 2 and 3 (the top edge), standing off by 0.1 in -y.
    ClothingProxy proxy;
    proxy.vertices.push_back({ { 2, 3, 0 }, { 0.5f, 0.5f, 0.0f }, { 0.0f, -0.1f, 0.0f } });
    proxy.vertices.push_back({ { 0, 1, 2 }, { 1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f } });
    proxy.scale[1] = { 0, 1, 0 };
    proxy.scale[2] = { 0, 2, 2 };
    Check(ValidateProxy(proxy, 4) == 0, "proxy validates");
    auto fitted = FitProxy(proxy, kRest, kRest, 4);
    Check(std::abs(fitted[0] - 0.5f) < 1e-6f && std::abs(fitted[1] + 0.1f) < 1e-6f && std::abs(fitted[2] - 2.0f) < 1e-6f, "garment sits on the rest body with its standoff", fitted[1]);
    std::vector<float> taller;
    MorphProfile big;
    big.values["height"] = 1.0f;
    catalogue.Apply(big, kRest, 4, taller);
    fitted = FitProxy(proxy, kRest, taller.data(), 4);
    Check(std::abs(fitted[2] - 2.5f) < 1e-6f, "garment follows a taller body", fitted[2]);
    std::vector<float> scaled(12);
    for (int i = 0; i < 12; ++i) scaled[std::size_t(i)] = kRest[i] * 2.0f;
    proxy.scale[1] = { 0, 1, 0 };
    fitted = FitProxy(proxy, kRest, scaled.data(), 4);
    Check(std::abs(fitted[1] + 0.2f) < 1e-6f, "standoff grows with the body so it stays off the skin", fitted[1]);
    ClothingProxy broken = proxy;
    broken.vertices.push_back({ { 9, 0, 0 }, { 1, 0, 0 }, {} });
    broken.vertices.push_back({ { 0, 1, 2 }, { 0.2f, 0.2f, 0.2f }, {} });
    size_t bad = 0;
    FitProxy(broken, kRest, kRest, 4, &bad);
    Check(ValidateProxy(broken, 4) == 2 && bad == 2, "bad bindings are counted and skipped", double(bad));

    // Replicated profile text.
    {
        MorphProfile parsed;
        Check(ParseProfileText("height=0.75,width=0.2", parsed) && parsed.values.size() == 2 && std::abs(parsed.values["height"] - 0.75f) < 1e-6f, "profile text parses");
        Check(FormatProfileText(parsed) == "height=0.75,width=0.2", "profile text round-trips", 0.0);
        MorphProfile untouched;
        untouched.values["keep"] = 1.0f;
        Check(!ParseProfileText("height=abc", untouched) && !ParseProfileText("bad id=1", untouched) && !ParseProfileText("height=nan", untouched)
                  && !ParseProfileText(std::string(9000, 'a'), untouched) && untouched.values.size() == 1, "malformed profile text is refused and changes nothing");
        std::string many;
        for (int i = 0; i < 300; ++i) many += "m" + std::to_string(i) + "=1,";
        Check(!ParseProfileText(many, untouched), "more than 256 entries are refused");
    }

    // Catalogue and proxy documents.
    {
        const auto json = juce::JSON::parse(R"({"part":"body","targets":[{"id":"taller","index":[2,3],"delta":[0,0,0.5,0,0,0.5]}],
            "modifiers":[{"id":"height","min":0,"neutral":0.5,"max":1,"positive":"taller"}],
            "landmarks":[{"joint":"head","vertices":[2,3]}]})");
        MorphCatalogue loaded;
        juce::String error;
        Check(ParseMorphCatalogue(json, loaded, error) && loaded.Part() == "body" && loaded.TargetCount() == 1 && loaded.Landmarks().size() == 1, "catalogue document parses");
        MorphCatalogue refused;
        Check(!ParseMorphCatalogue(juce::JSON::parse(R"({"part":"body","targets":[{"id":"t","index":[1,2],"delta":[0]}],"modifiers":[]})"), refused, error) && error.isNotEmpty(), "catalogue with a short delta array is refused", 0.0);
        Check(!ParseMorphCatalogue(juce::JSON::parse(R"({"targets":[],"modifiers":[]})"), refused, error), "catalogue without a part is refused");
        Check(!ParseMorphCatalogue(juce::JSON::parse(R"({"part":"body","targets":[{"id":"t","index":[-1],"delta":[0,0,0]}],"modifiers":[]})"), refused, error), "negative vertex index is refused");

        // A garment of two triangles' worth of cloth bound to body vertices 2 and 3, standing off by 0.1 in -y.
        const auto proxyJson = juce::JSON::parse(R"({"body":"body","vertices":[
            {"bind":[2,3,0],"weights":[0.5,0.5,0],"offset":[0,-0.1,0],"uv":[0,0]},
            {"bind":[2,3,0],"weights":[1,0,0],"offset":[0,-0.1,0],"uv":[1,0]},
            {"bind":[0,2,3],"weights":[1,0,0],"offset":[0,-0.1,0],"uv":[0,1]}],"indices":[0,1,2]})");
        ProxyGarmentDocument document;
        Check(ParseProxyGarment(proxyJson, document, error) && document.proxy.vertices.size() == 3 && document.indices.size() == 3, "proxy garment document parses");
        Check(!ParseProxyGarment(juce::JSON::parse(R"({"body":"body","vertices":[{"bind":[0,1,2],"weights":[1,0,0]}],"indices":[0,1,5]})"), document, error), "proxy index beyond the vertices is refused");
        Check(!ParseProxyGarment(juce::JSON::parse(R"({"vertices":[],"indices":[]})"), document, error), "proxy without a body is refused");

        ParseProxyGarment(proxyJson, document, error);
        std::vector<ce::Vertex> body(4);
        for (int i = 0; i < 4; ++i) {
            for (int k = 0; k < 3; ++k) body[std::size_t(i)].position[k] = kRest[i * 3 + k];
            body[std::size_t(i)].boneIndices[0] = float(i < 2 ? 1 : 2);
            body[std::size_t(i)].boneWeights[0] = 1.0f;
        }
        std::vector<ce::Vertex> grown = body;
        grown[2].position[2] = 2.5f;
        grown[3].position[2] = 2.5f;
        std::vector<ce::Vertex> cloth;
        std::vector<unsigned int> clothIndices;
        Check(BuildProxyGarmentSurface(document, body, grown, 2.0f, cloth, clothIndices, error) && cloth.size() == 3 && clothIndices.size() == 3, "proxy garment is built on the body");
        Check(std::abs(cloth[0].position[2] - 2.5f) < 1e-6f && std::abs(cloth[0].position[1] + 0.1f) < 1e-6f, "garment follows the morphed body with its standoff", cloth[0].position[2]);
        Check(std::abs(cloth[1].uv[0] - 2.0f) < 1e-6f, "uvScale multiplies the garment UVs", cloth[1].uv[0]);
        Check(cloth[0].boneIndices[0] == 2.0f && std::abs(cloth[0].boneWeights[0] - 1.0f) < 1e-6f, "bone weights come from the bound body vertices", cloth[0].boneIndices[0]);
        Check(std::abs(std::sqrt(cloth[0].normal[0] * cloth[0].normal[0] + cloth[0].normal[1] * cloth[0].normal[1] + cloth[0].normal[2] * cloth[0].normal[2]) - 1.0f) < 1e-4f, "garment normals are recomputed", 0.0);
        std::vector<ce::Vertex> short_body(2);
        Check(!BuildProxyGarmentSurface(document, short_body, short_body, 1.0f, cloth, clothIndices, error), "a proxy that does not fit the body is refused");
    }

    // Bounded memory: many appearances through a bounded cache and many fits do not grow the process.
    {
        MorphMeshCache bounded(8);
        std::vector<float> scratch;
        MorphProfile prof;
        for (int i = 0; i < 2000; ++i) { prof.values["height"] = float(i % 10) / 10.0f; catalogue.Apply(prof, kRest, 4, scratch); bounded.Store(catalogue.ProfileKey(prof) + std::uint64_t(i), scratch); }
        const auto before = WorkingSetBytes();
        for (int i = 0; i < 200000; ++i) {
            prof.values["height"] = float(i % 10) / 10.0f;
            prof.values["width"] = float(i % 7) / 7.0f;
            catalogue.Apply(prof, kRest, 4, scratch);
            bounded.Store(catalogue.ProfileKey(prof) + std::uint64_t(i), scratch);
            (void)FitProxy(proxy, kRest, scratch.data(), 4);
        }
        const auto after = WorkingSetBytes();
        const double growth = (double(after) - double(before)) / (1024.0 * 1024.0);
        Check(bounded.Size() <= 8, "cache never exceeds its capacity", double(bounded.Size()));
        Check(before == 0 || growth < 8.0, "200000 morph + cache + fit cycles grow the working set by under 8 MB", growth);
    }

    std::printf("%s: %d failure(s)\n", failures == 0 ? "OK" : "FAILED", failures);
    return failures == 0 ? 0 : 1;
}
