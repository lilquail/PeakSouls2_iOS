"""Focused host tests for MetalFX Temporal Upscaling math, reprojection,
state transitions, and AOT camera hook staging."""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import subprocess
import tempfile
import unittest

from tools import config, recomp_camera, recomp_ui

HARNESS_C = r"""
#include "metal_temporal.h"
#include "metal_cache.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static void assert_near(float a, float b, float tol) {
    if (fabsf(a - b) > tol) {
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
    float clipJx, clipJy;
    PSMetalJitterClipOffset(jx, jy, cam->width, cam->height, &clipJx, &clipJy);
    float ndcX = (vx * xS) / vz + clipJx;
    float ndcY = (vy * yS) / vz + clipJy;
    float ndcZ = (vz * q - q * cam->nearZ) / vz;
    *uOut = 0.5f + 0.5f * ndcX;
    *vOut = 0.5f - 0.5f * ndcY;
    *zOut = ndcZ;
}

static void eval_reproj_kernel(const PSMetalCameraReproj *p, float u, float v, float z,
                               float *mvX, float *mvY) {
    float ndcX = (2.0f * u - 1.0f) - p->currClipJitterX;
    float ndcY = (1.0f - 2.0f * v) - p->currClipJitterY;
    float denom = p->currQ - z;
    if (denom < 1e-6f) denom = 1e-6f;
    float viewZ = p->currQNear / denom;
    float cvx = ndcX * viewZ * p->currInvXScale;
    float cvy = ndcY * viewZ * p->currInvYScale;
    float cvz = viewZ;
    const float *m = p->currToPrevView;
    float pvx = cvx * m[0] + cvy * m[4] + cvz * m[8]  + m[12];
    float pvy = cvx * m[1] + cvy * m[5] + cvz * m[9]  + m[13];
    float pvz = cvx * m[2] + cvy * m[6] + cvz * m[10] + m[14];
    float pu = 0.5f + 0.5f * (pvx * p->prevXScale / pvz);
    float pvc = 0.5f - 0.5f * (pvy * p->prevYScale / pvz);
    *mvX = (pu - u) * p->activeW + p->jCurrX;
    *mvY = (pvc - v) * p->activeH + p->jCurrY;
}

int main(void) {
    // 1. Log2 and WWDC22 mip bias.
    assert_near(PSMetalLog2f(0.5f), -1.0f, 1e-4f);
    assert_near(PSMetalLog2f(0.25f), -2.0f, 1e-4f);
    assert_near(PSMetalLog2f(1.0f), 0.0f, 1e-4f);
    assert_near(PSMetalLog2f(2.0f), 1.0f, 1e-4f);
    assert_near(PSMetalTemporalMipBias(1311, 2622), -2.0f, 1e-4f);
    assert_near(PSMetalSpatialMipBias(1311, 2622), -1.0f, 1e-4f);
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

    // 3. Motion sign convention: object moving +10 right, +10 down => (-10, -10).
    float mx, my;
    PSMetalUnjitterMotion(100.0f, 200.0f, 110.0f, 210.0f, 0.0f, 0.0f, 0.0f, 0.0f, &mx, &my);
    assert_near(mx, -10.0f, 1e-5f);
    assert_near(my, -10.0f, 1e-5f);
    // Stationary point with jitter shift from -0.25 to +0.25 cancels to 0.
    PSMetalUnjitterMotion(99.75f, 199.75f, 100.25f, 200.25f, 0.25f, 0.25f, -0.25f, -0.25f, &mx, &my);
    assert_near(mx, 0.0f, 1e-5f);
    assert_near(my, 0.0f, 1e-5f);
    // Velomap NDC delta (+20/W, -20/H) means moving right/down by +10 px => (-10, -10).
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
    assert(sizeof(PSMetalCameraReproj) == 128);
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
        float jx, jy, u, v, z;
        PSMetalJitterSample(i, 1311, 603, 2622, 1206, &jx, &jy);
        PSMetalCameraReproj rp;
        assert(PSMetalBuildCameraReproj(&cam0, &cam0, 1311, 603, jx, jy, &rp));
        project_world(&cam0, 2.2f, 1.6f, 5.0f, jx, jy, &u, &v, &z);
        eval_reproj_kernel(&rp, u, v, z, &mx, &my);
        assert_near(mx, 0.0f, 1e-3f);
        assert_near(my, 0.0f, 1e-3f);
    }

    // 5. Reprojection kernel: moving + yawing + jittered camera matches unjittered prev-curr.
    PSMetalCameraPose prev = make_pose(0.0f, 0.0f, 0.0f, -0.05f, 1.0f, 1311, 603);
    PSMetalCameraPose curr = make_pose(0.15f, -0.05f, 0.08f, 0.07f, 1.0f, 1311, 603);
    PSMetalCameraReproj rp;
    float jx = 0.25f, jy = -0.166667f;
    assert(PSMetalBuildCameraReproj(&curr, &prev, 1311, 603, jx, jy, &rp));
    const float pts[4][3] = {{0.0f, 0.0f, 2.0f}, {0.4f, -0.3f, 4.0f}, {-1.5f, 1.2f, 12.0f}, {3.0f, 2.0f, 80.0f}};
    for (int k = 0; k < 4; ++k) {
        float uJ, vJ, zJ, uC, vC, zC, uP, vP, zP;
        project_world(&curr, pts[k][0], pts[k][1], pts[k][2], jx, jy, &uJ, &vJ, &zJ);
        project_world(&curr, pts[k][0], pts[k][1], pts[k][2], 0.0f, 0.0f, &uC, &vC, &zC);
        project_world(&prev, pts[k][0], pts[k][1], pts[k][2], 0.0f, 0.0f, &uP, &vP, &zP);
        eval_reproj_kernel(&rp, uJ, vJ, zJ, &mx, &my);
        assert_near(mx, (uP - uC) * 1311.0f, 1e-3f);
        assert_near(my, (vP - vC) * 603.0f, 1e-3f);
    }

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
    ds.DepthEnable = 0;
    ds.StencilEnable = 1;
    assert(!PSMetalCanComposite(&draw, &ds, &ui));
    draw.dsv = 0;
    assert(PSMetalCanComposite(&draw, NULL, &tone));
    draw.rtv_count = 2;
    draw.rtv[1] = 3;
    assert(!PSMetalCanComposite(&draw, NULL, &tone));
    int menu = PSMetalNativeColorDraw(&ui, 0, 0, 0);
    int scene = PSMetalNativeColorDraw(&tone, 0, 0, 1);
    assert(menu && scene);
    assert(!PSMetalNativeColorDraw(&tone, 0, 0, 0));
    assert(PSMetalNativeColorDraw(&ui, scene, 0, 0));
    assert(PSMetalNativeColorDraw(&quad, 0, menu, 0));
    assert(PSMetalNativeColorDraw(&quad, 0, scene, 0));
    assert(!PSMetalNativeColorDraw(&quad, 0, 0, 0)); // unrelated same-size RT
    assert(PSMetalGammaDraw(&gamma));
    gamma.ld_srv_mask = 0;
    assert(!PSMetalGammaDraw(&gamma));

    // A camera turn can switch the final color path on consecutive frames.
    // Keep MV until the user switches it off or no current resolve exists.
    for (unsigned frame = 0; frame < 8; ++frame) {
        int gammaReady = frame & 1u;
        PSMetalPresentPass normal = gammaReady ? PSMetalPresentGamma : PSMetalPresentColor;
        assert(PSMetalChoosePresentPass(0, 1, 1, gammaReady) == PSMetalPresentMotion);
        assert(PSMetalChoosePresentPass(0, 0, 1, gammaReady) == normal);
        assert(PSMetalChoosePresentPass(0, 1, 0, gammaReady) == normal);
        assert(PSMetalChoosePresentPass(1, 1, 1, gammaReady) == PSMetalPresentMovie);
    }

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

    // Switch through native and back to a custom scale. Neither the old
    // history nor a motion view from a prior frame can survive a resize.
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

    puts("OK");
    return 0;
}
"""


class MetalTemporalTests(unittest.TestCase):
    def test_temporal_math_and_arm64_freestanding(self):
        clang = config.find_clang()
        if not clang:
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
            cmds = [
                [str(clang), "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                 f"-I{config.SRC_GRAPHICS}", str(src), "-o", str(exe)],
                [str(clang), "-target", config.TARGET_IOS, "-ffreestanding", "-Oz",
                 "-Wall", "-Wextra", "-Werror", "-std=gnu11",
                 f"-I{config.SRC_GRAPHICS}", "-c", str(ios_src), "-o", str(ios_obj)],
            ]
            with ThreadPoolExecutor(max_workers=2) as pool:
                for res in pool.map(lambda c: subprocess.run(c, capture_output=True, text=True), cmds):
                    self.assertEqual(res.returncode, 0, f"{res.stdout}\n{res.stderr}")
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
