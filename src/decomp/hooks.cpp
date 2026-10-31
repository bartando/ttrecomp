#include "decomp/bridge.h"
#include "decomp/memory.h"
#include "generated/default/tabletennis_init.h"
#include <rex/cvar.h>
#include <atomic>
#include <cstdio>
#include <vector>
#include <optional>

REXCVAR_DEFINE_BOOL(tabletennis_decomp_native, false, "TT Decomp",
    "Use enabled tt-decomp hooks; shadow mode takes precedence.")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(tabletennis_decomp_shadow, false, "TT Decomp",
    "Compare native lifts with a bounded FP tolerance; retain recomp outputs.")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

REXCVAR_DEFINE_UINT32(tabletennis_decomp_shadow_ulps, 4, "TT Decomp",
    "Maximum arithmetic-lane ULP difference classified as FP (0 requires exact finite values).")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

namespace tabletennis::decomp {
thread_local uint32_t g_affineXYZMask[4], g_affineHomogeneousW[4];
thread_local float g_colorClampMin, g_colorClampMax, g_alphaMultiplier;
namespace {
thread_local unsigned reference_depth = 0;
struct ReferenceScope {
  ReferenceScope() { ++reference_depth; }
  ~ReferenceScope() { --reference_depth; }
};
struct State {
  const char* name;
  std::atomic<uint64_t> native{0}, shadow{0}, mismatches{0}, fp{0}, fallback{0};
  ~State() {
    std::fprintf(stderr, "[tt-decomp] summary %s native=%llu shadow=%llu mismatches=%llu fp_class=%llu fallback=%llu\n",
        name, (unsigned long long)native.load(), (unsigned long long)shadow.load(),
        (unsigned long long)mismatches.load(), (unsigned long long)fp.load(), (unsigned long long)fallback.load());
  }
  void used() {
    auto calls = ++native;
    if ((calls & (calls - 1)) == 0)
      REXLOG_INFO("[tt-decomp] native {} calls={}", name, calls);
  }
  void compared(uint32_t address, bool bad_return = false, uint32_t fp_address = 0,
                uint32_t native_bits = 0, uint32_t reference_bits = 0) {
    if (fp_address) {
      auto differences = ++fp;
      if (differences <= 3 || (differences & (differences - 1)) == 0)
        REXLOG_INFO("[tt-decomp] FP-class {} call={} address={:08X} count={}",
                    name, shadow.load()+1, fp_address, differences);
    }
    auto calls = ++shadow;
    if (address || bad_return) {
      auto errors = ++mismatches;
      if (errors <= 16 || (errors & (errors - 1)) == 0)
        REXLOG_WARN("[tt-decomp] mismatch {} call={} address={:08X} return={} native={:08X} reference={:08X} mismatches={}",
                    name, calls, address, bad_return, native_bits, reference_bits, errors);
    }
    if ((calls & (calls - 1)) == 0)
      REXLOG_INFO("[tt-decomp] shadow {} calls={} mismatches={} fp_class={}", name, calls, mismatches.load(), fp.load());
  }
};

// Run reference calls with every descendant hook bypassed. Otherwise a native
// child would contaminate the supposed recomp baseline of its parent.
void Reference(PPCFunc* original, PPCContext& ctx, uint8_t* base) {
  ReferenceScope scope;
  original(ctx, base);
}

// Native calls never touch guest stack scratch or volatile registers. Only
// documented outputs/returns are observable at the guest ABI boundary.
template <class F>
void WordHook(State& state, PPCFunc* original, PPCContext& ctx, uint8_t* base,
              std::initializer_list<Range> inputs, std::initializer_list<Range> outputs,
              bool returns_bool, F&& call, uint64_t float_mask = ~uint64_t(0)) {
  if (ctx.fpscr.fpu_csr & PPCFPSCRRegister::RoundMaskVal) {
    ++state.fallback;
    Reference(original, ctx, base);
    return;
  }
  Words memory(base, inputs);
  if (!memory.valid()) {
    ++state.fallback;
    Reference(original, ctx, base);
    return;
  }
  const bool shadow = REXCVAR_GET(tabletennis_decomp_shadow);
  const bool capture = shadow && state.mismatches.load() < 1;
  std::optional<Words> before;
  if (capture) before.emplace(memory);
  const uint32_t input_r3 = ctx.r3.u32, input_r4 = ctx.r4.u32, input_r5 = ctx.r5.u32;
  auto saved_fpscr = ctx.fpscr;
  const auto saved_host_csr = ctx.fpscr.getcsr();
  ctx.fpscr.disableFlushModeUnconditional();
  uint32_t result = call(memory);
  if (shadow) {
    ctx.fpscr = saved_fpscr;
    ctx.fpscr.setcsr(saved_host_csr);
    Reference(original, ctx, base);
    const auto comparison = memory.compare(outputs, float_mask, REXCVAR_GET(tabletennis_decomp_shadow_ulps));
    if (comparison.mismatch && state.mismatches.load() < 3) {
      REXLOG_WARN("[tt-decomp] repro {} r3={:08X} r4={:08X} r5={:08X} r1={:08X}",
                  state.name, input_r3, input_r4, input_r5, ctx.r1.u32);
      if (capture) REXLOG_WARN("[tt-decomp] repro-input {}{}", state.name, before->describe());
    }
    state.compared(comparison.mismatch, returns_bool && result != ctx.r3.u32,
                   comparison.fp_address, comparison.native_bits, comparison.reference_bits);
  } else {
    memory.commit(outputs);
    if (returns_bool) ctx.r3.u64 = result;
    state.used();
  }
}

template <class F>
void ScalarHook(State& state, PPCFunc* original, PPCContext& ctx, uint8_t* base, F&& call) {
  if (ctx.fpscr.fpu_csr & PPCFPSCRRegister::RoundMaskVal) {
    ++state.fallback;
    Reference(original, ctx, base);
    return;
  }
  auto saved_fpscr = ctx.fpscr;
  const auto saved_host_csr = ctx.fpscr.getcsr();
  ctx.fpscr.disableFlushModeUnconditional();
  double result = call(ctx.f1.f64);
  if (REXCVAR_GET(tabletennis_decomp_shadow)) {
    ctx.fpscr = saved_fpscr;
    ctx.fpscr.setcsr(saved_host_csr);
    Reference(original, ctx, base);
    auto difference = CompareF64(std::bit_cast<uint64_t>(result), ctx.f1.u64,
                                REXCVAR_GET(tabletennis_decomp_shadow_ulps));
    state.compared(0, difference == Difference::mismatch, difference == Difference::fp ? 1 : 0);
  } else {
    ctx.f1.f64 = result;
    state.used();
  }
}

// Byte-copy lifts operate directly on the opaque guest byte stream: swapping
// here would corrupt it. Guest/host alignment is identical (base is aligned).
// Shadow snapshots only the declared destination; reference writes occur once.
template <class F>
void ByteHook(State& state, PPCFunc* original, PPCContext& ctx, uint8_t* base, F&& call) {
  uint32_t dst = ctx.r3.u32, src = ctx.r4.u32, size = ctx.r5.u32;
  if (uint64_t(dst) + size > 0x100000000ull || uint64_t(src) + size > 0x100000000ull) {
    ++state.fallback;
    Reference(original, ctx, base);
    return;
  }
  if (!REXCVAR_GET(tabletennis_decomp_shadow)) {
    call(GuestBytes(base, dst), GuestBytes(base, src), size);
    state.used();
    return;
  }
  // Above this diagnostic budget, keep recomp and report the skipped comparison.
  if (size > 16 * 1024 * 1024) {
    ++state.fallback;
    Reference(original, ctx, base);
    return;
  }
  const bool overlap = uint64_t(dst) < uint64_t(src) + size && uint64_t(src) < uint64_t(dst) + size;
  const uint32_t first = std::min(dst, src);
  const uint64_t span = overlap ? std::max(uint64_t(dst), uint64_t(src)) + size - first : size;
  // Align local addresses modulo 128 exactly like guest addresses: the lifted
  // memcpy selects load/store paths from cache-line and doubleword alignment.
  auto aligned = [](std::vector<uint8_t>& bytes, uint32_t guest) {
    auto ptr = reinterpret_cast<uintptr_t>(bytes.data());
    return bytes.data() + ((guest - ptr) & 127);
  };
  std::vector<uint8_t> destination(span + 128), source(overlap ? 0 : size + 128);
  auto* storage = aligned(destination, overlap ? first : dst);
  auto* local_dst = storage + (overlap ? dst - first : 0);
  const uint8_t* local_src;
  if (overlap) {
    std::memcpy(storage, GuestBytes(base, first), span);
    local_src = storage + src - first;
  } else {
    std::memcpy(local_dst, GuestBytes(base, dst), size);
    auto* source_data = aligned(source, src);
    std::memcpy(source_data, GuestBytes(base, src), size);
    local_src = source_data;
  }
  call(local_dst, local_src, size);
  Reference(original, ctx, base);
  uint32_t difference = 0;
  for (uint32_t i = 0; i < size; ++i)
    if (GuestBytes(base, dst)[i] != local_dst[i]) { difference = dst + i; break; }
  state.compared(difference, ctx.r3.u32 != dst);
}
} // namespace
} // namespace tabletennis::decomp

using namespace tabletennis::decomp;
// Keep the four documented FP-out-of-bound candidates available for explicit
// experiments, while the default set meets the 4-ULP/denormal policy.
#define TT_HOOK(address) \
  REXCVAR_DEFINE_BOOL(tabletennis_decomp_##address, \
      (0x##address != 0x820C3AD8 && 0x##address != 0x820D05A0 && \
       0x##address != 0x821181C8 && 0x##address != 0x82175D88), "TT Decomp", \
      "Enable native/shadow hook at 0x" #address) \
      .lifecycle(rex::cvar::Lifecycle::kHotReload); \
  namespace { State state_##address{#address}; } \
  extern "C" REX_FUNC(sub_##address) { \
    if (reference_depth || !REXCVAR_GET(tabletennis_decomp_##address) || \
        (!REXCVAR_GET(tabletennis_decomp_native) && !REXCVAR_GET(tabletennis_decomp_shadow))) { \
      __imp__sub_##address(ctx, base); return; \
    } \
    auto& state = state_##address; \
    auto* original = &__imp__sub_##address;

TT_HOOK(820C3AD8)
  const uint32_t a = ctx.r3.u32 & ~15u, b = ctx.r4.u32 & ~15u;
  for (unsigned i = 0; i < 4; ++i) {
    g_affineXYZMask[i] = REX_LOAD_U32(0x82619BE0 + i * 4);
    g_affineHomogeneousW[i] = REX_LOAD_U32(0x82619BD0 + i * 4);
  }
  WordHook(state, original, ctx, base, {{a,64},{b,64}}, {{a,64}}, false,
      [&](Words& m) { rage::mat44ComposeAffineInPlace(m.at(a), m.at(b)); return 0; }, 0x7777);
}
TT_HOOK(820D04F0)
  const uint32_t a = ctx.r3.u32, b = ctx.r4.u32; const double angle = ctx.f1.f64;
  WordHook(state, original, ctx, base, {{a,4},{b,4}}, {{a,4},{b,4}}, false,
      [&](Words& m) { rage::cosSin(m.at(a), m.at(b), angle); return 0; });
}
TT_HOOK(82118278)
  const uint32_t a = ctx.r3.u32, b = ctx.r4.u32;
  WordHook(state, original, ctx, base, {{a,48},{b,12}}, {{a,48}}, false,
      [&](Words& m) { rage::mat33FromEuler(m.at(a), m.at(b)); return 0; }, 0x777);
}
#define TT_ROTATION(address, function) \
TT_HOOK(address) \
  const uint32_t a = (0x##address == 0x82175D88 || 0x##address == 0x820D05A0) ? ctx.r3.u32 & ~15u : ctx.r3.u32; const double angle = ctx.f1.f64; \
  WordHook(state, original, ctx, base, {{a,48}}, {{a,48}}, false, \
      [&](Words& m) { function(m.at(a), angle); return 0; }, 0x##address == 0x820D05A0 ? 0xFF0 : 0x##address == 0x82175D88 ? 0xFF : 0x777); \
}
TT_ROTATION(820C3F10, ph_BuildRotationMatrixX)
TT_ROTATION(820C3F98, ph_BuildRotationMatrixY)
TT_ROTATION(82175D88, phMatrix_RotateZ)
TT_ROTATION(820D05A0, rage::mat33RotateX)

TT_HOOK(8223F840)
  const uint32_t a = ctx.r3.u32, b = ctx.r4.u32;
  g_colorClampMin = std::bit_cast<float>(uint32_t(REX_LOAD_U32(0x8202D110)));
  g_colorClampMax = std::bit_cast<float>(uint32_t(REX_LOAD_U32(0x8202D108)));
  g_alphaMultiplier = std::bit_cast<float>(uint32_t(REX_LOAD_U32(0x82079BE0)));
  WordHook(state, original, ctx, base, {{a,4},{b,16}}, {{a,4}}, false,
      [&](Words& m) {
        fxVector4 color; std::memcpy(&color, m.at(b), sizeof(color));
        uint32_t packed; PackClampedColorARGB8(&packed, &color);
        std::memcpy(m.at(a), &packed, 4); return 0;
      }, 0);
  // r3 already contains the original guest return pointer, including its high bits.
}
TT_HOOK(820D7B90)
  const uint32_t a = ctx.r3.u32, b = ctx.r4.u32;
  WordHook(state, original, ctx, base, {{a,64},{b,64}}, {{a,64}}, true,
      [&](Words& m) { return rage::mat44InverseAffine(m.at(a), m.at(b)); }, 0x7777);
}
TT_HOOK(820D7B30)
  const uint32_t a = ctx.r3.u32;
  WordHook(state, original, ctx, base, {{a,64}}, {{a,64}}, true,
      [&](Words& m) { return rage::mat44InverseAffineInPlace(m.at(a)); }, 0x7777);
}
TT_HOOK(8214EA10)
  const uint32_t a = ctx.r3.u32, b = ctx.r4.u32, c = ctx.r5.u32;
  WordHook(state, original, ctx, base, {{a,64},{b,16},{c,16}}, {{c,16}}, false,
      [&](Words& m) { rage::mat44TransformPoint(m.at(a), m.at(b), m.at(c)); return 0; });
}
TT_HOOK(8223ECB0)
  const uint32_t a = ctx.r3.u32, b = ctx.r4.u32, c = ctx.r5.u32;
  WordHook(state, original, ctx, base, {{a,16},{b,16},{c,64}}, {{a,16}}, false,
      [&](Words& m) { rage::mat44TransformVector(m.at(a), m.at(b), m.at(c)); return 0; });
}
TT_HOOK(821181C8)
  const uint32_t a = ctx.r3.u32 & ~15u, b = ctx.r4.u32 & ~15u;
  WordHook(state, original, ctx, base, {{a,64},{b,64}}, {{a,64}}, false,
      [&](Words& m) { phMatrix_TransposeMultiply3x4(m.at(a), m.at(b)); return 0; }, 0x7777);
}
TT_HOOK(820C40A8)
  const uint32_t a = ctx.r3.u32, b = ctx.r4.u32; const double angle = ctx.f1.f64;
  WordHook(state, original, ctx, base, {{a,48},{b,12}}, {{a,48}}, false,
      [&](Words& m) { rage::mat33RotationNormalizedAxis(m.at(a), m.at(b), angle); return 0; }, 0x777);
}
TT_HOOK(824301D8)
  ScalarHook(state, original, ctx, base, crt_sin);
}
TT_HOOK(824302B0)
  ScalarHook(state, original, ctx, base, crt_cos);
}
TT_HOOK(82431910)
  ScalarHook(state, original, ctx, base, crt_floor);
}
TT_HOOK(82434100)
  ByteHook(state, original, ctx, base, tabletennis::decomp::memcpy);
}
TT_HOOK(82434520)
  ByteHook(state, original, ctx, base, crtBlkmov);
}

TT_HOOK(823FA1E0)
  const uint32_t a = ctx.r3.u32, b = ctx.r4.u32, c = ctx.r5.u32;
  WordHook(state, original, ctx, base, {{a,24},{b,24},{c,24}}, {{a,24}}, false,
      [&](Words& m) { rage::swfConcatMatrix(m.at(a), m.at(b), m.at(c)); return 0; });
}
TT_HOOK(823FA2A0)
  const uint32_t a = ctx.r3.u32; const float angle = ctx.f1.f64;
  WordHook(state, original, ctx, base, {{a,24}}, {{a,24}}, false,
      [&](Words& m) { rage::swfMakeRotationMatrix(m.at(a), angle); return 0; });
}
