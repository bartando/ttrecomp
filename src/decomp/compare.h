#pragma once
#include <cstdint>
#include <limits>

namespace tabletennis::decomp {
enum class Difference { exact, fp, mismatch };

// Only arithmetic float lanes use this policy. Addresses, integers, packed
// colors, and shuffle/padding bits always compare exactly. Neither host lift
// nor recomp is a console oracle; small FP differences remain visible in logs.
template<class U, unsigned Mantissa, unsigned Exponent>
Difference CompareFloat(U a, U b, uint32_t ulps = 4) {
  if (a == b) return Difference::exact;
  constexpr U sign = U(1) << (Mantissa + Exponent);
  constexpr U exponent = ((U(1) << Exponent) - 1) << Mantissa;
  constexpr U fraction = (U(1) << Mantissa) - 1;
  if ((a & ~sign) <= (U(1) << Mantissa) && (b & ~sign) <= (U(1) << Mantissa)) return Difference::fp;
  if ((a & exponent) == exponent && (a & fraction) &&
      (b & exponent) == exponent && (b & fraction)) return Difference::fp;
  // Infinities must agree exactly; no finite/NaN/Inf substitutions.
  if ((a & exponent) == exponent || (b & exponent) == exponent) return Difference::mismatch;
  const U ordered_a = a & sign ? ~a : a | sign;
  const U ordered_b = b & sign ? ~b : b | sign;
  const U distance = ordered_a > ordered_b ? ordered_a - ordered_b : ordered_b - ordered_a;
  return distance <= ulps ? Difference::fp : Difference::mismatch;
}
inline Difference CompareF32(uint32_t a, uint32_t b, uint32_t ulps = 4) {
  return CompareFloat<uint32_t,23,8>(a,b,ulps);
}
inline Difference CompareF64(uint64_t a, uint64_t b, uint32_t ulps = 4) {
  return CompareFloat<uint64_t,52,11>(a,b,ulps);
}
struct Comparison {
  uint32_t mismatch = 0, fp_address = 0, native_bits = 0, reference_bits = 0;
};
}
