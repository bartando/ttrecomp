#!/usr/bin/env python3
"""Extract a deliberately small, reviewed closure of real tt-decomp bodies.

No lift bodies live in this repo. Exact signatures fail closed when upstream
changes; comments/strings are lexed so their braces cannot truncate a function.
The extracted TU and source line directives remain available in the build dir.
"""
import argparse
from pathlib import Path
import re

TOKEN = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|[{}]', re.S)


def definition(source, signature, *, declaration=False):
    matches = list(re.finditer(r'^' + re.escape(signature), source, re.M))
    if len(matches) != 1:
        raise ValueError(f'expected one definition for {signature!r}, found {len(matches)}')
    start = matches[0].start()
    opening = source.index('{', matches[0].end())
    depth = 0
    for token in TOKEN.finditer(source, opening):
        if token.group() == '{':
            depth += 1
        elif token.group() == '}':
            depth -= 1
            if depth == 0:
                end = token.end()
                if declaration:
                    end = source.index(';', end) + 1
                return start, source[start:end]
    raise ValueError(f'unclosed definition: {signature}')


def extract(root):
    result = ['// Generated from tt-decomp. Do not edit.\n#include "decomp/bridge.h"\n#include <cstring>\nnamespace tabletennis::decomp {\n']

    def emit(file, signatures, namespace=None):
        path = root / file
        source = path.read_text()
        if namespace:
            result.append(f'namespace {namespace} {{\n')
        for sig in signatures:
            start, body = definition(source, sig)
            line = source.count('\n', 0, start) + 1
            result.append(f'#line {line} "tt-decomp/{file}"\n{body}\n')
        if namespace:
            result.append('}\n')

    # The standalone CRT TU has valid host headers; select its finite trig
    # closure, excluding the unrelated exception/control-word implementations.
    math = 'src/rage/math/ph_math.cpp'
    source = (root / math).read_text()
    result.append('namespace {\n')
    for sig in ['struct crtSinCosConstants ', 'const crtSinCosConstants kSinCos =']:
        start, body = definition(source, sig, declaration=True)
        result.append(f'#line {source.count(chr(10), 0, start)+1} "tt-decomp/{math}"\n{body}\n')
    # Single-expression data definition, copied verbatim from its source line.
    result.append(next(line for line in source.splitlines() if line.startswith('const double kTrigNaN =')) + '\n')
    emit(math, ['inline double Fma(', 'uint64_t Bits(', 'int64_t ConvertTruncate(', 'int64_t ConvertRound(', 'double SinCosPoly('])
    result.append('}\n')
    emit(math, ['double crt_sin(', 'double crt_cos(', 'double crt_floor(', 'void rage::cosSin('])
    emit('src/rage/math/mat44.cpp', ['float flushComposeVmx(', 'void mat44ComposeAffineInPlace(', 'bool mat44InverseAffine(', 'bool mat44InverseAffineInPlace(', 'void mat44TransformPoint(', 'void mat44TransformVector('], 'rage')
    emit('src/rage/math/mat33.cpp', ['float flushRotationVmx(', 'void mat33RotationNormalizedAxis(', 'void mat33RotateX(', 'void mat33FromEuler('], 'rage')
    emit('src/rage/math/swf_matrix.cpp', ['void swfConcatMatrix(', 'void swfMakeRotationMatrix('], 'rage')
    emit('src/physics/ph_physics.cpp', ['void ph_BuildRotationMatrixX(', 'void ph_BuildRotationMatrixY(', 'static float phFlushVmx(', 'static float phDotVmx(', 'void phMatrix_RotateZ(', 'void phMatrix_TransposeMultiply3x4('])
    emit('src/graphics/fx_effects.cpp', ['uint32_t* PackClampedColorARGB8('])
    emit('src/crt/memory.c', ['void* memcpy(void* dst, const void* src, size_t count)\n', 'void* crtBlkmov('])
    result.append('}\n')
    return ''.join(result)


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--root', type=Path, required=True)
    p.add_argument('--output', type=Path, required=True)
    args = p.parse_args()
    content = extract(args.root)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    if not args.output.exists() or args.output.read_text() != content:
        args.output.write_text(content)
