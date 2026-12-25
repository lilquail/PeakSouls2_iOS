// Scholar camera projection jitter, velocity-gate, and AA hooks for
// MetalFX Temporal Upscaling. Mirrors scholar_ui.h's staged AOT pattern:
// the guest image stays untouched and stock behavior is bit-identical when off.
#ifndef PEAKSOULS_SCHOLAR_CAMERA_H
#define PEAKSOULS_SCHOLAR_CAMERA_H

#include <stdint.h>

void PSRecompWorldCameraBegin(uint64_t cam_va);
int  PSRecompCameraJitterXY(uint64_t cam_va, float *jx_out, float *jy_out);
uint8_t PSRecompVelocityGate(int inner, uint8_t stock_enabled);
int  PSRecompSkipFXAA(void);

#endif
