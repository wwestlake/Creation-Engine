#include "engine/deterministic_math.h"

#include <bit>
#include <cmath>
#include <limits>

// Contraction would fuse a*b+c into an fma on some targets and change bits. Keep every operation rounded on its own.
#if defined(_MSC_VER)
#pragma float_control(precise, on, push)
#pragma fp_contract(off)
#elif defined(__clang__)
#pragma clang fp contract(off)
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif

namespace ce::engine::dm
{
namespace
{
constexpr double nan = std::numeric_limits<double>::quiet_NaN();
constexpr double inf = std::numeric_limits<double>::infinity();
constexpr double pi = 3.14159265358979323846;
constexpr double halfPi = 1.57079632679489655800;

// Fixed-algorithm kernels after the public-domain fdlibm routines.
double KernelSin(double x) noexcept
{
    constexpr double S1 = -1.66666666666666324348e-01, S2 = 8.33333333332248946124e-03, S3 = -1.98412698298579493134e-04,
                     S4 = 2.75573137070700676789e-06, S5 = -2.50507602534068634195e-08, S6 = 1.58969099521155010221e-10;
    const double z = x * x, v = z * x;
    const double r = S2 + z * (S3 + z * (S4 + z * (S5 + z * S6)));
    return x + v * (S1 + z * r);
}

double KernelCos(double x) noexcept
{
    constexpr double C1 = 4.16666666666666019037e-02, C2 = -1.38888888888741095749e-03, C3 = 2.48015872894767294178e-05,
                     C4 = -2.75573143513906633035e-07, C5 = 2.08757232129817482790e-09, C6 = -1.13596475577881948265e-11;
    const double z = x * x;
    const double r = z * (C1 + z * (C2 + z * (C3 + z * (C4 + z * (C5 + z * C6)))));
    const double hz = 0.5 * z, w = 1.0 - hz;
    return w + (((1.0 - w) - hz) + (z * r));
}

// Reduces x to r in about [-pi/4, pi/4] and returns the quadrant (x = n*pi/2 + r).
double ReduceHalfPi(double x, std::int64_t& quadrant) noexcept
{
    constexpr double invHalfPi = 6.36619772367581382433e-01;
    constexpr double p1 = 1.57079632673412561417e+00, p2 = 6.07710050630396597660e-11, p3 = 2.02226624871116645580e-21,
                     p3t = 8.47842766036889956997e-32;
    const double n = Floor(x * invHalfPi + 0.5);
    quadrant = static_cast<std::int64_t>(std::fmod(n, 4.0));
    if (quadrant < 0) quadrant += 4;
    return (((x - n * p1) - n * p2) - n * p3) - n * p3t;
}

double Poly(double r, std::int64_t quadrant, bool sine) noexcept
{
    // sin(x) uses quadrant q, cos(x) is sin shifted by one quadrant.
    const std::int64_t q = (quadrant + (sine ? 0 : 1)) & 3;
    switch (q) {
    case 0: return KernelSin(r);
    case 1: return KernelCos(r);
    case 2: return -KernelSin(r);
    default: return -KernelCos(r);
    }
}

double Fade(double t) noexcept { return t * t * t * (t * (t * 6.0 - 15.0) + 10.0); }
double Lerp(double a, double b, double t) noexcept { return a + t * (b - a); }

double Gradient(std::uint64_t seed, std::int64_t ix, std::int64_t iy, std::int64_t iz, double dx, double dy, double dz) noexcept
{
    // The twelve edge directions of a cube, picked by hash: no table lookups of floats, so nothing to differ.
    switch (HashCoordinates(seed, ix, iy, iz) % 12) {
    case 0: return dx + dy;
    case 1: return -dx + dy;
    case 2: return dx - dy;
    case 3: return -dx - dy;
    case 4: return dx + dz;
    case 5: return -dx + dz;
    case 6: return dx - dz;
    case 7: return -dx - dz;
    case 8: return dy + dz;
    case 9: return -dy + dz;
    case 10: return dy - dz;
    default: return -dy - dz;
    }
}
} // namespace

std::uint64_t MulHighU64(std::uint64_t a, std::uint64_t b) noexcept
{
    const std::uint64_t aLow = a & 0xFFFFFFFFull, aHigh = a >> 32, bLow = b & 0xFFFFFFFFull, bHigh = b >> 32;
    const std::uint64_t lowLow = aLow * bLow, highLow = aHigh * bLow, lowHigh = aLow * bHigh, highHigh = aHigh * bHigh;
    const std::uint64_t middle = (lowLow >> 32) + (highLow & 0xFFFFFFFFull) + lowHigh;
    return highHigh + (highLow >> 32) + (middle >> 32);
}

std::int64_t MulHighI64(std::int64_t a, std::int64_t b) noexcept
{
    auto high = MulHighU64(static_cast<std::uint64_t>(a), static_cast<std::uint64_t>(b));
    if (a < 0) high -= static_cast<std::uint64_t>(b);
    if (b < 0) high -= static_cast<std::uint64_t>(a);
    return static_cast<std::int64_t>(high);
}

std::uint64_t ShiftRightLogical(std::uint64_t value, std::int64_t bits) noexcept
{
    return bits < 0 || bits > 63 ? 0 : value >> bits;
}
std::uint64_t RotateLeft(std::uint64_t value, std::int64_t bits) noexcept
{
    return std::rotl(value, static_cast<int>(bits & 63));
}
std::uint64_t RotateRight(std::uint64_t value, std::int64_t bits) noexcept
{
    return std::rotr(value, static_cast<int>(bits & 63));
}
std::uint64_t DivideU64(std::uint64_t a, std::uint64_t b) noexcept { return b == 0 ? 0 : a / b; }
std::uint64_t RemainderU64(std::uint64_t a, std::uint64_t b) noexcept { return b == 0 ? a : a % b; }
std::int64_t CompareU64(std::uint64_t a, std::uint64_t b) noexcept { return a < b ? -1 : a > b ? 1 : 0; }
std::int64_t PopCount(std::uint64_t value) noexcept { return std::popcount(value); }
std::int64_t LeadingZeros(std::uint64_t value) noexcept { return std::countl_zero(value); }
std::int64_t TrailingZeros(std::uint64_t value) noexcept { return std::countr_zero(value); }

std::uint64_t Hash64(std::uint64_t value) noexcept
{
    std::uint64_t z = value + 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

std::uint64_t HashCombine(std::uint64_t seed, std::uint64_t value) noexcept
{
    return Hash64(seed ^ (Hash64(value) + 0x9E3779B97F4A7C15ull + (seed << 6) + (seed >> 2)));
}

std::uint64_t HashText(std::string_view text) noexcept
{
    std::uint64_t hash = 0xCBF29CE484222325ull;
    for (const char c : text) {
        hash ^= static_cast<unsigned char>(c);
        hash *= 0x100000001B3ull;
    }
    return Hash64(hash);
}

std::uint64_t HashCoordinates(std::uint64_t seed, std::int64_t x, std::int64_t y, std::int64_t z) noexcept
{
    return HashCombine(HashCombine(HashCombine(Hash64(seed), static_cast<std::uint64_t>(x)), static_cast<std::uint64_t>(y)),
                       static_cast<std::uint64_t>(z));
}

std::uint64_t Random(std::uint64_t seed, std::uint64_t counter) noexcept
{
    return Hash64(Hash64(seed ^ 0xD1B54A32D192ED03ull) + counter * 0x9E3779B97F4A7C15ull);
}

double RandomUnit(std::uint64_t seed, std::uint64_t counter) noexcept
{
    return static_cast<double>(Random(seed, counter) >> 11) * 0x1.0p-53;
}

double Sqrt(double x) noexcept { return std::sqrt(x); }
double Floor(double x) noexcept { return std::floor(x); }
double Ceil(double x) noexcept { return std::ceil(x); }

double Sin(double x) noexcept
{
    if (!std::isfinite(x)) return nan;
    std::int64_t quadrant = 0;
    const double reduced = ReduceHalfPi(x, quadrant);
    return Poly(reduced, quadrant, true);
}

double Cos(double x) noexcept
{
    if (!std::isfinite(x)) return nan;
    std::int64_t quadrant = 0;
    const double reduced = ReduceHalfPi(x, quadrant);
    return Poly(reduced, quadrant, false);
}

double Atan(double x) noexcept
{
    constexpr double atanHigh[] = {4.63647609000806093515e-01, 7.85398163397448278999e-01, 9.82793723247329054082e-01, 1.57079632679489655800e+00};
    constexpr double atanLow[] = {2.26987774529616870924e-17, 3.06161699786838301793e-17, 1.39033110312309984516e-17, 6.12323399573676603587e-17};
    constexpr double a[] = {3.33333333333329318027e-01, -1.99999999998764832476e-01, 1.42857142725034663711e-01, -1.11111104054623557880e-01,
                            9.09088713343650656196e-02, -7.69187620504482999495e-02, 6.66107313738753120669e-02, -5.83357013379057348645e-02,
                            4.97687799461593236017e-02, -3.65315727442169155270e-02, 1.62858201153657823623e-02};
    if (std::isnan(x)) return nan;
    const bool negative = x < 0.0;
    double ax = negative ? -x : x;
    if (ax >= 0x1.0p66) return negative ? -(atanHigh[3] + atanLow[3]) : atanHigh[3] + atanLow[3];
    int id = -1;
    if (ax >= 0.4375) {
        if (ax < 1.1875) {
            if (ax < 0.6875) { id = 0; ax = (2.0 * ax - 1.0) / (2.0 + ax); }
            else { id = 1; ax = (ax - 1.0) / (ax + 1.0); }
        } else if (ax < 2.4375) {
            id = 2; ax = (ax - 1.5) / (1.0 + 1.5 * ax);
        } else {
            id = 3; ax = -1.0 / ax;
        }
    }
    const double z = ax * ax, w = z * z;
    const double s1 = z * (a[0] + w * (a[2] + w * (a[4] + w * (a[6] + w * (a[8] + w * a[10])))));
    const double s2 = w * (a[1] + w * (a[3] + w * (a[5] + w * (a[7] + w * a[9]))));
    double result;
    if (id < 0) result = ax - ax * (s1 + s2);
    else result = atanHigh[id] - ((ax * (s1 + s2) - atanLow[id]) - ax);
    return negative ? -result : result;
}

double Atan2(double y, double x) noexcept
{
    if (std::isnan(x) || std::isnan(y)) return nan;
    if (x == 0.0) return y > 0.0 ? halfPi : y < 0.0 ? -halfPi : 0.0;
    if (y == 0.0) return std::signbit(x) ? (std::signbit(y) ? -pi : pi) : y;
    if (std::isinf(x) || std::isinf(y)) {
        if (std::isinf(x) && std::isinf(y)) return (x > 0.0 ? 0.25 : 0.75) * pi * (y > 0.0 ? 1.0 : -1.0);
        return std::isinf(x) ? (x > 0.0 ? 0.0 : (y > 0.0 ? pi : -pi)) : (y > 0.0 ? halfPi : -halfPi);
    }
    const double a = Atan(y / x);
    if (x > 0.0) return a;
    return y >= 0.0 ? a + pi : a - pi;
}

double Exp(double x) noexcept
{
    constexpr double ln2Hi = 6.93147180369123816490e-01, ln2Lo = 1.90821492927058770002e-10, log2e = 1.44269504088896338700e+00;
    constexpr double P1 = 1.66666666666666019037e-01, P2 = -2.77777777770155933842e-03, P3 = 6.61375632143793436117e-05,
                     P4 = -1.65339022054652515390e-06, P5 = 4.13813679705723846039e-08;
    if (std::isnan(x)) return nan;
    if (x > 709.782712893384) return inf;
    if (x < -745.133219101941) return 0.0;
    const double k = Floor(x * log2e + 0.5);
    const double r = (x - k * ln2Hi) - k * ln2Lo;
    const double t = r * r;
    const double c = r - t * (P1 + t * (P2 + t * (P3 + t * (P4 + t * P5))));
    const double y = 1.0 - ((r * c) / (c - 2.0) - r);
    return std::ldexp(y, static_cast<int>(k));
}

double Log(double x) noexcept
{
    constexpr double ln2Hi = 6.93147180369123816490e-01, ln2Lo = 1.90821492927058770002e-10;
    constexpr double Lg1 = 6.666666666666735130e-01, Lg2 = 3.999999999940941908e-01, Lg3 = 2.857142874366239149e-01,
                     Lg4 = 2.222219843214978396e-01, Lg5 = 1.818357216161805012e-01, Lg6 = 1.531383769920937332e-01,
                     Lg7 = 1.479819860511658591e-01;
    if (std::isnan(x) || x < 0.0) return nan;
    if (x == 0.0) return -inf;
    if (std::isinf(x)) return inf;
    int exponent = 0;
    double m = std::frexp(x, &exponent); // x = m * 2^exponent with m in [0.5, 1)
    if (m < 0.70710678118654752440) { m *= 2.0; --exponent; }
    const double f = m - 1.0, k = static_cast<double>(exponent);
    const double s = f / (2.0 + f), z = s * s, w = z * z;
    const double t1 = w * (Lg2 + w * (Lg4 + w * Lg6));
    const double t2 = z * (Lg1 + w * (Lg3 + w * (Lg5 + w * Lg7)));
    const double R = t2 + t1, hfsq = 0.5 * f * f;
    return k * ln2Hi - ((hfsq - (s * (hfsq + R) + k * ln2Lo)) - f);
}

double Pow(double x, double y) noexcept
{
    if (y == 0.0) return 1.0;
    if (std::isnan(x) || std::isnan(y)) return nan;
    if (x == 0.0) return y > 0.0 ? 0.0 : inf;
    if (x > 0.0) return Exp(y * Log(x));
    if (Floor(y) != y) return nan;
    const bool odd = std::fmod(std::fabs(y), 2.0) == 1.0;
    const double magnitude = Exp(y * Log(-x));
    return odd ? -magnitude : magnitude;
}

double Noise3(std::uint64_t seed, double x, double y, double z) noexcept
{
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return 0.0;
    const double fx = Floor(x), fy = Floor(y), fz = Floor(z);
    const auto ix = static_cast<std::int64_t>(fx), iy = static_cast<std::int64_t>(fy), iz = static_cast<std::int64_t>(fz);
    const double dx = x - fx, dy = y - fy, dz = z - fz;
    const double u = Fade(dx), v = Fade(dy), w = Fade(dz);
    const auto corner = [&](int ox, int oy, int oz) {
        return Gradient(seed, ix + ox, iy + oy, iz + oz, dx - ox, dy - oy, dz - oz);
    };
    const double x00 = Lerp(corner(0, 0, 0), corner(1, 0, 0), u), x10 = Lerp(corner(0, 1, 0), corner(1, 1, 0), u);
    const double x01 = Lerp(corner(0, 0, 1), corner(1, 0, 1), u), x11 = Lerp(corner(0, 1, 1), corner(1, 1, 1), u);
    return Lerp(Lerp(x00, x10, v), Lerp(x01, x11, v), w) * 0.5; // the edge gradients reach |2|, so scale into [-1, 1]
}
} // namespace ce::engine::dm

#if defined(_MSC_VER)
#pragma float_control(pop)
#endif

namespace ce::engine::dm
{
namespace
{
using I = std::int64_t;
using U = std::uint64_t;
U Bits(I v) noexcept { return static_cast<U>(v); }
I Signed(U v) noexcept { return static_cast<I>(v); }

I HostMulHighU(I a, I b) { return Signed(MulHighU64(Bits(a), Bits(b))); }
I HostMulHighI(I a, I b) { return MulHighI64(a, b); }
I HostShiftRight(I a, I n) { return Signed(ShiftRightLogical(Bits(a), n)); }
I HostRotateLeft(I a, I n) { return Signed(RotateLeft(Bits(a), n)); }
I HostRotateRight(I a, I n) { return Signed(RotateRight(Bits(a), n)); }
I HostDivide(I a, I b) { return Signed(DivideU64(Bits(a), Bits(b))); }
I HostRemainder(I a, I b) { return Signed(RemainderU64(Bits(a), Bits(b))); }
I HostCompare(I a, I b) { return CompareU64(Bits(a), Bits(b)); }
I HostPopCount(I a) { return PopCount(Bits(a)); }
I HostLeadingZeros(I a) { return LeadingZeros(Bits(a)); }
I HostTrailingZeros(I a) { return TrailingZeros(Bits(a)); }
I HostHash(I a) { return Signed(Hash64(Bits(a))); }
I HostHashCombine(I a, I b) { return Signed(HashCombine(Bits(a), Bits(b))); }
I HostHashText(const char* text) { return text == nullptr ? 0 : Signed(HashText(text)); }
I HostHashCoordinates(I seed, I x, I y, I z) { return Signed(HashCoordinates(Bits(seed), x, y, z)); }
I HostRandom(I seed, I counter) { return Signed(Random(Bits(seed), Bits(counter))); }
double HostRandomUnit(I seed, I counter) { return RandomUnit(Bits(seed), Bits(counter)); }
double HostSqrt(double x) { return Sqrt(x); }
double HostFloor(double x) { return Floor(x); }
double HostCeil(double x) { return Ceil(x); }
double HostSin(double x) { return Sin(x); }
double HostCos(double x) { return Cos(x); }
double HostAtan(double x) { return Atan(x); }
double HostAtan2(double y, double x) { return Atan2(y, x); }
double HostExp(double x) { return Exp(x); }
double HostLog(double x) { return Log(x); }
double HostPow(double x, double y) { return Pow(x, y); }
double HostNoise3(I seed, double x, double y, double z) { return Noise3(Bits(seed), x, y, z); }

const HostFunction table[] = {
    {"engine_math_mulhi_u64", reinterpret_cast<void*>(&HostMulHighU)},
    {"engine_math_mulhi_i64", reinterpret_cast<void*>(&HostMulHighI)},
    {"engine_math_shr_u64", reinterpret_cast<void*>(&HostShiftRight)},
    {"engine_math_rotl64", reinterpret_cast<void*>(&HostRotateLeft)},
    {"engine_math_rotr64", reinterpret_cast<void*>(&HostRotateRight)},
    {"engine_math_div_u64", reinterpret_cast<void*>(&HostDivide)},
    {"engine_math_rem_u64", reinterpret_cast<void*>(&HostRemainder)},
    {"engine_math_cmp_u64", reinterpret_cast<void*>(&HostCompare)},
    {"engine_math_popcount", reinterpret_cast<void*>(&HostPopCount)},
    {"engine_math_clz", reinterpret_cast<void*>(&HostLeadingZeros)},
    {"engine_math_ctz", reinterpret_cast<void*>(&HostTrailingZeros)},
    {"engine_math_hash64", reinterpret_cast<void*>(&HostHash)},
    {"engine_math_hash_combine", reinterpret_cast<void*>(&HostHashCombine)},
    {"engine_math_hash_text", reinterpret_cast<void*>(&HostHashText)},
    {"engine_math_hash_coords", reinterpret_cast<void*>(&HostHashCoordinates)},
    {"engine_math_random", reinterpret_cast<void*>(&HostRandom)},
    {"engine_math_random_unit", reinterpret_cast<void*>(&HostRandomUnit)},
    {"engine_math_sqrt", reinterpret_cast<void*>(&HostSqrt)},
    {"engine_math_floor", reinterpret_cast<void*>(&HostFloor)},
    {"engine_math_ceil", reinterpret_cast<void*>(&HostCeil)},
    {"engine_math_sin", reinterpret_cast<void*>(&HostSin)},
    {"engine_math_cos", reinterpret_cast<void*>(&HostCos)},
    {"engine_math_atan", reinterpret_cast<void*>(&HostAtan)},
    {"engine_math_atan2", reinterpret_cast<void*>(&HostAtan2)},
    {"engine_math_exp", reinterpret_cast<void*>(&HostExp)},
    {"engine_math_log", reinterpret_cast<void*>(&HostLog)},
    {"engine_math_pow", reinterpret_cast<void*>(&HostPow)},
    {"engine_math_noise3", reinterpret_cast<void*>(&HostNoise3)},
};
} // namespace

const HostFunction* HostFunctions(std::size_t& count) noexcept
{
    count = sizeof(table) / sizeof(table[0]);
    return table;
}
} // namespace ce::engine::dm
