# Native tt-decomp hooks

This bridge compiles a reviewed closure of **real bodies from a separate
`tt-decomp` checkout**, without maintaining copies of their implementations.
`tools/extract_decomp_bridge.py` selects exact definitions into the build's
`decomp/bridge.cpp`, with source-line directives. Missing/ambiguous signatures
fail the build. The private `tabletennis::decomp` namespace keeps lifted CRT
symbols separate from the host CRT and the guest entry points.

The default build is unchanged: `TABLETENNIS_ENABLE_DECOMP` defaults to `OFF`.

```sh
export TT_DECOMP_DIR="$HOME/PhpstormProjects/tt-decomp"
cmake --preset macos-arm64-relwithdebinfo \
  -DTABLETENNIS_ENABLE_DECOMP=ON \
  -DTT_DECOMP_DIR="$TT_DECOMP_DIR"
cmake --build --preset macos-arm64-relwithdebinfo --target tabletennis

# Compare with the recomp, preserving the recomp's memory and register outputs.
./run.sh --test-path --tabletennis_test_rally=true \
  --tabletennis_decomp_shadow=true

# Use enabled native lifts without running the reference implementation.
./run.sh --test-path --tabletennis_test_rally=true \
  --tabletennis_decomp_native=true
```

A decomp-enabled executable remains in recomp mode unless one of those runtime
switches is set. Shadow takes precedence over native. Each entry has a hot
reloadable boolean named `tabletennis_decomp_<ADDRESS>`, for example
`--tabletennis_decomp_8223F840=false`. Recompiled reference calls bypass all
nested decomp hooks, so native children cannot contaminate the baseline.

## Installed hooks

| Address | Lift | Enabled with native/shadow |
| --- | --- | --- |
| 820C3AD8 | rage::mat44ComposeAffineInPlace | Off: FP differences beyond bound |
| 820C3F10 | ph_BuildRotationMatrixX | Yes |
| 820C3F98 | ph_BuildRotationMatrixY | Yes |
| 820C40A8 | rage::mat33RotationNormalizedAxis | Yes |
| 820D04F0 | rage::cosSin | Yes |
| 820D05A0 | rage::mat33RotateX | Off: FP differences beyond bound |
| 820D7B30 | rage::mat44InverseAffineInPlace | Yes |
| 820D7B90 | rage::mat44InverseAffine | Yes |
| 821181C8 | phMatrix_TransposeMultiply3x4 | Off: FP differences beyond bound |
| 82118278 | rage::mat33FromEuler | Yes |
| 8214EA10 | rage::mat44TransformPoint | Yes |
| 82175D88 | phMatrix_RotateZ | Off: FP differences beyond bound |
| 8223ECB0 | rage::mat44TransformVector | Yes |
| 8223F840 | PackClampedColorARGB8 | Yes |
| 823FA1E0 | rage::swfConcatMatrix | Yes |
| 823FA2A0 | rage::swfMakeRotationMatrix | Yes |
| 824301D8 | crt_sin | Yes |
| 824302B0 | crt_cos | Yes |
| 82431910 | crt_floor | Yes |
| 82434100 | memcpy | Yes |
| 82434520 | crtBlkmov | Yes |

## Memory and FP boundary

Word buffers are converted from guest big endian into local host-order storage.
Overlapping argument regions share storage; this preserves sequential aliasing
behavior. VMX addresses are rounded down where the original does so. Byte-copy
lifts operate on the opaque byte stream and preserve the original load/store
ordering, including overlapping copies. They do not call the host `memcpy` as
a replacement for the lifted implementation.

The SDK's `REX_RAW_ADDR` is authoritative: on macOS arm64, addresses at or above
`0xE0000000` require an extra 4 KiB host offset. A flat `base + address` fails
for this heap. The host check repeats memory cases there as a regression check.

Shadow byte copies use private snapshots with matching modulo-128 alignment
and shared storage for overlapping ranges. Only the recomp writes guest outputs
in shadow mode. Matrix outputs are computed in local storage in both modes.
Non-nearest scalar rounding, unaligned scalar-word pointers, ranges wrapping
32-bit addresses, and shadow byte copies above 16 MiB fall back to the recomp.
Fallbacks are counted separately.

Neither Unicorn nor the host recomp is console ground truth. Shadow compares
integer results, pointers, packed colors, row padding and raw shuffle lanes
exactly. Only documented arithmetic lanes may differ by up to
`tabletennis_decomp_shadow_ulps` (default **4 ULP**). Signed zeros, subnormals up
to the minimum normal boundary, and NaN payload/sign differences are FP-class.
Finite/Inf/NaN substitutions and larger finite differences remain mismatches.
Every FP-class event is counted, with rate-limited logs; it is never silently
folded into an exact pass. Return booleans and pointers remain exact.

## Divergence classification and reproducibility

All 21 lifts pass their full PPC lift-check specifications. A full host batch
with every hook forced on found four helpers exceeding the small FP bound.
No remaining lift logic/layout discrepancy was established. The initial bridge
layout bug (the extra physical-heap page) was fixed rather than tolerated.

These four hooks remain off by default; the causes are **FP semantics (a)**,
not a claim that either implementation matches a real Xbox 360:

- `820C3AD8`: `mat44_compose_affine_in_place`, seed 1, trial 3. Extreme products
  give native `+Inf` (`7F800000`) versus SDK canonical NaN (`7FC00000`). The lift
  accumulates products in double; the SDK uses float `dp_ps` and canonicalizes
  non-finite dot products. Cancellation also exceeds 4 ULP in the real match.
- `820D05A0`: `rage_mat33_rotate_x`, seed 1, trial 50. Native `BDE3D380` versus
  recomp `BDE3D36A` (22 ULP); fused VMX versus separately rounded operations.
- `821181C8`: `ph_matrix_transpose_multiply3x4`, seed 1, trial 1. Directed dot
  cancellation gives native `1.0` versus recomp `0.0`; double versus float
  accumulation of `(1e10, 1, -1e10)` against `(1, 1, 1)`.
- `82175D88`: `ph_matrix_rotate_z`, seed 1, trial 40. Native `41C9F890` versus
  recomp `41C9F889` (7 ULP); separate products versus fused VMX multiply-add.

The inverse helpers' initial divergences were signed-zero differences. CRT sin
also differs on subnormal doubles due to the SDK's scalar flush mode. Both are
reported as FP-class. Normalized-axis trial 809 touches the minimum normal
boundary (`0` versus `00800000`), covered by the explicit denormal policy.

Run the actual host-hook check (requires lift-check's Python dependencies):

```sh
PYTHONDONTWRITEBYTECODE=1 "$TT_DECOMP_DIR/tools/lift-check/.venv/bin/python" \
  tools/check_decomp_hooks.py --decomp "$TT_DECOMP_DIR" \
  --build out/build/macos-arm64-relwithdebinfo \
  --image /path/to/default_82000000_00770000.bin
```

The default checks the 17 enabled hooks. `--include-experimental` includes all
21; `--spec ph_matrix_rotate_z --trials 41 --seed 1` reproduces its first
out-of-bound case. Trial numbers with bit 31 set are repetitions in the high
physical heap. Test inputs, extracted generated reference functions, binaries,
and logs stay under the build directory. Every arena byte, including guards
and untouched inputs, and each documented ABI return is compared.

## Pointer-chasing lifts

A passing spec with modeled callees does not establish an executable native
closure. The hotter remaining functions involve 32-bit guest pointers nested
in objects/arrays, virtual calls, shared globals, TLS, device registers, callbacks
and guest allocation. Host C++ pointers are 64-bit and native layouts can differ;
swapping words in a struct is insufficient. Each needs a bounded guest-memory
view plus explicit ownership/aliasing, guest-call trampolines and side-effect
boundaries. The GPU watchdog, VMX table motion, SWF object traversal, rendering
and allocators are therefore still recompiled.

## Validation artifacts

`--tabletennis_test_gameplay_image=/tmp/tt-decomp-match.ppm` saves a GPU-presenter
frame ten seconds after the verified gameplay marker. It needs neither OS
screen-recording permission nor simulated key presses. The capture worker is
joined before runtime shutdown. Convert the PPM to PNG for inspection/sharing.

See the validation results below for this worktree's measured runs.

### 2026-10-31 macOS arm64 results

- `macos-arm64-relwithdebinfo`: enabled and default-OFF builds pass. The OFF
  build was configured with an empty decomp path; `sub_820D04F0` is weak there
  and strong in the opt-in executable.
- All 21 full PPC lift-check specs pass (24,815 trials total, seed 1).
- Enabled host hooks: **38,030 cases, zero out-of-bound mismatches, 935
  FP-class cases**, including ordinary and high physical-heap memory.
- Shadow match: **157 seconds of verified gameplay**, all 17 enabled hooks
  exercised, **at least 133,791,744 comparisons** across boot/loading/gameplay,
  **zero out-of-bound mismatches**. FP-class counts are separate (primarily
  signed zeros in affine inverse helpers).
- The enabled addresses cover **690,696,054 / 2,829,385,447 = 24.4115%** of the
  existing `out/profile/hot.tsv` score (`calls_per_second * function_size`).
  All 21 candidates cover 24.4836%. This is profile-score coverage, **not** a
  measured CPU-time fraction or a speedup claim; nested scores are inclusive.
- Validation logs, symbol checks and summary JSON are under
  `out/decomp/validation/`; these are ignored build artifacts.
- Native-only match: **121 seconds of verified gameplay without a crash**,
  all 17 enabled hooks observed, **at least 107,298,816 native calls**, and no
  shadow/reference comparison runs. The selected mid-rally frame is
  `/tmp/tt-decomp-native-match.png` (1280x720), captured by the GPU presenter.
- The final shadow run logged FP-class events only in the two affine inverse
  hooks (at least 32,768 in-place and 16,384 out-of-place); none exceeded the
  comparison bound. No unresolved logic/layout lift difference was found.
