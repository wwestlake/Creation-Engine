#include "engine/instancing.h"

#include <chrono>
#include <cstdio>
#include <iostream>
#include <set>

namespace
{
using namespace ce::engine;
int failures = 0;
void expect(bool ok, const char* what) { if (!ok) { std::cerr << "FAIL: " << what << '\n'; ++failures; } }

InstanceCandidate Make(const void* mesh, const void* material, std::uint32_t tint = 0, bool eligible = true)
{
    InstanceCandidate c;
    c.key = {mesh, material, tint};
    c.eligible = eligible;
    return c;
}
} // namespace

int main()
{
    int meshA = 0, meshB = 0, meshC = 0, materialX = 0, materialY = 0;

    // Equal objects share one draw, drawn where the first of them was; the rest keep their order.
    {
        const std::vector<InstanceCandidate> candidates{Make(&meshA, &materialX), Make(&meshB, &materialX), Make(&meshA, &materialX), Make(&meshC, &materialY), Make(&meshA, &materialX)};
        const auto batches = BuildInstanceBatches(candidates);
        expect(batches.size() == 3, "five objects of three kinds draw in three batches");
        expect(batches[0].instanced && batches[0].members == std::vector<std::uint32_t>({0, 2, 4}), "the repeated mesh is one instanced batch at its first position");
        expect(!batches[1].instanced && batches[1].members == std::vector<std::uint32_t>({1}), "a one-off stays an ordinary draw");
        expect(!batches[2].instanced && batches[2].members == std::vector<std::uint32_t>({3}), "in order");
    }
    // What differs does not share: material, tint, and anything that needs per-object state.
    {
        const std::vector<InstanceCandidate> candidates{Make(&meshA, &materialX), Make(&meshA, &materialY), Make(&meshA, &materialX, 0xFF0000), Make(&meshA, &materialX, 0, false), Make(&meshA, &materialX, 0, false)};
        const auto batches = BuildInstanceBatches(candidates);
        expect(batches.size() == 5, "a different material, a different tint, or ineligible objects never join a batch");
        for (const auto& batch : batches) expect(!batch.instanced, "none of them is instanced");
    }
    // Every candidate is drawn exactly once.
    {
        std::vector<InstanceCandidate> candidates;
        const void* meshes[3] = {&meshA, &meshB, &meshC};
        for (int i = 0; i < 1000; ++i) candidates.push_back(Make(meshes[i % 3], i % 7 == 0 ? &materialY : &materialX, static_cast<std::uint32_t>(i % 5), i % 11 != 0));
        const auto batches = BuildInstanceBatches(candidates);
        std::multiset<std::uint32_t> seen;
        for (const auto& batch : batches) for (const auto m : batch.members) seen.insert(m);
        bool each = seen.size() == candidates.size();
        for (std::uint32_t i = 0; i < candidates.size(); ++i) each = each && seen.count(i) == 1;
        expect(each, "every object is drawn once, in exactly one batch");
        const auto pair = BuildInstanceBatches(candidates, 1);
        expect(pair.size() == batches.size(), "a minimum below two is two");
    }

    // The measurement: a scene of repeated objects. 20,000 trees of 4 kinds, 5,000 rocks of 3, 500 one-offs.
    {
        int treeMeshes[4], rockMeshes[3], oneOffs[500], material = 0, rockMaterial = 0;
        std::vector<InstanceCandidate> candidates;
        for (int i = 0; i < 20000; ++i) candidates.push_back(Make(&treeMeshes[i % 4], &material));
        for (int i = 0; i < 5000; ++i) candidates.push_back(Make(&rockMeshes[i % 3], &rockMaterial));
        for (int i = 0; i < 500; ++i) candidates.push_back(Make(&oneOffs[i], &material));
        const auto start = std::chrono::steady_clock::now();
        std::vector<InstanceBatch> batches;
        const int repeats = 20;
        for (int r = 0; r < repeats; ++r) batches = BuildInstanceBatches(candidates);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() / repeats;
        std::size_t instanced = 0, objects = 0;
        for (const auto& batch : batches) if (batch.instanced) { ++instanced; objects += batch.members.size(); }
        std::printf("instancing: %zu objects draw in %zu calls instead of %zu (%zu instanced draws standing for %zu objects); grouping takes %.2f ms (Debug)\n",
                    candidates.size(), batches.size(), candidates.size(), instanced, objects, ms);
        expect(batches.size() == 4 + 3 + 500, "25,500 objects need 507 draws");
        expect(instanced == 7 && objects == 25000, "seven instanced batches hold the 25,000 repeated objects");
    }

    if (failures == 0) std::printf("Instancing: grouping verified.\n");
    return failures == 0 ? 0 : 1;
}
