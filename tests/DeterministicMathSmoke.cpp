#include "creation/frust/PluginRuntime.h"
#include "engine/deterministic_math.h"

#include <bit>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <set>
#include <string>

using namespace ce::engine::dm;

namespace
{
int failures = 0;
void expect(bool ok, const char* what) { if (!ok) { std::cerr << "FAIL: " << what << '\n'; ++failures; } }
} // namespace

int main()
{
    // Integers.
    expect(MulHighU64(~0ull, ~0ull) == 0xFFFFFFFFFFFFFFFEull, "wide multiply of the largest values");
    expect(MulHighU64(1ull << 63, 4) == 2, "wide multiply carries");
    expect(MulHighI64(-1, -1) == 0 && MulHighI64(-1, 1) == -1 && MulHighI64(INT64_MIN, 2) == -1, "signed wide multiply");
    expect(ShiftRightLogical(~0ull, 60) == 15 && ShiftRightLogical(1, 64) == 0, "logical shift");
    expect(RotateLeft(1, 65) == 2 && RotateRight(1, 1) == (1ull << 63), "rotate");
    expect(DivideU64(~0ull, 10) == 1844674407370955161ull && DivideU64(5, 0) == 0 && RemainderU64(~0ull, 10) == 5, "unsigned divide");
    expect(CompareU64(~0ull, 1) == 1 && CompareU64(1, 1) == 0 && CompareU64(0, ~0ull) == -1, "unsigned compare");
    expect(PopCount(0xF0F0) == 8 && LeadingZeros(1) == 63 && TrailingZeros(8) == 3 && LeadingZeros(0) == 64, "bit counts");

    // Pinned values: these bits are the contract. A change here changes every generated world.
    expect(Hash64(0) == 0xE220A8397B1DCDAFull, "Hash64(0) is the first SplitMix64 output");
    expect(Hash64(12345) == 0x22118258A9D111A0ull && Random(7, 42) == 0x93936D38317F7489ull && HashText("djehuti") == 0x28B1F570CA6826DAull,
           "hash, random and text-hash values are pinned");
    expect(std::bit_cast<std::uint64_t>(Sin(1.25)) == 0x3FEE5E14FE11418Cull && std::bit_cast<std::uint64_t>(Exp(2.5)) == 0x40285D6FD931E0BBull
           && std::bit_cast<std::uint64_t>(Noise3(99, 1.3, 2.7, 3.1)) == 0xBFD275176BEC7C6Dull, "floating-point results are pinned bit for bit");
    expect(HashText("djehuti") != HashText("Djehuti"), "text hash is case sensitive");
    expect(Random(7, 42) == Random(7, 42) && Random(7, 42) != Random(7, 43) && Random(7, 42) != Random(8, 42), "counter RNG is a pure function");
    expect(HashCoordinates(1, 2, 3, 4) != HashCoordinates(1, 4, 3, 2), "coordinate hash is not symmetric");

    // Statistical sanity of the generator.
    double sum = 0.0;
    bool inRange = true;
    for (std::uint64_t i = 0; i < 100000; ++i) {
        const double u = RandomUnit(1234, i);
        inRange = inRange && u >= 0.0 && u < 1.0;
        sum += u;
    }
    expect(inRange && std::fabs(sum / 100000.0 - 0.5) < 0.005, "unit random values are uniform enough");
    int flipped = 0;
    for (int bit = 0; bit < 64; ++bit) flipped += static_cast<int>(PopCount(Hash64(1000) ^ Hash64(1000 ^ (1ull << bit))));
    expect(std::fabs(flipped / 64.0 - 32.0) < 3.0, "the hash avalanches: one flipped input bit flips half the output bits");

    // Floating point against the platform library, within a few ulps.
    double worstSin = 0, worstCos = 0, worstAtan = 0, worstExp = 0, worstLog = 0, worstPow = 0, worstAtan2 = 0;
    for (int i = -4000; i <= 4000; ++i) {
        const double x = i * 0.0173;
        worstSin = std::fmax(worstSin, std::fabs(Sin(x) - std::sin(x)));
        worstCos = std::fmax(worstCos, std::fabs(Cos(x) - std::cos(x)));
        worstAtan = std::fmax(worstAtan, std::fabs(Atan(x) - std::atan(x)));
        worstExp = std::fmax(worstExp, std::fabs(Exp(x * 0.1) - std::exp(x * 0.1)) / std::exp(x * 0.1));
        if (x > 0) {
            worstLog = std::fmax(worstLog, std::fabs(Log(x) - std::log(x)));
            worstPow = std::fmax(worstPow, std::fabs(Pow(x, 1.7) - std::pow(x, 1.7)) / std::pow(x, 1.7));
        }
        worstAtan2 = std::fmax(worstAtan2, std::fabs(Atan2(x, 1.3 - x) - std::atan2(x, 1.3 - x)));
    }
    std::cout << "worst errors: sin " << worstSin << " cos " << worstCos << " atan " << worstAtan << " atan2 " << worstAtan2
              << " exp " << worstExp << " log " << worstLog << " pow " << worstPow << '\n';
    expect(worstSin < 1e-14 && worstCos < 1e-14, "sin and cos agree with libm");
    expect(worstAtan < 1e-14 && worstAtan2 < 1e-14, "atan and atan2 agree with libm");
    expect(worstExp < 1e-14 && worstLog < 1e-14 && worstPow < 1e-12, "exp, log and pow agree with libm");
    expect(Sin(0) == 0 && Cos(0) == 1 && Exp(0) == 1 && Log(1) == 0 && Pow(2, 10) > 1023.999999 && Pow(2, 10) < 1024.000001, "exact points");
    expect(std::isnan(Log(-1)) && std::isinf(Log(0)) && std::isnan(Sin(INFINITY)) && Exp(1000) == INFINITY && Exp(-1000) == 0, "edge cases");
    expect(Pow(-2, 3) < -7.999999 && Pow(-2, 3) > -8.000001 && std::isnan(Pow(-2, 0.5)), "pow of negative bases");

    // Noise: bounded, smooth, zero on the lattice, seed-dependent.
    double noiseMin = 1, noiseMax = -1, worstStep = 0, previous = Noise3(5, 0.0, 0.31, 0.77);
    for (int i = 1; i <= 20000; ++i) {
        const double n = Noise3(5, i * 0.01, 0.31, 0.77);
        noiseMin = std::fmin(noiseMin, n); noiseMax = std::fmax(noiseMax, n);
        worstStep = std::fmax(worstStep, std::fabs(n - previous));
        previous = n;
    }
    expect(noiseMin >= -1.0 && noiseMax <= 1.0 && noiseMax - noiseMin > 0.6, "noise is bounded and varies");
    expect(worstStep < 0.1, "noise is continuous");
    expect(Noise3(5, 3.0, 4.0, 5.0) == 0.0 && Noise3(5, 0.4, 0.4, 0.4) != Noise3(6, 0.4, 0.4, 0.4), "noise lattice and seed");

    // The same functions from FRust.
    creation::frust::PluginRuntime runtime("creation-engine");
    std::size_t count = 0;
    const auto* table = HostFunctions(count);
    std::set<std::string> names;
    for (std::size_t i = 0; i < count; ++i) { runtime.registerHostFunction(table[i].name, table[i].function); names.insert(table[i].name); }
    expect(names.size() == count && count >= 28, "every host function has a distinct name");
    std::string error;
    if (!runtime.load(CE_DETERMINISTIC_MATH_PLUGIN, error)) { std::cerr << "load failed: " << error << '\n'; return 1; }
    const auto integer = [&](const char* name) {
        const auto fn = reinterpret_cast<std::int64_t (*)()>(runtime.getFunction(name));
        if (!fn) { std::cerr << "missing " << name << '\n'; ++failures; return std::int64_t{0}; }
        return fn();
    };
    const auto real = [&](const char* name) {
        const auto fn = reinterpret_cast<double (*)()>(runtime.getFunction(name));
        if (!fn) { std::cerr << "missing " << name << '\n'; ++failures; return 0.0; }
        return fn();
    };
    expect(static_cast<std::uint64_t>(integer("wide_multiply")) == 0xFFFFFFFFFFFFFFFEull, "FRust wide multiply");
    expect(integer("logical_shift") == 15 && integer("rotate") == 2, "FRust logical shift and rotate");
    expect(static_cast<std::uint64_t>(integer("unsigned_divide")) == 1844674407370955161ull && integer("unsigned_compare") == 1, "FRust unsigned divide and compare");
    expect(static_cast<std::uint64_t>(integer("hash_of_number")) == Hash64(12345), "FRust hash matches the engine's");
    expect(static_cast<std::uint64_t>(integer("hash_of_text")) == HashText("djehuti"), "FRust text hash");
    expect(static_cast<std::uint64_t>(integer("random_value")) == Random(7, 42) && real("random_unit") == RandomUnit(7, 42), "FRust random numbers");
    expect(std::bit_cast<std::uint64_t>(real("sine")) == std::bit_cast<std::uint64_t>(Sin(1.25))
           && std::bit_cast<std::uint64_t>(real("exponent")) == std::bit_cast<std::uint64_t>(Exp(2.5)), "FRust floating point is bit-identical");
    expect(real("power") > 1.41421356 && real("power") < 1.41421357, "FRust pow");
    expect(std::bit_cast<std::uint64_t>(real("noise")) == std::bit_cast<std::uint64_t>(Noise3(99, 1.3, 2.7, 3.1)), "FRust noise is bit-identical");

    if (failures == 0) std::cout << "Deterministic numerics verified, including from FRust.\n";
    return failures == 0 ? 0 : 1;
}
