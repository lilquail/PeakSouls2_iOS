"""Tests for the freestanding C11 SM4/SM5 DXBC-to-MSL translator (src/graphics/dxbc_msl.c)."""
from concurrent.futures import ThreadPoolExecutor
import ctypes
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile
from types import SimpleNamespace
import unittest

from tools.config import ROOT, SRC_GRAPHICS as GRAPHICS, find_clang, find_fxc

MOCK_METAL_STDLIB = r"""
#pragma once
#include <cstdint>
using uint = uint32_t;
#define vertex
#define fragment
#define constant const

namespace metal {
using float2 = float __attribute__((ext_vector_type(2)));
using float3 = float __attribute__((ext_vector_type(3)));
using float4 = float __attribute__((ext_vector_type(4)));
using int2   = int32_t __attribute__((ext_vector_type(2)));
using int3   = int32_t __attribute__((ext_vector_type(3)));
using int4   = int32_t __attribute__((ext_vector_type(4)));
using uint2  = uint32_t __attribute__((ext_vector_type(2)));
using uint3  = uint32_t __attribute__((ext_vector_type(3)));
using uint4  = uint32_t __attribute__((ext_vector_type(4)));

inline float2 _mk_float2(float a) { return float2{a,a}; }
inline float2 _mk_float2(float a, float b) { return float2{a,b}; }
inline float2 _mk_float2(int2 v) { return float2{(float)v.x,(float)v.y}; }
inline float2 _mk_float2(uint2 v) { return float2{(float)v.x,(float)v.y}; }
inline float3 _mk_float3(float a) { return float3{a,a,a}; }
inline float3 _mk_float3(float a, float b, float c) { return float3{a,b,c}; }
inline float3 _mk_float3(int3 v) { return float3{(float)v.x,(float)v.y,(float)v.z}; }
inline float3 _mk_float3(uint3 v) { return float3{(float)v.x,(float)v.y,(float)v.z}; }
inline float4 _mk_float4(float a) { return float4{a,a,a,a}; }
inline float4 _mk_float4(float a, float b, float c, float d) { return float4{a,b,c,d}; }
inline float4 _mk_float4(int4 v) { return float4{(float)v.x,(float)v.y,(float)v.z,(float)v.w}; }
inline float4 _mk_float4(uint4 v) { return float4{(float)v.x,(float)v.y,(float)v.z,(float)v.w}; }
inline int2 _mk_int2(int32_t a) { return int2{a,a}; }
inline int2 _mk_int2(int32_t a, int32_t b) { return int2{a,b}; }
inline int2 _mk_int2(float2 v) { return int2{(int32_t)v.x,(int32_t)v.y}; }
inline int3 _mk_int3(int32_t a) { return int3{a,a,a}; }
inline int3 _mk_int3(int32_t a, int32_t b, int32_t c) { return int3{a,b,c}; }
inline int3 _mk_int3(float3 v) { return int3{(int32_t)v.x,(int32_t)v.y,(int32_t)v.z}; }
inline int4 _mk_int4(int32_t a) { return int4{a,a,a,a}; }
inline int4 _mk_int4(int32_t a, int32_t b, int32_t c, int32_t d) { return int4{a,b,c,d}; }
inline int4 _mk_int4(float4 v) { return int4{(int32_t)v.x,(int32_t)v.y,(int32_t)v.z,(int32_t)v.w}; }
inline uint2 _mk_uint2(uint32_t a) { return uint2{a,a}; }
inline uint2 _mk_uint2(uint32_t a, uint32_t b) { return uint2{a,b}; }
inline uint2 _mk_uint2(int2 v) { return uint2{(uint32_t)v.x,(uint32_t)v.y}; }
inline uint2 _mk_uint2(float2 v) { return uint2{(uint32_t)v.x,(uint32_t)v.y}; }
inline uint3 _mk_uint3(uint32_t a) { return uint3{a,a,a}; }
inline uint3 _mk_uint3(uint32_t a, uint32_t b, uint32_t c) { return uint3{a,b,c}; }
inline uint3 _mk_uint3(float3 v) { return uint3{(uint32_t)v.x,(uint32_t)v.y,(uint32_t)v.z}; }
inline uint4 _mk_uint4(uint32_t a) { return uint4{a,a,a,a}; }
inline uint4 _mk_uint4(uint32_t a, uint32_t b, uint32_t c, uint32_t d) { return uint4{a,b,c,d}; }
inline uint4 _mk_uint4(float4 v) { return uint4{(uint32_t)v.x,(uint32_t)v.y,(uint32_t)v.z,(uint32_t)v.w}; }

template<typename To, typename From> inline To as_type(From v) {
    static_assert(sizeof(To) == sizeof(From), "as_type size mismatch");
    return __builtin_bit_cast(To, v);
}
template<typename T> inline T saturate(T x) { return x; }
template<typename T> inline T abs(T x) { return x; }
inline float fwidth(float x) { return x; }
template<typename T> inline T min(T a, T b) { return a; }
template<typename T> inline T max(T a, T b) { return a; }
template<typename T> inline T rsqrt(T x) { return x; }
template<typename T> inline T sqrt(T x) { return x; }
template<typename T> inline T log2(T x) { return x; }
template<typename T> inline T exp2(T x) { return x; }
template<typename T> inline T fract(T x) { return x; }
template<typename T> inline T floor(T x) { return x; }
template<typename T> inline T ceil(T x) { return x; }
template<typename T> inline T rint(T x) { return x; }
template<typename T> inline T trunc(T x) { return x; }
template<typename T> inline T sin(T x) { return x; }
template<typename T> inline T cos(T x) { return x; }
template<typename T> inline T sincos(T x, T &c) { c = x; return x; }
template<typename T> inline T fma(T a, T b, T c) { return a * b + c; }
template<typename T> inline T dfdx(T x) { return x; }
template<typename T> inline T dfdy(T x) { return x; }
template<typename T> inline T mulhi(T a, T b) { return a; }
inline float dot(float2 a, float2 b) { return a.x*b.x + a.y*b.y; }
inline float dot(float3 a, float3 b) { return a.x*b.x + a.y*b.y + a.z*b.z; }
inline float dot(float4 a, float4 b) { return a.x*b.x + a.y*b.y + a.z*b.z + a.w*b.w; }
template<typename T, typename C> inline T select(T a, T b, C) { return a; }
inline void discard_fragment() {}

struct level { float v; explicit level(float x) : v(x) {} explicit level(int x) : v((float)x) {} };
struct bias  { float v; explicit bias(float x) : v(x) {} };
struct sampler {};
template<typename T> bool is_null_texture(T) { return false; }
template<typename T> struct texture1d_array { float4 sample(sampler, float, uint) const { return float4{0,0,0,0}; } };
template<typename T> struct texture2d {
    float4 sample(sampler, float2) const { return float4{0,0,0,0}; }
    float4 sample(sampler, float2, level) const { return float4{0,0,0,0}; }
    float4 sample(sampler, float2, bias) const { return float4{0,0,0,0}; }
    float4 read(uint2, uint = 0) const { return float4{0,0,0,0}; }
};
template<typename T> struct texturecube {
    float4 sample(sampler, float3) const { return float4{0,0,0,0}; }
    float4 sample(sampler, float3, level) const { return float4{0,0,0,0}; }
};
template<typename T> struct texture3d {
    float4 sample(sampler, float3) const { return float4{0,0,0,0}; }
    float4 sample(sampler, float3, level) const { return float4{0,0,0,0}; }
};
template<typename T> struct depth2d {
    float sample_compare(sampler, float2, float) const { return 0.0f; }
    float sample_compare(sampler, float2, float, level) const { return 0.0f; }
};
}
"""

# Original HLSL shaders exercising every SM5 feature observed across DS2 SotFS.
DS2_FEATURE_HLSL = r"""
cbuffer SkinCB : register(b0) { float4 bones[32]; float4 clipPlane; };
cbuffer MatCB  : register(b1) { float4 tint; float4 params; };

Texture2D tex2d : register(t0);
TextureCube texCube : register(t1);
Texture3D texLut : register(t2);
Texture1DArray texGamma : register(t3);
Texture2D shadowMap : register(t4);
SamplerState sampLin : register(s0);
SamplerComparisonState sampCmp : register(s1);

struct SkinnedVSIn {
    float3 pos : POSITION;
    uint4  nrm : NORMAL;
    uint4  bi  : BLENDINDICES;
    float4 bw  : BLENDWEIGHT;
    int2   uv  : TEXCOORD0;
};

struct SkinnedVSOut {
    float4 pos  : SV_Position;
    float4 nrm  : TEXCOORD0;
    float2 uv   : TEXCOORD1;
    float  clip : SV_ClipDistance0;
};

SkinnedVSOut skinnedVS(SkinnedVSIn inp) {
    SkinnedVSOut o;
    int idx = (int)inp.bi.x * 3;
    float4 p = float4(inp.pos, 1.0f);
    float3 world = float3(dot(p, bones[idx]), dot(p, bones[idx + 1]), dot(p, bones[idx + 2]));
    o.pos = float4(world, 1.0f);
    o.nrm = (float4(inp.nrm) - 127.0f) / 127.0f;
    o.uv = float2(inp.uv) / 2048.0f;
    o.clip = dot(float4(world, 1.0f), clipPlane);
    return o;
}

struct MrtOut {
    float4 c0 : SV_Target0;
    float4 c1 : SV_Target1;
    float  d  : SV_Depth;
};

MrtOut complexPS(SkinnedVSOut inp, bool isFront : SV_IsFrontFace) {
    MrtOut o;
    float4 alb = tex2d.Sample(sampLin, inp.uv);
    if (alb.a < 0.1f) discard;
    float3 n = normalize(inp.nrm.xyz) * (isFront ? 1.0f : -1.0f);
    float4 env = texCube.SampleLevel(sampLin, n, 1.0f);
    float4 lut = texLut.Sample(sampLin, saturate(alb.rgb));
    float sh = shadowMap.SampleCmp(sampCmp, inp.uv, 0.5f);
    float4 ld = tex2d.Load(int3(int2(floor(inp.pos.xy)), 0));
    float s, c;
    sincos(params.x, s, c);
    float3 deriv = ddx(n) + ddy(n);
    float acc = 0.0f;
    [loop]
    for (int i = 0; i < (int)params.y; ++i) {
        acc += pow(max(alb.r, 0.001f), 2.2f) * 0.25f;
    }
    o.c0 = float4((alb.rgb * env.rgb + lut.rgb) * sh + deriv * s + acc * c, 1.0f) * tint;
    o.c1 = ld;
    o.d = saturate(inp.pos.z * 0.5f + 0.5f);
    return o;
}

float4 fullScreenVS(uint vid : SV_VertexID) : SV_Position {
    float2 p = float2((vid << 1) & 2, vid & 2);
    return float4(p * 2.0f - 1.0f, 0.0f, 1.0f);
}

float4 gammaPS(float4 pos : SV_Position) : SV_Target0 {
    float4 src = tex2d.Load(int3(int2(floor(pos.xy)), 0));
    float r = texGamma.SampleLevel(sampLin, float2(src.r, 0.0f), 0.0f).x;
    float g = texGamma.SampleLevel(sampLin, float2(src.g, 1.0f), 0.0f).x;
    float b = texGamma.SampleLevel(sampLin, float2(src.b, 2.0f), 0.0f).x;
    return float4(r, g, b, src.a);
}
"""

ATTR_RE = re.compile(r"\[\[[^\]]+\]\]")
VEC_CTOR_RE = re.compile(r"\b(float|int|uint)(2|3|4)\s*\(")


class DxbcMslTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.clang = find_clang()
        cls.fxc = find_fxc()
        if not cls.clang or not cls.fxc:
            raise unittest.SkipTest("Clang or fxc.exe not found")
        cls.td = tempfile.TemporaryDirectory()
        cls.tmp = Path(cls.td.name)

        # Build Win64 DLL wrapper that serializes PSDxbcShaderInfo directly from dxbc_msl.h
        wrapper = cls.tmp / "wrap.c"
        wrapper.write_text(
            '#include "dxbc_msl.h"\n'
            '#include <stdio.h>\n'
            '__declspec(dllexport) int wrap_to_msl(const void *d, size_t l, const char *e,'
            ' char *o, size_t c, size_t *ol, char *inf_json, size_t inf_cap, char *er, size_t ec) {\n'
            '  PSDxbcShaderInfo info;\n'
            '  int rc = PSDxbcToMsl(d, l, e, o, c, ol, inf_json ? &info : NULL, er, ec);\n'
            '  if (rc == 0 && inf_json && inf_cap) {\n'
            '    int n = snprintf(inf_json, inf_cap,\n'
            '      "{\\"stage\\":%u,\\"major\\":%u,\\"minor\\":%u,\\"cb_mask\\":%u,\\"srv_mask\\":%u,'\
            '\\"depth_srv_mask\\":%u,\\"ld_srv_mask\\":%u,\\"sampler_mask\\":%u,\\"rtv_mask\\":%u,'\
            '\\"vs_input_count\\":%u,\\"writes_depth\\":%u,\\"writes_clip_dist\\":%u,'\
            '\\"uses_vertex_id\\":%u,\\"uses_front_face\\":%u,\\"uses_position_in\\":%u,'\
            '\\"shader_role\\":%u,\\"has_mip_bias\\":%u,\\"cur_to_prev_slot\\":%u,'\
            '\\"cur_to_prev_offset\\":%u,\\"vs_inputs\\":[",\n'
            '      info.stage, info.major, info.minor, info.cb_mask, info.srv_mask,\n'
            '      info.depth_srv_mask, info.ld_srv_mask, info.sampler_mask, info.rtv_mask,\n'
            '      info.vs_input_count, info.writes_depth, info.writes_clip_dist,\n'
            '      info.uses_vertex_id, info.uses_front_face, info.uses_position_in,\n'
            '      info.shader_role, info.has_mip_bias, info.cur_to_prev_slot,\n'
            '      info.cur_to_prev_offset);\n'
            '    for (uint32_t i = 0; i < info.vs_input_count && n > 0 && (size_t)n < inf_cap; ++i) {\n'
            '      const PSDxbcInputAttr *a = &info.vs_inputs[i];\n'
            '      n += snprintf(inf_json + n, inf_cap - (size_t)n,\n'
            '        "%s{\\"name\\":\\"%s\\",\\"semantic_index\\":%u,\\"reg\\":%u,\\"sysval\\":%u,'\
            '\\"comp_type\\":%u,\\"mask\\":%u,\\"rw_mask\\":%u}",\n'
            '        i ? "," : "", a->name, a->semantic_index, a->reg, a->sysval, a->comp_type, a->mask, a->rw_mask);\n'
            '    }\n'
            '    if (n > 0 && (size_t)n < inf_cap) snprintf(inf_json + n, inf_cap - (size_t)n, "]}");\n'
            '  }\n'
            '  return rc;\n'
            '}\n',
            encoding="ascii",
        )
        cls.dll_path = cls.tmp / "dxbc_msl_test.dll"
        cls.arm64_obj = cls.tmp / "dxbc_msl_ios.o"
        (cls.tmp / "metal_stdlib").write_text(MOCK_METAL_STDLIB, encoding="ascii")

        # Build Win64 test DLL and ARM64 iOS freestanding object in parallel
        cmds = [
            [str(cls.clang), "-std=c11", "-O0", "-fuse-ld=lld", "-Wall", "-Wextra", "-Werror",
             f"-I{GRAPHICS}", "-shared", str(GRAPHICS / "dxbc_msl.c"), str(wrapper),
             "-o", str(cls.dll_path)],
            [str(cls.clang), "-target", "arm64-apple-ios18.0", "-ffreestanding",
             "-Oz", "-Wall", "-Wextra", "-Werror", "-std=gnu11",
             "-c", str(GRAPHICS / "dxbc_msl.c"), "-o", str(cls.arm64_obj)],
        ]
        with ThreadPoolExecutor(max_workers=2) as pool:
            for r in pool.map(lambda c: subprocess.run(c, capture_output=True, text=True), cmds):
                if r.returncode != 0:
                    raise RuntimeError(f"Compile failed:\n{r.stdout}\n{r.stderr}")

        cls.dll = ctypes.CDLL(str(cls.dll_path))
        cls.dll.wrap_to_msl.argtypes = [
            ctypes.c_void_p, ctypes.c_size_t, ctypes.c_char_p,
            ctypes.c_char_p, ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t),
            ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_size_t,
        ]
        cls.dll.wrap_to_msl.restype = ctypes.c_int

    @classmethod
    def tearDownClass(cls):
        if hasattr(cls, "dll"):
            ctypes.windll.kernel32.FreeLibrary.argtypes = [ctypes.c_void_p]
            ctypes.windll.kernel32.FreeLibrary(cls.dll._handle)
            del cls.dll
        if hasattr(cls, "td"):
            cls.td.cleanup()

    def compile_hlsl_batch(self, specs):
        """Compile multiple (source_path, profile, entry) specs in parallel via fxc.exe."""
        def _one(spec):
            source_path, profile, entry = spec
            out = self.tmp / f"{source_path.stem}_{entry}_{profile}.dxbc"
            subprocess.run(
                [str(self.fxc), "/nologo", "/WX", "/T", profile, "/E", entry, "/Fo", str(out), str(source_path)],
                check=True, capture_output=True, text=True,
            )
            return out.read_bytes()
        with ThreadPoolExecutor(max_workers=min(8, max(1, len(specs)))) as pool:
            return list(pool.map(_one, specs))

    def translate(self, dxbc, entry_name):
        out_buf = ctypes.create_string_buffer(65536)
        info_buf = ctypes.create_string_buffer(4096)
        err_buf = ctypes.create_string_buffer(256)
        out_len = ctypes.c_size_t(0)
        rc = self.dll.wrap_to_msl(
            dxbc, len(dxbc), entry_name.encode(),
            out_buf, len(out_buf), ctypes.byref(out_len),
            info_buf, len(info_buf), err_buf, len(err_buf),
        )
        self.assertEqual(rc, 0, f"PSDxbcToMsl failed ({rc}): {err_buf.value.decode()}")
        msl = out_buf.value.decode("ascii")
        self.assertEqual(len(msl), out_len.value)
        raw = json.loads(info_buf.value.decode("ascii"))
        raw["vs_inputs"] = [SimpleNamespace(**a) for a in raw["vs_inputs"]]
        return msl, SimpleNamespace(**raw)

    def typecheck_msl_batch(self, named_msls, batch_name):
        """Type-check all generated MSL shaders in a single clang++ invocation."""
        parts = ['#include <metal_stdlib>\nusing namespace metal;\n']
        for idx, (name, msl) in enumerate(named_msls):
            body = msl.replace("#include <metal_stdlib>\n", "").replace("using namespace metal;\n", "")
            body = VEC_CTOR_RE.sub(r"_mk_\1\2(", ATTR_RE.sub("", body))
            parts.append(f"namespace sh_{idx}_{name} {{\n{body}\n}}\n")
        cpp = self.tmp / f"check_{batch_name}.cpp"
        cpp.write_text("\n".join(parts), encoding="ascii")
        clangpp = self.clang.with_name("clang++.exe")
        r = subprocess.run(
            [str(clangpp), "-std=c++14", "-fsyntax-only", "-Wno-unused-variable",
             "-I", str(self.tmp), str(cpp)],
            capture_output=True, text=True,
        )
        self.assertEqual(r.returncode, 0, f"MSL type-check failed for {batch_name}:\n{r.stderr}")

    def test_arm64_ios_freestanding_compile(self):
        self.assertGreater(self.arm64_obj.stat().st_size, 1000)

    def test_sparse_attributes_and_secondary_uv(self):
        source = self.tmp / "sparse.hlsl"
        source.write_text("""
        struct In { float4 p : POSITION; float4 unused : TANGENT; float4 uv : TEXCOORD0; };
        struct Out {
            float4 pos : SV_Position; float4 a : TEXCOORD0; float4 b : TEXCOORD1;
            float4 c : COLOR1; float4 d : TEXCOORD3; UVTYPE uv : TEXCOORD4;
        };
        Out main(In v) {
            Out o;
            o.pos = o.a = o.b = o.c = o.d = v.p;
            o.uv = v.uv.SWIZZLE;
            return o;
        }
        """, encoding="ascii")
        template = source.read_text(encoding="ascii")
        shaders = []
        for lanes in ("xy", "xyzw"):
            source.write_text(template.replace("UVTYPE", f"float{len(lanes)}").replace("SWIZZLE", lanes),
                              encoding="ascii")
            blob, = self.compile_hlsl_batch([(source, "vs_5_0", "main")])
            msl, info = self.translate(blob, "vsMain")
            self.assertEqual([a.reg for a in info.vs_inputs[:info.vs_input_count]], [0, 2])
            self.assertNotIn("[[attribute(1)]]", msl)
            self.assertIn("[[attribute(2)]]", msl)
            self.assertEqual("_res.o5 = o5.xyxy;" in msl, lanes == "xy")
            shaders.append((lanes, msl))
        self.typecheck_msl_batch(shaders, "sparse")

    def test_ds2_feature_torture_suite(self):
        hlsl = self.tmp / "ds2_features.hlsl"
        hlsl.write_text(DS2_FEATURE_HLSL, encoding="ascii")
        specs = [
            (hlsl, "vs_5_0", "skinnedVS"),
            (hlsl, "ps_5_0", "complexPS"),
            (hlsl, "vs_5_0", "fullScreenVS"),
            (hlsl, "ps_5_0", "gammaPS"),
        ]
        dxbcs = self.compile_hlsl_batch(specs)
        results = [self.translate(d, s[2]) for d, s in zip(dxbcs, specs)]
        self.typecheck_msl_batch([(s[2], r[0]) for s, r in zip(specs, results)], "ds2_features")

        # 1. Skinned VS: packed uint4/int2 inputs, dynamic CB indexing, SV_ClipDistance0
        msl, info = results[0]
        self.assertEqual(info.stage, 1)
        self.assertEqual(info.writes_clip_dist, 1)
        self.assertEqual(info.cb_mask, 1)
        self.assertIn("[[clip_distance]]", msl)
        self.assertIn("uint4 a1 [[attribute(1)]]", msl)
        self.assertIn("int4 a4 [[attribute(4)]]", msl)
        self.assertIn("cb0[as_type<int>(", msl)

        # 2. Complex PS: 2-MRT + SV_Depth, SV_IsFrontFace, discard, loop, Cube, 3D LUT, sample_c, ld, sincos, dfdx/dfdy
        msl, info = results[1]
        self.assertEqual(info.stage, 0)
        self.assertEqual(info.rtv_mask, 0b11)
        self.assertEqual(info.writes_depth, 1)
        self.assertEqual(info.uses_front_face, 1)
        self.assertEqual(info.depth_srv_mask, 1 << 4)
        self.assertEqual(info.ld_srv_mask, 1 << 0)
        self.assertIn("[[depth(any)]]", msl)
        self.assertIn("[[front_facing]]", msl)
        self.assertIn("depth2d<float> t4", msl)
        self.assertIn("texturecube<float> t1", msl)
        self.assertIn("texture3d<float> t2", msl)
        self.assertIn("sample_compare", msl)
        self.assertIn("is_null_texture(t4) ? 0.0f :", msl)
        self.assertIn("sincos(", msl)
        self.assertIn("fma(", msl)
        self.assertNotIn("is_null_texture(t1)", msl)
        self.assertNotIn("is_null_texture(t2)", msl)
        self.assertIn("discard_fragment()", msl)
        self.assertIn("while (true)", msl)

        # 3. Fullscreen SV_VertexID VS + Texture1DArray gamma ramp PS
        msl, info = results[2]
        self.assertEqual(info.uses_vertex_id, 1)
        self.assertIn("[[vertex_id]]", msl)

        msl, info = results[3]
        self.assertEqual(info.ld_srv_mask, 1 << 0)
        self.assertIn("texture1d_array<float> t3", msl)
        self.assertIn("t0.read(uint2(", msl)
        self.assertIn("is_null_texture(t0)", msl)
        self.assertNotIn("is_null_texture(t3)", msl)

        # 4. Multi-shader batched MTLLibrary concatenation (zero namespace isolation, single stdlib header):
        #    verifies <fn_name>_In / <fn_name>_Out structs never collide across 24+ shaders in one library.
        merged = ['#include <metal_stdlib>\nusing namespace metal;\n']
        for name, (sh_msl, _) in zip((s[2] for s in specs), results):
            self.assertIn(f"{name}_Out", sh_msl)
            body = sh_msl.replace("#include <metal_stdlib>\nusing namespace metal;\n\n", "")
            body = VEC_CTOR_RE.sub(r"_mk_\1\2(", ATTR_RE.sub("", body))
            merged.append(body)
        batch_cpp = self.tmp / "check_batched_library.cpp"
        batch_cpp.write_text("\n".join(merged), encoding="ascii")
        clangpp = self.clang.with_name("clang++.exe")
        r = subprocess.run(
            [str(clangpp), "-std=c++14", "-fsyntax-only", "-Wno-unused-variable",
             "-I", str(self.tmp), str(batch_cpp)],
            capture_output=True, text=True,
        )
        self.assertEqual(r.returncode, 0, f"Batched multi-shader MTLLibrary failed:\n{r.stderr}")

    def test_dead_ps_inputs_stripped(self):
        source = self.tmp / "dead_ps.hlsl"
        source.write_text("""
        struct PSIn {
            float4 pos : SV_Position;
            float4 unused : TEXCOORD0;
            float4 live : TEXCOORD1;
        };
        float4 main(PSIn inp) : SV_Target0 { return inp.live; }
        """, encoding="ascii")
        blob, = self.compile_hlsl_batch([(source, "ps_5_0", "main")])
        msl, info = self.translate(blob, "psMain")
        self.assertEqual(info.uses_position_in, 0)
        self.assertNotIn("[[position]]", msl)
        self.assertNotIn("[[user(locn1)]]", msl)
        self.assertIn("[[user(locn2)]]", msl)
        self.typecheck_msl_batch([("dead_ps", msl)], "dead_ps")

    def test_interpolation_qualifiers_and_math_ops(self):
        source = self.tmp / "interp.hlsl"
        source.write_text("""
        struct PSIn {
            nointerpolation float4 flatCol : COLOR0;
            noperspective float2 screenUv : TEXCOORD0;
            float2 perspUv : TEXCOORD1;
        };
        float4 main(PSIn inp) : SV_Target0 {
            float s, c;
            sincos(inp.perspUv.x, s, c);
            return float4(inp.flatCol.rgb * s + inp.screenUv.x, s + c);
        }
        """, encoding="ascii")
        blob, = self.compile_hlsl_batch([(source, "ps_5_0", "main")])
        msl, info = self.translate(blob, "psMain")
        self.assertEqual(info.stage, 0)
        self.assertIn("[[user(locn0)]] [[flat]]", msl)
        self.assertIn("[[user(locn1)]] [[center_no_perspective]]", msl)
        self.assertIn("sincos(", msl)
        self.assertIn("fma(", msl)
        self.typecheck_msl_batch([("interp", msl)], "interp")

    def test_error_and_overflow_handling(self):
        err = ctypes.create_string_buffer(256)
        out_len = ctypes.c_size_t(0)
        rc = self.dll.wrap_to_msl(b"BAD!", 4, b"x", None, 0, ctypes.byref(out_len), None, 0, err, len(err))
        self.assertEqual(rc, -1)

        hlsl = self.tmp / "tiny.hlsl"
        hlsl.write_text("float4 main(float4 p : POSITION) : SV_Position { return p; }", encoding="ascii")
        dxbc = self.compile_hlsl_batch([(hlsl, "vs_5_0", "main")])[0]
        tiny = ctypes.create_string_buffer(16)
        rc = self.dll.wrap_to_msl(dxbc, len(dxbc), b"main", tiny, 16, ctypes.byref(out_len), None, 0, err, len(err))
        self.assertEqual(rc, -2)
        self.assertGreater(out_len.value, 100)

    def test_velocity_capture_preserves_cutouts_and_original_output(self):
        path = self.tmp / "velocity.hlsl"
        path.write_text("""
cbuffer cbBase : register(b0) { float4 FC_DifColMul; float4 lighting; };
cbuffer cbMaterial : register(b2) { float FC_AlphaRef; };
struct In { float4 pos : SV_Position; float3 delta : TEXCOORD0; float4 tint : COLOR; };
float4 solid(In i) : SV_Target0 {
    return float4(i.delta.xy * i.tint.w * FC_DifColMul.w, i.delta.z, i.pos.w);
}
float4 cutout(In i) : SV_Target0 {
    clip(i.tint.w - FC_AlphaRef);
    return solid(i);
}
float4 material(In i) : SV_Target0 { return solid(i) * lighting; }
""", encoding="ascii")
        entries = ["solid", "cutout", "material"]
        blobs = self.compile_hlsl_batch([(path, "ps_5_0", name) for name in entries])
        shaders = []
        for name, blob in zip(entries, blobs):
            msl, info = self.translate(blob, name)
            self.assertEqual(info.rtv_mask, 1)
            if name == "material":
                self.assertNotIn("PS_CAPTURE_MOTION", msl)
                continue
            self.assertEqual(info.shader_role, 7)
            self.assertIn("motion [[color(1)]]", msl)
            self.assertIn("_res.o0 = o0", msl)
            self.assertIn("motionCurrent [[user(ps_curr_clip)]]", msl)
            self.assertIn("motionPrevious [[user(ps_prev_clip)]]", msl)
            self.assertIn("stage.motionCurrent.xy / ps_view_z - prev.xy / prev.w", msl)
            self.assertIn("prev.w > 0.0f && prev.z >= 0.0f", msl)
            if name == "cutout":
                self.assertLess(msl.index("fwidth"), msl.index("discard_fragment"))
                self.assertLess(msl.index("discard_fragment"), msl.index("_res.motion"))
            shaders.append((name, msl))
            shaders.append((name + "Capture", "#define PS_CAPTURE_MOTION 1\n" + msl + "\n#undef PS_CAPTURE_MOTION"))
        self.typecheck_msl_batch(shaders, "velocity")

        # Execute the translated fragment stage on a slanted triangle. Its
        # interpolated stock NDC delta is deliberately different from the
        # projected fragment velocity. Keep the two outputs independent.
        source = self.tmp / "motion_clip.cpp"
        exe = self.tmp / "motion_clip.exe"
        body = VEC_CTOR_RE.sub(r"_mk_\1\2(", ATTR_RE.sub("", shaders[1][1]))
        source.write_text(body + r"""
#include <cassert>
int main() {
    float4 cb[2] = {{1,1,1,1}, {}};
    solid_In input = {};
    input.v1 = float4{0.25f,0.125f,2,0};
    input.v2.w = 1;
    input.motionCurrent = float3{1,1,2};
    input.motionPrevious = float4{1,0,1,4};
    auto result = solid(input,cb,-1);
    assert(result.o0.y == 0.125f);
    assert(result.motion.x == 0.25f && result.motion.y == 0.5f);
    assert(result.motion.z == 2 && result.motion.w < 0);
    input.motionPrevious.w = 0;
    assert(solid(input,cb,-1).motion.w == 0);
    input.motionPrevious = float4{1,0,-1,4};
    assert(solid(input,cb,1).motion.w == 0);
}
""", encoding="ascii")
        subprocess.run([self.clang.with_name("clang++.exe"), "-std=c++14", "-I", self.tmp,
                        source, "-o", exe], check=True)
        subprocess.run([exe], check=True)

    def test_native_ui_without_constant_buffers(self):
        names = ["g_DiffuseTexture", "g_ColorTexSampler_texture", "g_Texture0", "g_Texture"]
        specs = []
        for name in names:
            path = self.tmp / f"ui_{name}.hlsl"
            path.write_text(f"""
Texture2D {name} : register(t0);
SamplerState s : register(s0);
float4 main(float2 uv : TEXCOORD0) : SV_Target0 {{
    return {name}.Sample(s, uv);
}}
""", encoding="ascii")
            specs.append((path, "ps_5_0", "main"))
        for name, blob in zip(names, self.compile_hlsl_batch(specs)):
            with self.subTest(name=name):
                _, info = self.translate(blob, "ui")
                self.assertEqual(info.cb_mask, 0)
                self.assertEqual(info.shader_role, 0 if name == "g_Texture" else 6)
                self.assertEqual(info.has_mip_bias, 0)

    def test_rdef_role_classification_and_mip_bias(self):
        path = self.tmp / "rdef_roles.hlsl"
        path.write_text(r"""
cbuffer cbBasePS : register(b0) { float4 tint; };
cbuffer cbFilter : register(b6) { float4 pad[9]; float4x4 g_mCurToPrevScreen; };
cbuffer cbFeShaderPS : register(b9) { float4 uiCol; };
cbuffer cbPrevObjVS : register(b3) { float4x4 VC_PrevMatrixWVPT; };
Texture2D tex0 : register(t0);
Texture3D lut3d : register(t5);
SamplerState s0 : register(s0);

float4 worldPS(float2 uv : TEXCOORD0) : SV_Target0 {
    return tex0.Sample(s0, uv) * tint;
}
float4 cmbPS(float2 uv : TEXCOORD0) : SV_Target0 {
    return mul(float4(uv, tex0.Sample(s0, uv).r, 1.0f), g_mCurToPrevScreen);
}
float4 tonemapPS(float2 uv : TEXCOORD0) : SV_Target0 {
    float4 c = tex0.Sample(s0, uv);
    return lut3d.Sample(s0, saturate(c.rgb));
}
float4 uiPS(float2 uv : TEXCOORD0) : SV_Target0 {
    return tex0.Sample(s0, uv) * uiCol;
}
float4 veloVS(float3 p : POSITION) : SV_Position {
    return mul(float4(p, 1.0f), VC_PrevMatrixWVPT);
}
float4 partialVS(float3 p : POSITION) : SV_Position {
    return float4(mul(float4(p, 1.0f), VC_PrevMatrixWVPT).xy, 0.0f, 1.0f);
}
""", encoding="ascii")
        blobs = self.compile_hlsl_batch([
            (path, "ps_5_0", "worldPS"),
            (path, "ps_5_0", "cmbPS"),
            (path, "ps_5_0", "tonemapPS"),
            (path, "ps_5_0", "uiPS"),
            (path, "vs_5_0", "veloVS"),
            (path, "vs_5_0", "partialVS"),
        ])
        msl_w, info_w = self.translate(blobs[0], "worldPS")
        self.assertEqual(info_w.shader_role, 1)  # PS_DXBC_ROLE_WORLD_PS
        self.assertEqual(info_w.has_mip_bias, 1)
        self.assertIn("constant float &ps_mip_bias [[buffer(15)]]", msl_w)
        self.assertIn("bias(ps_mip_bias)", msl_w)

        msl_c, info_c = self.translate(blobs[1], "cmbPS")
        self.assertEqual(info_c.shader_role, 3)  # PS_DXBC_ROLE_CMB_PS
        self.assertEqual(info_c.has_mip_bias, 0)
        self.assertEqual(info_c.cur_to_prev_slot, 6)
        self.assertEqual(info_c.cur_to_prev_offset, 144)

        msl_t, info_t = self.translate(blobs[2], "tonemapPS")
        self.assertEqual(info_t.shader_role, 4)  # PS_DXBC_ROLE_TONEMAP_PS
        self.assertEqual(info_t.has_mip_bias, 0)

        msl_u, info_u = self.translate(blobs[3], "uiPS")
        self.assertEqual(info_u.shader_role, 6)  # PS_DXBC_ROLE_UI_PS
        self.assertEqual(info_u.has_mip_bias, 0)
        self.assertNotIn("ps_mip_bias", msl_u)

        msl_v, info_v = self.translate(blobs[4], "veloVS")
        self.assertEqual(info_v.shader_role, 2)  # PS_DXBC_ROLE_VELOMAP_VS
        for lane in "xyzw":
            self.assertIn(f"ps_prev_clip.{lane} = ", msl_v)
        self.assertIn("_res.motionCurrent = o0.xyw", msl_v)
        self.assertIn("_res.motionPrevious = ps_prev_clip", msl_v)
        msl_partial, info_partial = self.translate(blobs[5], "partialVS")
        self.assertNotEqual(info_partial.shader_role, 2)
        self.assertNotIn("PS_CAPTURE_MOTION", msl_partial)

        self.typecheck_msl_batch(
            [("world", msl_w), ("cmb", msl_c), ("tonemap", msl_t), ("ui", msl_u), ("velo", msl_v),
             ("veloCapture", "#define PS_CAPTURE_MOTION 1\n" + msl_v + "\n#undef PS_CAPTURE_MOTION")],
            "rdef_roles",
        )


if __name__ == "__main__":
    unittest.main()
