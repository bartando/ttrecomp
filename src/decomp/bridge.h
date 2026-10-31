#pragma once
#include <cstddef>
#include <cstdint>

// All lifted code is compiled from TT_DECOMP_DIR at build time, isolated from
// both the host CRT and the generated guest entry points.
namespace tabletennis::decomp {
namespace rage {
void swfConcatMatrix(float*, const float*, const float*);
void swfMakeRotationMatrix(float*, float);
void cosSin(float*, float*, double);
void mat44ComposeAffineInPlace(void*, const void*);
bool mat44InverseAffine(float*, const float*);
bool mat44InverseAffineInPlace(float*);
void mat44TransformPoint(const float*, const float*, float*);
void mat44TransformVector(float*, const float*, const float*);
void mat33FromEuler(float*, const float*);
void mat33RotateX(float*, double);
void mat33RotationNormalizedAxis(float*, const float*, double);
}
void ph_BuildRotationMatrixX(float*, double);
void ph_BuildRotationMatrixY(float*, double);
void phMatrix_RotateZ(float*, double);
void phMatrix_TransposeMultiply3x4(float*, const float*);
double crt_sin(double);
double crt_cos(double);
double crt_floor(double);
struct fxVector4 { float x, y, z, w; };
uint32_t* PackClampedColorARGB8(uint32_t*, const fxVector4*);
void* memcpy(void*, const void*, size_t);
void* crtBlkmov(void*, const void*, size_t);
extern thread_local uint32_t g_affineXYZMask[4];
extern thread_local uint32_t g_affineHomogeneousW[4];
extern thread_local float g_colorClampMin, g_colorClampMax, g_alphaMultiplier;
}
