"""Focused host tests for MetalFX Temporal Upscaling math, reprojection,
state transitions, and AOT camera hook staging."""
from pathlib import Path
import subprocess
import tempfile
import unittest

from tests import _build
from tools import config, recomp_camera, recomp_ui

HARNESS_C = r"""
#include "metal_temporal.h"
#include "metal_cache.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static void assert_near(float a, float b, float tol) {
    if (!(fabsf(a - b) <= tol)) {
        fprintf(stderr, "assert_near failed: got %.6f expected %.6f (tol %.6f)\n", a, b, tol);
        assert(0);
    }
}

static PSMetalCameraPose make_pose(float x, float y, float z, float yaw,
                                   float fov, uint32_t w, uint32_t h) {
    PSMetalCameraPose p;
    memset(&p, 0, sizeof p);
    float c = cosf(yaw), s = sinf(yaw);
    p.matrix[0] = c;  p.matrix[2] = -s;
    p.matrix[5] = 1.0f;
    p.matrix[8] = s;  p.matrix[10] = c;
    p.matrix[12] = x; p.matrix[13] = y; p.matrix[14] = z; p.matrix[15] = 1.0f;
    p.fov = fov;
    p.nearZ = 0.1f;
    p.farZ = 1000.0f;
    p.width = w;
    p.height = h;
    p.valid = 1u;
    return p;
}

static void project_world(const PSMetalCameraPose *cam, float wx, float wy, float wz,
                          float jx, float jy, float *uOut, float *vOut, float *zOut) {
    float dx = wx - cam->matrix[12];
    float dy = wy - cam->matrix[13];
    float dz = wz - cam->matrix[14];
    // world -> view (row-vector transpose of rigid camera-to-world basis)
    float vx = dx * cam->matrix[0] + dy * cam->matrix[1] + dz * cam->matrix[2];
    float vy = dx * cam->matrix[4] + dy * cam->matrix[5] + dz * cam->matrix[6];
    float vz = dx * cam->matrix[8] + dy * cam->matrix[9] + dz * cam->matrix[10];
    float aspect = (cam->aspect > 0.0f) ? cam->aspect : ((float)cam->width / (float)cam->height);
    float yS = cosf(cam->fov * 0.5f) / sinf(cam->fov * 0.5f);
    float xS = yS / aspect;
    float q = cam->farZ / (cam->farZ - cam->nearZ);
    float ndcX = (vx * xS) / vz;
    float ndcY = (vy * yS) / vz;
    float ndcZ = (vz * q - q * cam->nearZ) / vz;
    *uOut = 0.5f + 0.5f * ndcX + jx / cam->width;
    *vOut = 0.5f - 0.5f * ndcY + jy / cam->height;
    *zOut = ndcZ;
}

static void check_motion(const PSMetalCameraPose *curr, const PSMetalCameraPose *prev,
                         const PSMetalCameraReproj *p, float wx, float wy, float wz) {
    float u, v, z, pu, pv, pz;
    project_world(curr, wx, wy, wz, p->jCurrX, p->jCurrY, &u, &v, &z);
    project_world(prev, wx, wy, wz, 0, 0, &pu, &pv, &pz);
    PSCameraVector mv = PSCameraMotion(p, u*p->activeW - 0.5f, v*p->activeH - 0.5f,
                                       fmaxf(p->q - z, 1e-6f));
    assert_near(mv.x, (pu - u)*p->activeW + p->jCurrX, 1e-3f);
    assert_near(mv.y, (pv - v)*p->activeH + p->jCurrY, 1e-3f);
}

int main(void) {
    // 1. Log2 and WWDC22 mip bias.
    assert_near(PSMetalLog2f(0.5f), -1.0f, 1e-4f);
    assert_near(PSMetalLog2f(0.25f), -2.0f, 1e-4f);
    assert_near(PSMetalLog2f(1.0f), 0.0f, 1e-4f);
    assert_near(PSMetalLog2f(2.0f), 1.0f, 1e-4f);
    assert_near(PSMetalTemporalMipBias(1311, 2622), -2.0f, 1e-4f);
    assert_near(PSMetalTemporalMipBias(2622, 2622), 0.0f, 1e-6f);

    // 2. Halton jitter phase count, range, and sign convention.
    assert(PSMetalJitterPhaseCount(1280, 720, 1280, 720) == 8u);
    assert(PSMetalJitterPhaseCount(1000, 500, 1500, 750) == 18u);
    assert(PSMetalJitterPhaseCount(1311, 603, 2622, 1206) == 32u);
    float sumX = 0.0f, sumY = 0.0f;
    for (uint32_t i = 0; i < 32u; ++i) {
        float jx, jy;
        PSMetalJitterSample(i, 1311, 603, 2622, 1206, &jx, &jy);
        assert(jx >= -0.5f && jx <= 0.5f);
        assert(jy >= -0.5f && jy <= 0.5f);
        sumX += jx; sumY += jy;
    }
    assert(fabsf(sumX / 32.0f) < 0.05f);
    assert(fabsf(sumY / 32.0f) < 0.05f);

    // 3. Motion sign convention: Velomap NDC delta (+20/W, -20/H) means moving right/down by +10 px => (-10, -10).
    float mx, my;
    mx = PSObjectMotionX(20.0f / 1311.0f, 1311, 0, 0);
    my = PSObjectMotionY(-20.0f / 603.0f, 603, 0, 0);
    assert_near(mx, -10.0f, 1e-4f);
    assert_near(my, -10.0f, 1e-4f);
    // The same jitter cancels on stationary rigid and skinned surfaces.
    assert_near(PSObjectMotionX(1.0f/1311, 1311, 0.25f, -0.25f), 0, 1e-6f);
    assert_near(PSObjectMotionY(-1.0f/603, 603, 0.25f, -0.25f), 0, 1e-6f);
    assert(PSObjectDepthMatch(4.01f, 4, 0.02f));
    assert(PSObjectDepthMatch(3.99f, 4, -0.02f));
    assert(!PSObjectDepthMatch(10, 4, -0.02f)); // background next to a weapon
    assert(!PSObjectDepthMatch(2, 4, 0.02f));   // occluder in front
    assert(!PSObjectDepthMatch(4, 0, 0));      // no object coverage
    assert(!PSObjectDepthMatch(4, 4, 0));      // invalid footprint
    assert(!PSObjectDepthMatch(4, NAN, 0.02f));
    // At a skinned silhouette the adjacent texel can be a different mesh
    // at the same depth, or another layer behind the animated character.
    assert(PSObjectNeighborMatches(4, 4.01f, -0.02f, -0.03f));
    assert(!PSObjectNeighborMatches(4, 4.01f, 0.02f, -0.03f));
    assert(!PSObjectNeighborMatches(4, 8, -0.02f, -0.03f));
    assert(sizeof(PSMetalCameraReproj) == 96);
    PSDxbcShaderInfo mesh = {.vs_input_count = 1, .vs_inputs = {
        {.name = "POSITION"}, {.name = "BLENDWEIGHT"}}};
    assert(PSVelocityMeshSign(&mesh) == 1);
    mesh.vs_input_count = 2;
    assert(PSVelocityMeshSign(&mesh) == -1);
    PSD3D11Tex2DDesc vel = {.Width=656, .Height=302, .MipLevels=1, .ArraySize=1,
                          .SampleCount=1, .Format=PS_FMT_R8G8B8A8_UNORM};
    PSD3D11PipelineState velocityPass = {.rtv_count=1, .rtv={1},
        .vs_cb = {[0]=1, [3]=2, [12]=3, [13]=4}};
    assert(PSMetalVelocityTarget(&vel, &velocityPass, 1311, 603));
    velocityPass.vs_cb[13] = 0;
    assert(!PSMetalVelocityTarget(&vel, &velocityPass, 1311, 603));
    velocityPass.vs_cb[13] = 4;
    assert(!PSMetalVelocityTarget(&vel, &velocityPass, 1280, 720));
    velocityPass.rtv_count = 2;
    velocityPass.rtv[1] = 2;
    assert(!PSMetalVelocityTarget(&vel, &velocityPass, 1311, 603));

    // 4. Reprojection kernel: stationary camera across all 32 jitter phases => exact 0 motion.
    PSMetalCameraPose cam0 = make_pose(1.5f, 2.0f, -3.0f, 0.2f, 1.0f, 1311, 603);
    for (uint32_t i = 0; i < 32u; ++i) {
        float jx, jy;
        PSMetalJitterSample(i, 1311, 603, 2622, 1206, &jx, &jy);
        PSMetalCameraReproj rp;
        assert(PSMetalBuildCameraReproj(&cam0, &cam0, 1311, 603, jx, jy, &rp));
        for (int col = 0; col <= 1310; col += 655) {
            for (int row = 0; row <= 602; row += 301) {
                PSCameraVector mv = PSCameraMotion(&rp, col, row, rp.q - 1.0f);
                assert_near(mv.x, 0.0f, 1e-3f);
                assert_near(mv.y, 0.0f, 1e-3f);
            }
        }
    }

    // 5. Reprojection kernel: moving + yawing + jittered camera matches unjittered prev-curr.
    PSMetalCameraPose prev = make_pose(0.0f, 0.0f, 0.0f, -0.05f, 1.0f, 1311, 603);
    PSMetalCameraPose curr = make_pose(0.15f, -0.05f, 0.08f, 0.07f, 1.0f, 1311, 603);
    PSMetalCameraReproj rp;
    float jx = 0.25f, jy = -0.166667f;
    assert(PSMetalBuildCameraReproj(&curr, &prev, 1311, 603, jx, jy, &rp));
    const float pts[4][3] = {{0.0f, 0.0f, 2.0f}, {0.4f, -0.3f, 4.0f}, {-1.5f, 1.2f, 12.0f}, {3.0f, 2.0f, 80.0f}};
    for (int k = 0; k < 4; ++k)
        check_motion(&curr, &prev, &rp, pts[k][0], pts[k][1], pts[k][2]);
    PSMetalCameraPose wide = curr;
    wide.fov = 1.12f;
    wide.aspect = 2.0f;
    assert(PSMetalBuildCameraReproj(&wide, &prev, 1311, 603, jx, jy, &rp));
    for (int k = 0; k < 4; ++k)
        check_motion(&wide, &prev, &rp, pts[k][0], pts[k][1], pts[k][2]);
    // A point behind the previous camera cannot supply a motion vector.
    PSMetalCameraPose ahead = curr;
    ahead.matrix[14] += 1.0f;
    assert(PSMetalBuildCameraReproj(&curr, &ahead, 1311, 603, jx, jy, &rp));
    PSCameraVector clipped = PSCameraMotion(&rp, 655, 301, rp.qNear / 0.5f);
    assert(clipped.x == 0 && clipped.y == 0);

    // 6. Scale/padding/aspect validation.
    assert(PSMetalTemporalConfigValid(1312, 604, 1311, 603, 2622, 1206, 1.0f, 3.0f));
    assert(PSMetalTemporalConfigValid(1280, 720, 1280, 720, 2144, 1206, 1.0f, 3.0f));
    assert(!PSMetalTemporalConfigValid(2622, 1206, 2622, 1206, 2622, 1206, 1.0f, 3.0f)); // native
    assert(!PSMetalTemporalConfigValid(800, 452, 800, 450, 2622, 1206, 1.0f, 3.0f));    // >3x + aspect mismatch
    assert(!PSMetalTemporalConfigValid(1311, 603, 1312, 604, 2622, 1206, 1.0f, 3.0f));  // content > backing

    // 7. Camera cut detection.
    assert(!PSMetalCameraCut(&curr, &prev));
    PSMetalCameraPose teleport = make_pose(10.0f, 0.0f, 0.0f, 0.07f, 1.0f, 1311, 603);
    assert(PSMetalCameraCut(&teleport, &curr));
    PSMetalCameraPose snap = make_pose(0.15f, -0.05f, 0.08f, 1.5f, 1.0f, 1311, 603);
    assert(PSMetalCameraCut(&snap, &curr));
    PSMetalCameraPose zoom = make_pose(0.15f, -0.05f, 0.08f, 0.07f, 0.5f, 1311, 603);
    assert(PSMetalCameraCut(&zoom, &curr));

    // 8. Native HUD viewport/scissor scaling.
    double ox, oy, ow, oh;
    PSMetalScaleViewport(10, 20, 100, 50, 1311, 603, 2622, 1206, &ox, &oy, &ow, &oh);
    assert_near((float)ox, 20.0f, 1e-4f);
    assert_near((float)oy, 40.0f, 1e-4f);
    assert_near((float)ow, 200.0f, 1e-4f);
    assert_near((float)oh, 100.0f, 1e-4f);
    uint32_t sx, sy, sw, sh;
    assert(PSMetalScaleScissor(-5, 10, 1400, 603, 1311, 603, 2622, 1206, &sx, &sy, &sw, &sh));
    assert(sx == 0 && sy == 20 && sw == 2622 && sh == 1186);
    assert(!PSMetalScaleScissor(100, 100, 100, 200, 1311, 603, 2622, 1206, &sx, &sy, &sw, &sh));

    // The title/loading frame and world follow the same padded color -> quad
    // -> unpadded gamma source -> swapchain path. No camera is needed for UI.
    assert(PSMetalSceneExtent(1312, 604, 1311, 603));
    assert(PSMetalSceneExtent(1311, 603, 1311, 603));
    assert(!PSMetalSceneExtent(656, 302, 1311, 603));
    assert(!PSMetalSceneExtent(1316, 608, 1311, 603));
    assert(PSMetalNativeExtent(1312, 1311, 2622) == 2624);
    assert(PSMetalNativeExtent(604, 603, 1206) == 1208);
    assert(PSMetalNativeExtent(1311, 1311, 2622) == 2622);
    assert(PSMetalNativeExtent(720, 720, 1206) == 1206);
    PSD3D11PipelineState draw = {.rtv_count = 1, .rtv = {1}, .dsv = 2};
    PSD3D11DepthStencilDesc ds = {0};
    PSDxbcShaderInfo ui = {.shader_role = PS_DXBC_ROLE_UI_PS, .srv_mask = 1};
    PSDxbcShaderInfo quad = {.srv_mask = 1};
    PSDxbcShaderInfo tone = {.shader_role = PS_DXBC_ROLE_TONEMAP_PS, .srv_mask = 1};
    PSDxbcShaderInfo gamma = {.srv_mask = 3, .ld_srv_mask = 1,
        .srv_dim = {PS_DXBC_DIM_TEXTURE2D, PS_DXBC_DIM_TEXTURE1DARRAY}};
    assert(PSMetalCanComposite(&draw, &ds, &ui));
    assert(!PSMetalCanComposite(&draw, NULL, &ui));
    ds.DepthEnable = 1;
    assert(!PSMetalCanComposite(&draw, &ds, &ui));
    // The guest pass can restore its own padded color before applying
    // depth/stencil tests or a partial guest viewport.
    draw.vp_count = 1;
    draw.vp[0].Width = 1311;
    draw.vp[0].Height = 603;
    assert(PSMetalCanMergeRestore(&draw, 0, 1312, 604, 1312, 604));
    assert(!PSMetalCanMergeRestore(&draw, 0, 1312, 604, 1311, 604));
    assert(!PSMetalCanMergeRestore(&draw, 0, 1312, 604, 1312, 603));
    assert(!PSMetalCanMergeRestore(&draw, 0, 1312, 604, 0, 0));
    assert(!PSMetalCanMergeRestore(&draw, 1, 1312, 604, 1312, 604));
    ds.DepthEnable = 0;
    ds.StencilEnable = 1;
    assert(!PSMetalCanComposite(&draw, &ds, &ui));
    assert(PSMetalCanMergeRestore(&draw, 0, 1312, 604, 1312, 604));
    draw.dsv = 0;
    assert(PSMetalCanComposite(&draw, NULL, &tone));
    draw.rtv_count = 2;
    assert(PSMetalCanMergeRestore(&draw, 0, 1312, 604, 0, 0));
    draw.rtv[1] = 3;
    assert(!PSMetalCanComposite(&draw, NULL, &tone));
    assert(!PSMetalCanMergeRestore(&draw, 0, 1312, 604, 0, 0));
    int menu = PSMetalNativeColorDraw(&ui, 0, 0, 0);
    int scene = PSMetalNativeColorDraw(&tone, 0, 0, 1);
    assert(menu && scene);
    assert(!PSMetalNativeColorDraw(&tone, 0, 0, 0));
    assert(PSMetalNativeColorDraw(&ui, scene, 0, 0));
    assert(PSMetalNativeColorDraw(&quad, 0, menu, 0));
    assert(PSMetalNativeColorDraw(&quad, 0, scene, 0));
    assert(!PSMetalNativeColorDraw(&quad, 0, 0, 0)); // unrelated same-size RT
    // Only the first blended native draw needs to bring across guest pixels.
    assert(PSMetalNeedsNativeBackground(0, 0, 0));
    assert(!PSMetalNeedsNativeBackground(menu, 0, 0)); // load prior UI
    assert(!PSMetalNeedsNativeBackground(0, scene, 0)); // resolved HDR
    assert(!PSMetalNeedsNativeBackground(0, 0, 1)); // full color clear
    assert(!PSMetalNeedsNativeBackground(0, scene, 1));
    assert(PSMetalGammaDraw(&gamma));
    gamma.ld_srv_mask = 0;
    assert(!PSMetalGammaDraw(&gamma));

    // 9. Frame state machine: first world frame resets, steady frame keeps history,
    //    non-3D menu gap rearms reset.
    PSMetalTemporalState st;
    memset(&st, 0, sizeof st);
    PSMetalTemporalConfigure(&st, 1311, 603, 2622, 1206, 1, 1, 3);
    assert(st.enabled && !st.scalerReady);
    PSMetalTemporalBeginWorldFrame(&st, &prev);
    assert(st.resetPending == 1u);
    st.resolvedThisFrame = 1u;
    st.resetPending = 0u;
    PSMetalTemporalEndFrame(&st);
    assert(!st.resolvedThisFrame);
    PSMetalTemporalBeginWorldFrame(&st, &curr);
    assert(st.resetPending == 0u);
    assert(st.stats.cameraCuts == 0u);
    // A missed resolve must not suppress FXAA or reuse stale motion next frame.
    PSMetalTemporalEndFrame(&st);
    assert(!st.resolvedThisFrame && st.resetPending && !st.prevHadWorld);
    PSMetalTemporalBeginWorldFrame(&st, &curr);
    st.resolvedThisFrame = 1u;
    st.resetPending = 0u;
    PSMetalTemporalEndFrame(&st);
    // Simulate a loading/title frame with no world scene.
    PSMetalTemporalEndFrame(&st);
    assert(st.resetPending == 1u);
    PSMetalTemporalBeginWorldFrame(&st, &teleport);
    assert(st.resetPending == 1u);

    // Switch through native and back to a custom scale. Old history must not
    // survive a resize.
    unsigned worlds = st.stats.worldFrames;
    st.scalerReady = st.resolvedThisFrame = 1;
    PSMetalTemporalConfigure(&st, 2622, 1206, 2622, 1206, 1, 1, 3);
    assert(!st.enabled && !st.scalerReady && !st.resolvedThisFrame && !st.prevCam.valid);
    assert(!st.jitterX && !st.jitterY && !st.mipBias && st.stats.worldFrames == worlds);
    PSMetalTemporalConfigure(&st, 1495, 687, 2622, 1206, 1, 1, 3);
    assert(st.enabled && st.activeW == 1495 && st.activeH == 687 && st.outputW == 2622);
    assert(st.resetPending && !st.prevHadWorld && !st.currHasWorld);
    PSMetalTemporalConfigure(&st, 1495, 687, 1495, 687, 0, 1, 3);
    assert(!st.enabled && st.outputW == 1495 && st.outputH == 687);
    // Gameplay diagnostics use the camera marker even with MetalFX off.
    PSMetalTemporalBeginWorldFrame(&st, &curr);
    assert(st.currHasWorld);
    PSMetalTemporalEndFrame(&st);
    assert(!st.currHasWorld);

    puts("OK");
    return 0;
}
"""


class MetalTemporalTests(unittest.TestCase):
    def test_temporal_math_and_arm64_freestanding(self):
        if not _build.CLANG:
            self.skipTest("clang not found")
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            src = tmp / "temporal_test.c"
            exe = tmp / "temporal_test.exe"
            ios_src = tmp / "temporal_ios.c"
            ios_obj = tmp / "temporal_ios.o"
            src.write_text(HARNESS_C, encoding="ascii")
            ios_src.write_text('#include "metal_temporal.h"\nfloat ps_probe(uint32_t w, uint32_t o){return PSMetalTemporalMipBias(w,o);}\n',
                               encoding="ascii")
            _build.run_parallel([
                _build.host_cmd((src,), exe, opt="-O2", includes=(config.SRC_GRAPHICS,)),
                _build.ios_obj_cmd(ios_src, ios_obj, includes=(config.SRC_GRAPHICS,)),
            ])
            run = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, f"{run.stdout}\n{run.stderr}")
            self.assertEqual(run.stdout.strip(), "OK")

    def test_recomp_camera_staging_and_drift_guard(self):
        with self.assertRaises(ValueError):
            recomp_camera.specialize("void F_140ae7ab0(CPU *c) { }", "140ae7ab0")
        if not (config.GEN_DIR / "funcs.h").is_file():
            self.skipTest("build/recomp/gen not present")
        with tempfile.TemporaryDirectory() as td:
            ui = recomp_ui.stage(config.GEN_DIR, Path(td) / "ui")
            cam = recomp_camera.stage(config.GEN_DIR, Path(td) / "cam")
            self.assertEqual(len(cam), 3)
            self.assertFalse(set(ui) & set(cam))
            for path in cam.values():
                text = path.read_text(encoding="utf-8")
                self.assertIn('#include "scholar_camera.h"', text)


if __name__ == "__main__":
    unittest.main()
