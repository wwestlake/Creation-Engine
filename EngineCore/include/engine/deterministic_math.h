#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

// Deterministic numerics for the shared runtime. A game that must generate the same terrain, the same random numbers and the
// same hash on the Editor, the Player and the Server cannot lean on the platform: libm's sin/exp/pow differ between
// libraries and versions, and FRust integers are signed with no wide multiply or logical shift.
//
// Everything here uses only IEEE-754 operations whose results are fixed (+ - * / sqrt, exact scaling) and integer arithmetic,
// with fixed algorithms and constants, so a given input produces the same bits on every build. Accuracy is a few ulps for the
// functions in the stated ranges, not correct rounding. The routines are compiled with floating-point contraction off.
//
// Unsigned 64-bit values travel through FRust as i64 with the same bit pattern.
namespace ce::engine::dm
{
// Integers.
std::uint64_t MulHighU64(std::uint64_t a, std::uint64_t b) noexcept;   // high 64 bits of the 128-bit product
std::int64_t MulHighI64(std::int64_t a, std::int64_t b) noexcept;
std::uint64_t ShiftRightLogical(std::uint64_t value, std::int64_t bits) noexcept; // bits outside 0..63 give 0
std::uint64_t RotateLeft(std::uint64_t value, std::int64_t bits) noexcept;        // bits taken modulo 64
std::uint64_t RotateRight(std::uint64_t value, std::int64_t bits) noexcept;
std::uint64_t DivideU64(std::uint64_t a, std::uint64_t b) noexcept;    // 0 when b is 0
std::uint64_t RemainderU64(std::uint64_t a, std::uint64_t b) noexcept; // a when b is 0
std::int64_t CompareU64(std::uint64_t a, std::uint64_t b) noexcept;    // -1, 0, 1
std::int64_t PopCount(std::uint64_t value) noexcept;
std::int64_t LeadingZeros(std::uint64_t value) noexcept;   // 64 for 0
std::int64_t TrailingZeros(std::uint64_t value) noexcept;  // 64 for 0

// Hashing: a 64-bit finalizer (SplitMix64) with full avalanche, and FNV-1a-then-finalize over UTF-8 text.
std::uint64_t Hash64(std::uint64_t value) noexcept;
std::uint64_t HashCombine(std::uint64_t seed, std::uint64_t value) noexcept;
std::uint64_t HashText(std::string_view text) noexcept;
std::uint64_t HashCoordinates(std::uint64_t seed, std::int64_t x, std::int64_t y, std::int64_t z) noexcept;

// Counter-based random numbers: a pure function of (seed, counter), so any value can be produced independently, in any order,
// on any thread. Unit values are in [0, 1) with 53 bits.
std::uint64_t Random(std::uint64_t seed, std::uint64_t counter) noexcept;
double RandomUnit(std::uint64_t seed, std::uint64_t counter) noexcept;

// Floating point. Inputs that are not finite follow IEEE conventions (NaN in, NaN out).
double Sqrt(double x) noexcept;
double Floor(double x) noexcept;
double Ceil(double x) noexcept;
double Sin(double x) noexcept;   // |x| up to 1e6 at full accuracy; larger arguments stay deterministic but lose accuracy
double Cos(double x) noexcept;
double Atan(double x) noexcept;
double Atan2(double y, double x) noexcept;
double Exp(double x) noexcept;
double Log(double x) noexcept;   // natural logarithm; -inf at 0, NaN below 0
double Pow(double x, double y) noexcept;

// Smooth gradient noise on a 3D lattice in [-1, 1]: lattice gradients come from Hash64, so the field is identical everywhere.
double Noise3(std::uint64_t seed, double x, double y, double z) noexcept;
} // namespace ce::engine::dm

namespace ce::engine::dm
{
// The functions above as FRust host functions (engine_math_*), for any host that embeds FRust. Each entry is a plain function
// pointer with the FRust calling convention: i64 for integers and unsigned bit patterns, f64 for floating point, a C string
// for text. The same table registers in the editor, the Player and the Server, so scripts see one set of numerics.
struct HostFunction {
    const char* name;
    void* function;
};
const HostFunction* HostFunctions(std::size_t& count) noexcept;
} // namespace ce::engine::dm
