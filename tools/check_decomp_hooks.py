#!/usr/bin/env python3
"""Run lift-check input specs against the *host* hooks and generated recomp.

This complements lift-check's PPC emulator: compare every arena/guard byte and
ABI return exactly on the real SDK. Requires an enabled build and a raw image.
All generated references, test inputs, and executables stay under --build.
"""
import argparse
import importlib.util
from pathlib import Path
import random
import re
import struct
import subprocess
import sys


SPECS = [
    'mat44_compose_affine_in_place', 'rage_cos_sin', 'rage_mat33_from_euler',
    'ph_build_rotation_matrix_x', 'ph_build_rotation_matrix_y', 'ph_matrix_rotate_z',
    'rage_mat33_rotate_x', 'pack_clamped_color_argb8', 'rage_mat44_inverse_affine',
    'rage_mat44_inverse_affine_in_place', 'rage_mat44_transform_point',
    'rage_mat44_transform_vector', 'ph_matrix_transpose_multiply3x4',
    'rage_mat33_rotation_normalized_axis', 'link_crt_sin', 'link_crt_cos',
    'crt_floor', 'crt_memcpy', 'crt_blkmov', 'swf_concat_matrix', 'swf_make_rotation_matrix',
]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--decomp', type=Path, required=True)
    p.add_argument('--build', type=Path, required=True)
    p.add_argument('--image', type=Path, required=True)
    p.add_argument('--include-experimental', action='store_true', help='include the four FP-out-of-bound hooks')
    p.add_argument('--seed', type=int, default=1)
    p.add_argument('--spec', action='append', help='run only the named specs')
    p.add_argument('--trials', type=int, help='override each spec trial count')
    args = p.parse_args()
    root = Path(__file__).resolve().parent.parent
    build = args.build.resolve()
    output = build / 'decomp/check'
    output.mkdir(parents=True, exist_ok=True)
    lc = args.decomp.resolve() / 'tools/lift-check'
    sys.path.insert(0, str(lc))
    from liftcheck.spec import Trial
    from liftcheck.machine import ARENA_BASE
    from liftcheck.symbols import Symbols
    syms = Symbols(args.decomp.resolve())
    specs = []
    selected = args.spec or SPECS
    experimental = {'mat44_compose_affine_in_place','rage_mat33_rotate_x',
                    'ph_matrix_rotate_z','ph_matrix_transpose_multiply3x4'}
    if not args.include_experimental and not args.spec:
        selected = [name for name in selected if name not in experimental]
    for name in selected:
        path = lc / 'specs' / f'{name}.py'
        module = importlib.util.spec_from_file_location(name, path)
        spec = importlib.util.module_from_spec(module)
        module.loader.exec_module(spec)
        specs.append((name, spec))
    # Extract verbatim generated function definitions and their direct closure.
    definitions = {}
    for path in (root / 'generated/default').glob('*.cpp'):
        source = path.read_text()
        matches = list(re.finditer(r'^DEFINE_REX_FUNC\((\w+)\)', source, re.M))
        for i, match in enumerate(matches):
            end = matches[i+1].start() if i+1 < len(matches) else len(source)
            definitions[match.group(1)] = source[match.start():end]
    queue = ['sub_'+address for address in re.findall(r'ENTRY\(([0-9A-F]{8})\)', (root/'src/decomp/check.cpp').read_text())]
    seen = {}
    while queue:
        name = queue.pop()
        if name in seen: continue
        if name not in definitions:
            raise ValueError(f'missing generated definition: {name}')
        body = definitions[name]
        seen[name] = body
        queue.extend(re.findall(r'\b(sub_[0-9A-F]{8}|__save\w+|__rest\w+)\(ctx, base\)', body))
    (output / 'reference.cpp').write_text('#include "generated/default/tabletennis_init.h"\n' + '\n'.join(seen.values()))
    print(f'{len(seen)} generated functions in reference closure', flush=True)
    with (output / 'cases.bin').open('wb') as f:
        for name, spec in specs:
            rng = random.Random(args.seed)
            count = args.trials or getattr(spec, 'TRIALS', 200)
            print(f'{name}: {count} cases', flush=True)
            for index in range(count):
                trial = Trial(rng, syms)
                trial.index = index
                spec.inputs(trial)
                # Memory return (default) does not include volatile r3. These
                # explicit signatures return bool/pointer or double in f1.
                address = spec.ADDRESS
                ret = 1 if address in (0x820D7B90,0x820D7B30,0x8223F840,0x82434100,0x82434520) else 2 if address in (0x824301D8,0x824302B0,0x82431910) else 0
                regs = [int(trial.reg_args.get(f'r{i}', 0)) for i in (3,4,5)]
                angle = float(trial.reg_args.get('f1', 0))
                # Repeat memory cases in the macOS high physical heap. This
                # catches the SDK's extra host page offset, absent in Unicorn.
                bases = (ARENA_BASE, 0xE1000000) if trial.arena else (ARENA_BASE,)
                for arena_base in bases:
                    delta = arena_base - ARENA_BASE
                    shifted = [value + delta if ARENA_BASE <= value < ARENA_BASE + len(trial.arena) else value for value in regs]
                    case_index = index | (0x80000000 if delta else 0)
                    f.write(struct.pack('<IIIIIIIdI',address,case_index,ret,arena_base,len(trial.arena),*shifted[:2],angle,shifted[2]))
                    f.write(trial.arena)
                    f.write(struct.pack('<I',len(trial.image_patches)))
                    for addr, data in trial.image_patches.items():
                        f.write(struct.pack('<II',addr,len(data)))
                        f.write(data)
    # Reuse CMake's actual include paths/defines, replacing only compilation IO.
    command = subprocess.check_output(['ninja','-C',str(build),'-t','commands','CMakeFiles/tabletennis.dir/src/decomp/hooks.cpp.o'],text=True).splitlines()[-1]
    import shlex
    flags = shlex.split(command)
    compiler, flags = flags[0], flags[1:]
    # Strip dependency generation and the source/object arguments.
    cleaned, i = [], 0
    while i < len(flags):
        if flags[i] in ('-o','-MF','-MT'):
            i += 2
        elif flags[i] in ('-MD','-c'):
            i += 1
        elif flags[i].endswith('/src/decomp/hooks.cpp'):
            i += 1
        else:
            cleaned.append(flags[i]); i += 1
    # Compile hooks separately so this diagnostic can run while the full game
    # build is compiling its much larger generated translation units.
    from extract_decomp_bridge import extract
    (output / 'bridge.cpp').write_text(extract(args.decomp.resolve()))
    subprocess.run([compiler, '-std=c++23', '-O2', '-g', '-ffp-contract=off',
        '-fno-strict-aliasing', '-fno-builtin', '-I'+str(root/'src'), '-c',
        str(output/'bridge.cpp'), '-o', str(output/'bridge.o')], check=True)
    subprocess.run([compiler,*cleaned,'-c',str(root/'src/decomp/hooks.cpp'),
        '-o',str(output/'hooks.o')],check=True)
    # Use all compiler flags from CMake, including the include path pairs.
    libdir = root / 'third_party/rexglue-sdk/out/macos-arm64'
    subprocess.run([compiler,*cleaned,str(output/'reference.cpp'),str(root/'src/decomp/check.cpp'),
        str(output/'hooks.o'),str(output/'bridge.o'),
        '-L'+str(libdir),'-lrexruntimerd','-lfmtrd','-lspdlogrd',
        '-Wl,-rpath,'+str(libdir),'-o',str(output/'check')],check=True)
    subprocess.run([str(output/'check'),str(args.image.resolve()),str(output/'cases.bin')],check=True)


if __name__ == '__main__':
    main()
