# Deterministic numerics for FRust

A game that generates the same terrain, random numbers or hashes in the Editor, the Player and the Server must not depend on the platform. libm's `sin`, `exp` and `pow` differ across libraries, and FRust integers are signed: `>>` is arithmetic, `/`, `%` and comparisons are signed, and there is no wide multiply or rotate.

`engine/deterministic_math.h` (EngineCore, namespace `ce::engine::dm`) supplies one fixed set of operations. Every function uses only IEEE-754 operations with fixed results (`+ - * /`, `sqrt`, exact scaling) and integer arithmetic, with fixed algorithms and constants, compiled with floating-point contraction off. The same table registers in `EngineFrustHost`, so Editor, Player and Server scripts see the same functions with the same bits. Nothing in FrustLang changed.

Unsigned 64-bit values travel through FRust as `i64` with the same bit pattern.

| FRust function | Result |
|---|---|
| `engine_math_mulhi_u64(a, b)`, `engine_math_mulhi_i64(a, b)` | High 64 bits of the 128-bit product |
| `engine_math_shr_u64(a, n)` | Logical right shift (0 for `n` outside 0..63) |
| `engine_math_rotl64(a, n)`, `engine_math_rotr64(a, n)` | Rotate, `n` modulo 64 |
| `engine_math_div_u64(a, b)`, `engine_math_rem_u64(a, b)` | Unsigned divide (0 for `b = 0`) and remainder (`a` for `b = 0`) |
| `engine_math_cmp_u64(a, b)` | -1, 0 or 1 as unsigned |
| `engine_math_popcount(a)`, `engine_math_clz(a)`, `engine_math_ctz(a)` | Bit counts (64 for zero in clz and ctz) |
| `engine_math_hash64(a)`, `engine_math_hash_combine(a, b)`, `engine_math_hash_text(s)`, `engine_math_hash_coords(seed, x, y, z)` | SplitMix64 finalizer, combination, FNV-1a-then-finalize of UTF-8 text, lattice-coordinate hash |
| `engine_math_random(seed, counter)`, `engine_math_random_unit(seed, counter)` | Counter-based random 64-bit value, and a 53-bit value in [0, 1). A pure function of its inputs: any value can be produced independently, in any order, on any thread. |
| `engine_math_sqrt`, `_floor`, `_ceil` | IEEE-exact |
| `engine_math_sin`, `_cos`, `_atan`, `_atan2`, `_exp`, `_log`, `_pow` | fdlibm-derived kernels, within a few ulps of libm. `sin` and `cos` are accurate for \|x\| up to 1e6; larger arguments stay deterministic but lose accuracy. `pow` is `exp(y log x)`. |
| `engine_math_noise3(seed, x, y, z)` | Smooth gradient noise in [-1, 1], zero on the lattice, identical everywhere |

## Verified

`creation_engine_deterministic_math_smoke` checks the integer operations, pins the bits of the hash, random, `sin`, `exp` and noise results (a change there changes every generated world), compares the math functions with libm over thousands of arguments (worst error about 1e-15), checks RNG uniformity and hash avalanche, and calls the same functions from a compiled FRust module, comparing the bits with the C++ results.

## Limitations

- Bit-identical results are verified on this build (MSVC, x64, SSE2). Another compiler or architecture must keep contraction off and use IEEE double arithmetic; the pinned values in the smoke test are the check to run there.
- FRust's own arithmetic stays signed. Scripts that need unsigned behavior call these functions rather than using `/`, `%`, `>>` or `<`.
- FRust `f32` arithmetic and the `sqrt` intrinsic are IEEE; this change adds nothing for them.
- A host call costs a function-pointer call per operation. Bulk work (filling a whole noise field) should be done by a bulk host function when a use appears.
