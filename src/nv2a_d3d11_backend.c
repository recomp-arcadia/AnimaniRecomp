#include "nv2a_d3d11_backend.h"

#include <stdlib.h>
#include <string.h>

static int env_truthy(const char *name)
{
    const char *v = getenv(name);
    return v && v[0] != '\0' && strcmp(v, "0") != 0;
}

#ifdef _WIN32

#define COBJMACROS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <d3dcompiler.h>
#include <stdio.h>

#include "nv2a_backend.h"
#include "keyboard.h"
#include "recomp_exit_hook.h"

extern ptrdiff_t xbox_GetMemoryOffset(void);
extern void xbox_InputInit(void);

/* ── Configuration & Window State ─────────────────────────────────────── */

static AnimaniConfig s_cfg;
static bool          s_cfg_set = false;
static bool          s_registered = false;
static bool          s_init_attempted = false;
static bool          s_init_ok = false;

static HWND                     s_hwnd = NULL;
static bool                     s_fullscreen = false;
static WINDOWPLACEMENT          s_saved_wp = { sizeof(WINDOWPLACEMENT) };
static UINT                     s_client_w = 1280;
static UINT                     s_client_h = 720;
static bool                     s_resize_pending = false;

static ID3D11Device            *s_dev = NULL;
static ID3D11DeviceContext     *s_ctx = NULL;
static IDXGISwapChain          *s_chain = NULL;
static ID3D11RenderTargetView  *s_rtv = NULL;
static ID3D11Texture2D         *s_ds_tex = NULL;
static ID3D11DepthStencilView  *s_dsv = NULL;
static uint32_t                 s_msaa_va = 0;
static uint32_t                 s_fb_h = 480u;

static ID3D11VertexShader      *s_vs = NULL;
static ID3D11PixelShader       *s_ps = NULL;
static ID3D11InputLayout       *s_il = NULL;
static ID3D11Buffer            *s_cb = NULL;
static ID3D11Buffer            *s_vb = NULL;
static UINT                     s_vb_cap_verts = 0;
static ID3D11RasterizerState   *s_rs_none = NULL;

static uint32_t                 s_frame_draws = 0;
static uint64_t                 s_frame_id = 1;
static DWORD                    s_fps_t0 = 0;
static uint32_t                 s_fps_flips = 0;

/* ── Constant Buffer Layout (16-byte aligned) ─────────────────────────── */

typedef struct {
    float    surf_w;
    float    surf_h;
    float    depth_scale;
    float    tex_w;

    float    tex_h;
    float    tex1_w;
    float    tex1_h;
    uint32_t has_tex;

    uint32_t has_tex1;
    uint32_t alpha_test;
    uint32_t alpha_func;
    float    alpha_ref;

    uint32_t rc_seen;
    uint32_t rc_control;
    uint32_t rc_stage_program;
    uint32_t rc_fog_color;

    uint32_t rc_final0;
    uint32_t rc_final1;
    uint32_t rc_final_c0;
    uint32_t rc_final_c1;

    uint32_t rc_stage[8][4];    /* [s] = { color_icw, color_ocw, alpha_icw, alpha_ocw } */
    uint32_t rc_factor[8][4];   /* [s] = { factor0, factor1, 0, 0 } */
} D3D11Nv2aCB;

/* ── HLSL Shaders ─────────────────────────────────────────────────────── */

static const char s_hlsl_src[] =
    "cbuffer CB : register(b0) {\n"
    "    float  surf_w;\n"
    "    float  surf_h;\n"
    "    float  depth_scale;\n"
    "    float  tex_w;\n"
    "    float  tex_h;\n"
    "    float  tex1_w;\n"
    "    float  tex1_h;\n"
    "    uint   has_tex;\n"
    "    uint   has_tex1;\n"
    "    uint   alpha_test;\n"
    "    uint   alpha_func;\n"
    "    float  alpha_ref;\n"
    "    uint   rc_seen;\n"
    "    uint   rc_control;\n"
    "    uint   rc_stage_program;\n"
    "    uint   rc_fog_color;\n"
    "    uint   rc_final0;\n"
    "    uint   rc_final1;\n"
    "    uint   rc_final_c0;\n"
    "    uint   rc_final_c1;\n"
    "    uint4  rc_stage[8];\n"
    "    uint4  rc_factor[8];\n"
    "};\n"
    "Texture2D    t0 : register(t0);\n"
    "Texture2D    t1 : register(t1);\n"
    "SamplerState s0 : register(s0);\n"
    "SamplerState s1 : register(s1);\n"
    "struct VSIn {\n"
    "    float3 pos      : POSITION;\n"
    "    float  rhw      : TEXCOORD0;\n"
    "    uint   diffuse  : COLOR0;\n"
    "    float2 uv0      : TEXCOORD1;\n"
    "    uint   specular : COLOR1;\n"
    "    float2 uv1      : TEXCOORD2;\n"
    "    float  fog      : TEXCOORD3;\n"
    "};\n"
    "struct VSOut {\n"
    "    float4 pos   : SV_Position;\n"
    "    float4 color : COLOR0;\n"
    "    float4 spec  : COLOR1;\n"
    "    float2 uv0   : TEXCOORD0;\n"
    "    float2 uv1   : TEXCOORD1;\n"
    "    float  fog   : TEXCOORD2;\n"
    "};\n"
    "float4 unpack_argb(uint c) {\n"
    "    return float4(\n"
    "        float((c >> 16) & 0xFFu) / 255.0f,\n"
    "        float((c >>  8) & 0xFFu) / 255.0f,\n"
    "        float( c        & 0xFFu) / 255.0f,\n"
    "        float((c >> 24) & 0xFFu) / 255.0f);\n"
    "}\n"
    "float4 unpack_fog(uint c, float f) {\n"
    "    return float4(\n"
    "        float( c        & 0xFFu) / 255.0f,\n"
    "        float((c >>  8) & 0xFFu) / 255.0f,\n"
    "        float((c >> 16) & 0xFFu) / 255.0f,\n"
    "        f);\n"
    "}\n"
    "VSOut vs_main(VSIn v) {\n"
    "    VSOut o;\n"
    "    float sw = max(surf_w, 1.0f);\n"
    "    float sh = max(surf_h, 1.0f);\n"
    "    float nx = (v.pos.x / sw) * 2.0f - 1.0f;\n"
    "    float ny = 1.0f - (v.pos.y / sh) * 2.0f;\n"
    "    float nz = saturate(v.pos.z / max(depth_scale, 1.0f));\n"
    "    float w  = (v.rhw > 1e-6f) ? (1.0f / v.rhw) : 1.0f;\n"
    "    o.pos   = float4(nx * w, ny * w, nz * w, w);\n"
    "    o.color = unpack_argb(v.diffuse);\n"
    "    o.spec  = unpack_argb(v.specular);\n"
    "    o.uv0   = float2(v.uv0.x / max(tex_w, 1.0f), v.uv0.y / max(tex_h, 1.0f));\n"
    "    o.uv1   = float2(v.uv1.x / max(tex1_w, 1.0f), v.uv1.y / max(tex1_h, 1.0f));\n"
    "    o.fog   = v.fog;\n"
    "    return o;\n"
    "}\n"
    "float3 rc_map_in3(float3 x, uint b) {\n"
    "    float3 p = max(x, 0.0f);\n"
    "    uint m = (b >> 5) & 7u;\n"
    "    if (m == 0u) return p;\n"
    "    if (m == 1u) return 1.0f - saturate(x);\n"
    "    if (m == 2u) return 2.0f * p - 1.0f;\n"
    "    if (m == 3u) return -2.0f * p + 1.0f;\n"
    "    if (m == 4u) return p - 0.5f;\n"
    "    if (m == 5u) return -p + 0.5f;\n"
    "    if (m == 6u) return x;\n"
    "    return -x;\n"
    "}\n"
    "float rc_map_in1(float x, uint b) {\n"
    "    float p = max(x, 0.0f);\n"
    "    uint m = (b >> 5) & 7u;\n"
    "    if (m == 0u) return p;\n"
    "    if (m == 1u) return 1.0f - saturate(x);\n"
    "    if (m == 2u) return 2.0f * p - 1.0f;\n"
    "    if (m == 3u) return -2.0f * p + 1.0f;\n"
    "    if (m == 4u) return p - 0.5f;\n"
    "    if (m == 5u) return -p + 0.5f;\n"
    "    if (m == 6u) return x;\n"
    "    return -x;\n"
    "}\n"
    "float3 rc_map_out3(float3 x, uint m) {\n"
    "    if (m == 0x08u) return x - 0.5f;\n"
    "    if (m == 0x10u) return x * 2.0f;\n"
    "    if (m == 0x18u) return (x - 0.5f) * 2.0f;\n"
    "    if (m == 0x20u) return x * 4.0f;\n"
    "    if (m == 0x30u) return x * 0.5f;\n"
    "    return x;\n"
    "}\n"
    "float rc_map_out1(float x, uint m) {\n"
    "    if (m == 0x08u) return x - 0.5f;\n"
    "    if (m == 0x10u) return x * 2.0f;\n"
    "    if (m == 0x18u) return (x - 0.5f) * 2.0f;\n"
    "    if (m == 0x20u) return x * 4.0f;\n"
    "    if (m == 0x30u) return x * 0.5f;\n"
    "    return x;\n"
    "}\n"
    "float3 rc_read_rgb(float4 R[16], uint b) {\n"
    "    float4 r = R[b & 0xFu];\n"
    "    float3 src = ((b & 0x10u) != 0u) ? r.aaa : r.rgb;\n"
    "    return rc_map_in3(src, b);\n"
    "}\n"
    "float rc_read_alpha(float4 R[16], uint b) {\n"
    "    float4 r = R[b & 0xFu];\n"
    "    float src = ((b & 0x10u) != 0u) ? r.a : r.b;\n"
    "    return rc_map_in1(src, b);\n"
    "}\n"
    "float4 eval_rc(VSOut i, float4 t0v, float4 t1v) {\n"
    "    float4 R[16];\n"
    "    [unroll] for (int k = 0; k < 16; k++) R[k] = float4(0, 0, 0, 0);\n"
    "    R[3]  = unpack_fog(rc_fog_color, i.fog);\n"
    "    R[4]  = i.color;\n"
    "    R[5]  = i.spec;\n"
    "    R[8]  = t0v;\n"
    "    R[9]  = t1v;\n"
    "    R[10] = float4(1, 1, 1, 1);\n"
    "    R[11] = float4(1, 1, 1, 1);\n"
    "    R[12].a = ((rc_stage_program & 0x1Fu) != 0u) ? t0v.a : 1.0f;\n"
    "    uint n = min(rc_control & 0xFFu, 8u);\n"
    "    uint flags = rc_control >> 8;\n"
    "    [loop] for (uint s = 0u; s < n; s++) {\n"
    "        uint icw  = rc_stage[s].x;\n"
    "        uint ocw  = rc_stage[s].y;\n"
    "        uint aicw = rc_stage[s].z;\n"
    "        uint aocw = rc_stage[s].w;\n"
    "        uint fl   = ocw >> 12;\n"
    "        uint afl  = aocw >> 12;\n"
    "        uint f0idx = ((flags & 0x010u) != 0u) ? s : 0u;\n"
    "        uint f1idx = ((flags & 0x100u) != 0u) ? s : 0u;\n"
    "        R[1] = unpack_argb(rc_factor[f0idx].x);\n"
    "        R[2] = unpack_argb(rc_factor[f1idx].y);\n"
    "        bool mux_cd = ((flags & 1u) != 0u) ? (R[12].a >= 0.5f) : ((int(R[12].a * 255.0f) & 1) != 0);\n"
    "        float3 A = rc_read_rgb(R, icw >> 24);\n"
    "        float3 B = rc_read_rgb(R, icw >> 16);\n"
    "        float3 C = rc_read_rgb(R, icw >> 8);\n"
    "        float3 D = rc_read_rgb(R, icw);\n"
    "        float aA = rc_read_alpha(R, aicw >> 24);\n"
    "        float aB = rc_read_alpha(R, aicw >> 16);\n"
    "        float aC = rc_read_alpha(R, aicw >> 8);\n"
    "        float aD = rc_read_alpha(R, aicw);\n"
    "        float dab = dot(A, B);\n"
    "        float dcd = dot(C, D);\n"
    "        float3 pab = ((fl & 2u) != 0u) ? float3(dab, dab, dab) : (A * B);\n"
    "        float3 pcd = ((fl & 1u) != 0u) ? float3(dcd, dcd, dcd) : (C * D);\n"
    "        float3 sum = ((fl & 4u) != 0u) ? (mux_cd ? pcd : pab) : (pab + pcd);\n"
    "        float3 ab = clamp(rc_map_out3(pab, fl & 0x38u), -1.0f, 1.0f);\n"
    "        float3 cd = clamp(rc_map_out3(pcd, fl & 0x38u), -1.0f, 1.0f);\n"
    "        float3 ms = clamp(rc_map_out3(sum, fl & 0x38u), -1.0f, 1.0f);\n"
    "        float apab = aA * aB;\n"
    "        float apcd = aC * aD;\n"
    "        float asum = ((afl & 4u) != 0u) ? (mux_cd ? apcd : apab) : (apab + apcd);\n"
    "        float aab = clamp(rc_map_out1(apab, afl & 0x38u), -1.0f, 1.0f);\n"
    "        float acd = clamp(rc_map_out1(apcd, afl & 0x38u), -1.0f, 1.0f);\n"
    "        float ams = clamp(rc_map_out1(asum, afl & 0x38u), -1.0f, 1.0f);\n"
    "        uint d0 = (ocw >> 4) & 0xFu;\n"
    "        uint d1 =  ocw       & 0xFu;\n"
    "        uint d2 = (ocw >> 8) & 0xFu;\n"
    "        if (d0 != 0u) { R[d0].rgb = ab; if ((fl & 0x80u) != 0u) R[d0].a = ab.b; }\n"
    "        if (d1 != 0u) { R[d1].rgb = cd; if ((fl & 0x40u) != 0u) R[d1].a = cd.b; }\n"
    "        if (d2 != 0u) { R[d2].rgb = ms; }\n"
    "        uint ad0 = (aocw >> 4) & 0xFu;\n"
    "        uint ad1 =  aocw       & 0xFu;\n"
    "        uint ad2 = (aocw >> 8) & 0xFu;\n"
    "        if (ad0 != 0u) R[ad0].a = aab;\n"
    "        if (ad1 != 0u) R[ad1].a = acd;\n"
    "        if (ad2 != 0u) R[ad2].a = ams;\n"
    "        R[0] = float4(0, 0, 0, 0);\n"
    "    }\n"
    "    float4 out_c;\n"
    "    if (rc_final0 != 0u || rc_final1 != 0u) {\n"
    "        uint fflags = rc_final1 & 0xFFu;\n"
    "        R[1] = unpack_argb(rc_final_c0);\n"
    "        R[2] = unpack_argb(rc_final_c1);\n"
    "        float3 sa = ((fflags & 0x40u) != 0u) ? (1.0f - R[5].rgb) : R[5].rgb;\n"
    "        float3 sb = ((fflags & 0x20u) != 0u) ? (1.0f - R[12].rgb) : R[12].rgb;\n"
    "        float3 ssum = sa + sb;\n"
    "        R[14] = float4(((fflags & 0x80u) != 0u) ? saturate(ssum) : ssum, 0.0f);\n"
    "        float3 E = rc_read_rgb(R, rc_final1 >> 24);\n"
    "        float3 F = rc_read_rgb(R, rc_final1 >> 16);\n"
    "        R[15] = float4(E * F, 0.0f);\n"
    "        float3 A = rc_read_rgb(R, rc_final0 >> 24);\n"
    "        float3 B = rc_read_rgb(R, rc_final0 >> 16);\n"
    "        float3 C = rc_read_rgb(R, rc_final0 >> 8);\n"
    "        float3 D = rc_read_rgb(R, rc_final0);\n"
    "        out_c.rgb = D + C * (1.0f - A) + B * A;\n"
    "        out_c.a   = rc_read_alpha(R, rc_final1 >> 8);\n"
    "    } else {\n"
    "        out_c = R[12];\n"
    "    }\n"
    "    return saturate(out_c);\n"
    "}\n"
    "float4 ps_main(VSOut i) : SV_Target {\n"
    "    bool s0_en = (has_tex  != 0u) && (rc_seen == 0u || (rc_stage_program & 0x1Fu) != 0u);\n"
    "    bool s1_en = (has_tex1 != 0u) && (rc_seen == 0u || ((rc_stage_program >> 5) & 0x1Fu) != 0u);\n"
    "    float4 t0v = s0_en ? t0.Sample(s0, i.uv0) : float4(1, 1, 1, 1);\n"
    "    float4 t1v = s1_en ? t1.Sample(s1, i.uv1) : float4(1, 1, 1, 1);\n"
    "    float4 c;\n"
    "    if (rc_seen == 0u) {\n"
    "        c = i.color * t0v;\n"
    "    } else if (rc_control == 1u && rc_stage[0].y == 0x00000C00u && rc_stage[0].w == 0x00000C00u &&\n"
    "               rc_final1 == 0x00001C80u && rc_final0 == 0x0000000Cu) {\n"
    "        uint c_icw = rc_stage[0].x;\n"
    "        uint a_icw = rc_stage[0].z;\n"
    "        if ((c_icw == 0x04080000u && a_icw == 0x14180000u) ||\n"
    "            (c_icw == 0x08040000u && a_icw == 0x18140000u)) {\n"
    "            c = saturate(i.color * t0v);\n"
    "        } else if (c_icw == 0x08200000u && a_icw == 0x18200000u) {\n"
    "            c = saturate(t0v);\n"
    "        } else if (c_icw == 0x08200000u && a_icw == 0x14200000u) {\n"
    "            c = saturate(float4(t0v.rgb, i.color.a));\n"
    "        } else {\n"
    "            c = eval_rc(i, t0v, t1v);\n"
    "        }\n"
    "    } else {\n"
    "        c = eval_rc(i, t0v, t1v);\n"
    "    }\n"
    "    if (alpha_test != 0u) {\n"
    "        bool pass_a = true;\n"
    "        if      (alpha_func == 0x200u) pass_a = false;\n"
    "        else if (alpha_func == 0x201u) pass_a = (c.a <  alpha_ref);\n"
    "        else if (alpha_func == 0x202u) pass_a = (c.a == alpha_ref);\n"
    "        else if (alpha_func == 0x203u) pass_a = (c.a <= alpha_ref);\n"
    "        else if (alpha_func == 0x204u) pass_a = (c.a >  alpha_ref);\n"
    "        else if (alpha_func == 0x205u) pass_a = (c.a != alpha_ref);\n"
    "        else if (alpha_func == 0x206u) pass_a = (c.a >= alpha_ref);\n"
    "        if (!pass_a) discard;\n"
    "    }\n"
    "    return c;\n"
    "}\n";

/* ── Texture Cache (LRU, 512 slots) ───────────────────────────────────── */

#define TEX_CACHE_SLOTS 512

static uint64_t s_diag_draws_total = 0;
static uint64_t s_diag_draws_tex_ok = 0;
static uint64_t s_diag_draws_tex_fail = 0;
static uint64_t s_diag_draws_notex = 0;
static uint64_t s_diag_draws_diffuse0 = 0;
static uint64_t s_diag_draws_non_msaa = 0;
static uint64_t s_diag_draws_msaa_skip = 0;
static uint64_t s_diag_draws_rc = 0;
static uint64_t s_diag_draws_tex1_ok = 0;
static uint64_t s_diag_fmt_ok[256];
static uint64_t s_diag_fmt_fail[256];
static bool     s_diag_dumped = false;

static void dump_diag_summary(void)
{
    if (s_diag_dumped)
        return;
    s_diag_dumped = true;
    fprintf(stderr,
            "[D3D11] diag: draws=%llu tex_ok=%llu tex1_ok=%llu tex_fail=%llu notex=%llu "
            "diffuse0=%llu rc=%llu non_msaa=%llu msaa_skip=%llu\n",
            (unsigned long long)s_diag_draws_total,
            (unsigned long long)s_diag_draws_tex_ok,
            (unsigned long long)s_diag_draws_tex1_ok,
            (unsigned long long)s_diag_draws_tex_fail,
            (unsigned long long)s_diag_draws_notex,
            (unsigned long long)s_diag_draws_diffuse0,
            (unsigned long long)s_diag_draws_rc,
            (unsigned long long)s_diag_draws_non_msaa,
            (unsigned long long)s_diag_draws_msaa_skip);
    for (int f = 0; f < 256; f++) {
        if (s_diag_fmt_ok[f] || s_diag_fmt_fail[f]) {
            fprintf(stderr, "[D3D11]   fmt 0x%02X: ok=%llu fail=%llu\n",
                    (unsigned)f,
                    (unsigned long long)s_diag_fmt_ok[f],
                    (unsigned long long)s_diag_fmt_fail[f]);
        }
    }
    fflush(stderr);
}

typedef struct {
    uint32_t offset;
    uint32_t width;
    uint32_t height;
    uint32_t pitch;
    uint32_t color;
    uint32_t palette;
    uint32_t hash;
    uint64_t last_used;
    uint64_t validated_frame;
    ID3D11Texture2D          *tex;
    ID3D11ShaderResourceView *srv;
} TexCacheEntry;

#define TEX_HASH_BUCKETS 1024

static TexCacheEntry s_tex_cache[TEX_CACHE_SLOTS];
static int16_t       s_tex_buckets[TEX_HASH_BUCKETS];
static uint64_t      s_tex_tick = 0;
static uint32_t     *s_tex_scratch = NULL;
static size_t        s_tex_scratch_cap = 0;

static uint32_t tex_key_hash(uint32_t offset, uint32_t width, uint32_t height,
                             uint32_t color, uint32_t palette)
{
    uint32_t k = offset ^ (palette * 2654435761u) ^ (color << 24) ^ (width << 12) ^ height;
    k ^= k >> 16;
    k *= 0x7FEB352Du;
    k ^= k >> 15;
    return k;
}

static void tex_buckets_insert(int idx)
{
    const TexCacheEntry *e = &s_tex_cache[idx];
    uint32_t b = tex_key_hash(e->offset, e->width, e->height, e->color, e->palette)
               & (TEX_HASH_BUCKETS - 1u);
    for (uint32_t probe = 0; probe < TEX_HASH_BUCKETS; probe++) {
        uint32_t slot = (b + probe) & (TEX_HASH_BUCKETS - 1u);
        if (s_tex_buckets[slot] < 0) {
            s_tex_buckets[slot] = (int16_t)idx;
            return;
        }
    }
}

static void tex_buckets_rebuild(void)
{
    for (int i = 0; i < TEX_HASH_BUCKETS; i++)
        s_tex_buckets[i] = -1;
    for (int i = 0; i < TEX_CACHE_SLOTS; i++) {
        if (s_tex_cache[i].srv)
            tex_buckets_insert(i);
    }
}

static uint32_t sample_guest_tex_hash(const Nv2aTexture *tex)
{
    ptrdiff_t mem_off = xbox_GetMemoryOffset();
    const uint8_t *base;
    uint32_t va;
    uint32_t total_bytes;
    uint32_t h = 2166136261u;
    uint32_t step;

    if (!mem_off || tex->offset == 0u)
        return 0;

    va = (tex->offset < 0x10000000u) ? (0x80000000u | tex->offset) : tex->offset;
    if (va < 0x10000u)
        return 0;

    base = (const uint8_t *)((uintptr_t)mem_off + va);
    if (tex->pitch) {
        total_bytes = tex->pitch * tex->height;
    } else {
        uint32_t fmt = tex->color;
        if (fmt == 0x0Cu) {
            total_bytes = (tex->width * tex->height) / 2u;
        } else if (fmt == 0x00u || fmt == 0x01u || fmt == 0x0Bu ||
                   fmt == 0x0Eu || fmt == 0x0Fu || fmt == 0x13u ||
                   fmt == 0x19u || fmt == 0x1Bu || fmt == 0x1Fu) {
            total_bytes = tex->width * tex->height;
        } else if (fmt == 0x02u || fmt == 0x03u || fmt == 0x04u ||
                   fmt == 0x05u || fmt == 0x10u || fmt == 0x11u ||
                   fmt == 0x1Au || fmt == 0x1Cu || fmt == 0x1Du ||
                   fmt == 0x20u || fmt == 0x24u || fmt == 0x25u ||
                   fmt == 0x32u || fmt == 0x35u || fmt == 0x38u ||
                   fmt == 0x39u || fmt == 0x3Du || fmt == 0x3Eu) {
            total_bytes = tex->width * tex->height * 2u;
        } else {
            total_bytes = tex->width * tex->height * 4u;
        }
    }
    if (total_bytes < 64u)
        total_bytes = 64u;

    /* Sample up to 32 dwords (64 for YUY2/UYVY) across the texture. */
    uint32_t samples = (tex->color == 0x24u || tex->color == 0x25u) ? 64u : 32u;
    step = total_bytes / samples;
    if (step < 4u)
        step = 4u;
    for (uint32_t off = 0; off + 4u <= total_bytes; off += step) {
        uint32_t v = *(const uint32_t *)(base + off);
        h ^= v;
        h *= 16777619u;
    }
    if (tex->color == 0x0Bu && tex->palette != 0u) {
        uint32_t pal_va = (tex->palette < 0x10000000u)
                        ? (0x80000000u | tex->palette)
                        : tex->palette;
        if (pal_va >= 0x10000u) {
            const uint32_t *pal = (const uint32_t *)((uintptr_t)mem_off + pal_va);
            for (int i = 0; i < 256; i += 16) {
                h ^= pal[i];
                h *= 16777619u;
            }
        }
    }
    return h;
}

static ID3D11ShaderResourceView *get_or_upload_texture(const Nv2aTexture *tex)
{
    uint32_t hash = 0;
    uint32_t b;
    bool is_video;
    size_t pixels;
    int match_idx = -1;
    int lru_idx = 0;
    uint64_t min_tick = UINT64_MAX;
    TexCacheEntry *slot;

    if (!tex || tex->width == 0 || tex->height == 0 ||
        tex->width > 4096 || tex->height > 4096)
        return NULL;

    s_tex_tick++;
    is_video = (tex->color == 0x24u || tex->color == 0x25u);
    b = tex_key_hash(tex->offset, tex->width, tex->height, tex->color, tex->palette)
      & (TEX_HASH_BUCKETS - 1u);

    for (uint32_t probe = 0; probe < TEX_HASH_BUCKETS; probe++) {
        int16_t idx = s_tex_buckets[(b + probe) & (TEX_HASH_BUCKETS - 1u)];
        if (idx < 0)
            break;
        TexCacheEntry *e = &s_tex_cache[idx];
        if (e->srv &&
            e->offset  == tex->offset  &&
            e->width   == tex->width   &&
            e->height  == tex->height  &&
            e->pitch   == tex->pitch   &&
            e->color   == tex->color   &&
            e->palette == tex->palette) {
            if (!is_video && e->validated_frame == s_frame_id) {
                e->last_used = s_tex_tick;
                return e->srv;
            }
            hash = sample_guest_tex_hash(tex);
            if (e->hash == hash) {
                e->validated_frame = s_frame_id;
                e->last_used = s_tex_tick;
                return e->srv;
            }
            match_idx = idx;
            break;
        }
    }

    if (match_idx >= 0) {
        lru_idx = match_idx;
    } else {
        hash = sample_guest_tex_hash(tex);
        for (int i = 0; i < TEX_CACHE_SLOTS; i++) {
            TexCacheEntry *e = &s_tex_cache[i];
            if (!e->srv) {
                lru_idx = i;
                min_tick = 0;
                break;
            }
            if (e->last_used < min_tick) {
                min_tick = e->last_used;
                lru_idx = i;
            }
        }
    }

    pixels = (size_t)tex->width * (size_t)tex->height;
    if (pixels > s_tex_scratch_cap) {
        uint32_t *nb = (uint32_t *)realloc(s_tex_scratch, pixels * sizeof(uint32_t));
        if (!nb)
            return NULL;
        s_tex_scratch = nb;
        s_tex_scratch_cap = pixels;
    }

    if (!nv2a_backend_decode_texture(tex, s_tex_scratch)) {
        uint32_t f = tex->color & 0xFFu;
        s_diag_fmt_fail[f]++;
        if (s_diag_fmt_fail[f] == 1u) {
            fprintf(stderr,
                    "[D3D11] tex decode failed: fmt=0x%02X %ux%u pitch=%u off=0x%08X pal=0x%08X\n",
                    (unsigned)f, (unsigned)tex->width, (unsigned)tex->height,
                    (unsigned)tex->pitch, (unsigned)tex->offset, (unsigned)tex->palette);
            fflush(stderr);
        }
        return NULL;
    }

    slot = &s_tex_cache[lru_idx];

    /* Reuse existing ID3D11Texture2D if dimensions match! */
    if (slot->tex && slot->width == tex->width && slot->height == tex->height) {
        ID3D11DeviceContext_UpdateSubresource(
            s_ctx, (ID3D11Resource *)slot->tex, 0, NULL,
            s_tex_scratch, tex->width * 4u, 0);
        slot->offset = tex->offset;
        slot->pitch  = tex->pitch;
        slot->color  = tex->color;
        slot->palette = tex->palette;
        slot->hash   = hash;
        slot->last_used = s_tex_tick;
        slot->validated_frame = s_frame_id;
        if (match_idx < 0)
            tex_buckets_rebuild();
        return slot->srv;
    }

    if (slot->srv) { ID3D11ShaderResourceView_Release(slot->srv); slot->srv = NULL; }
    if (slot->tex) { ID3D11Texture2D_Release(slot->tex); slot->tex = NULL; }

    {
        D3D11_TEXTURE2D_DESC td;
        D3D11_SUBRESOURCE_DATA srd;
        memset(&td, 0, sizeof(td));
        td.Width = tex->width;
        td.Height = tex->height;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

        memset(&srd, 0, sizeof(srd));
        srd.pSysMem = s_tex_scratch;
        srd.SysMemPitch = tex->width * 4u;

        if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &td, &srd, &slot->tex))) {
            tex_buckets_rebuild();
            return NULL;
        }
        if (FAILED(ID3D11Device_CreateShaderResourceView(
                s_dev, (ID3D11Resource *)slot->tex, NULL, &slot->srv))) {
            ID3D11Texture2D_Release(slot->tex);
            slot->tex = NULL;
            tex_buckets_rebuild();
            return NULL;
        }
    }

    slot->offset = tex->offset;
    slot->width  = tex->width;
    slot->height = tex->height;
    slot->pitch  = tex->pitch;
    slot->color  = tex->color;
    slot->palette = tex->palette;
    slot->hash   = hash;
    slot->last_used = s_tex_tick;
    slot->validated_frame = s_frame_id;
    tex_buckets_rebuild();
    return slot->srv;
}

/* ── Render State Caches ──────────────────────────────────────────────── */

#define STATE_CACHE_SLOTS 32

static struct {
    uint32_t enable, src, dst, eq, mask;
    ID3D11BlendState *bs;
} s_blend_cache[STATE_CACHE_SLOTS];

static struct {
    uint32_t enable, func, write;
    ID3D11DepthStencilState *dss;
} s_ds_cache[STATE_CACHE_SLOTS];

static ID3D11SamplerState *s_samplers[4]; /* bit0: u clamp, bit1: v clamp */

static D3D11_BLEND map_gl_blend(uint32_t gl, int is_alpha)
{
    switch (gl) {
    case 0:      return D3D11_BLEND_ZERO;
    case 1:      return D3D11_BLEND_ONE;
    case 0x0300: return is_alpha ? D3D11_BLEND_SRC_ALPHA : D3D11_BLEND_SRC_COLOR;
    case 0x0301: return is_alpha ? D3D11_BLEND_INV_SRC_ALPHA : D3D11_BLEND_INV_SRC_COLOR;
    case 0x0302: return D3D11_BLEND_SRC_ALPHA;
    case 0x0303: return D3D11_BLEND_INV_SRC_ALPHA;
    case 0x0304: return D3D11_BLEND_DEST_ALPHA;
    case 0x0305: return D3D11_BLEND_INV_DEST_ALPHA;
    case 0x0306: return is_alpha ? D3D11_BLEND_DEST_ALPHA : D3D11_BLEND_DEST_COLOR;
    case 0x0307: return is_alpha ? D3D11_BLEND_INV_DEST_ALPHA : D3D11_BLEND_INV_DEST_COLOR;
    case 0x0308: return D3D11_BLEND_SRC_ALPHA_SAT;
    case 0x8001: return is_alpha ? D3D11_BLEND_BLEND_FACTOR : D3D11_BLEND_BLEND_FACTOR;
    case 0x8002: return D3D11_BLEND_INV_BLEND_FACTOR;
    default:     return D3D11_BLEND_ONE;
    }
}

static D3D11_BLEND_OP map_gl_blend_op(uint32_t eq)
{
    switch (eq) {
    case 0x800A: return D3D11_BLEND_OP_SUBTRACT;
    case 0x800B: return D3D11_BLEND_OP_REV_SUBTRACT;
    case 0x8007: return D3D11_BLEND_OP_MIN;
    case 0x8008: return D3D11_BLEND_OP_MAX;
    case 0x8006:
    default:     return D3D11_BLEND_OP_ADD;
    }
}

static D3D11_COMPARISON_FUNC map_gl_cmp(uint32_t fn)
{
    switch (fn) {
    case 0x200: return D3D11_COMPARISON_NEVER;
    case 0x201: return D3D11_COMPARISON_LESS;
    case 0x202: return D3D11_COMPARISON_EQUAL;
    case 0x203: return D3D11_COMPARISON_LESS_EQUAL;
    case 0x204: return D3D11_COMPARISON_GREATER;
    case 0x205: return D3D11_COMPARISON_NOT_EQUAL;
    case 0x206: return D3D11_COMPARISON_GREATER_EQUAL;
    case 0x207:
    default:    return D3D11_COMPARISON_ALWAYS;
    }
}

static ID3D11BlendState *get_blend_state(const Nv2aRenderState *rs)
{
    UINT8 mask = 0;
    D3D11_BLEND_DESC bd;
    int free_idx = 0;

    if (rs->color_mask & 0x00010000u) mask |= D3D11_COLOR_WRITE_ENABLE_RED;
    if (rs->color_mask & 0x00000100u) mask |= D3D11_COLOR_WRITE_ENABLE_GREEN;
    if (rs->color_mask & 0x00000001u) mask |= D3D11_COLOR_WRITE_ENABLE_BLUE;
    if (rs->color_mask & 0x01000000u) mask |= D3D11_COLOR_WRITE_ENABLE_ALPHA;
    if (rs->color_mask == 0)
        mask = D3D11_COLOR_WRITE_ENABLE_ALL;

    for (int i = 0; i < STATE_CACHE_SLOTS; i++) {
        if (s_blend_cache[i].bs &&
            s_blend_cache[i].enable == rs->blend_enable &&
            s_blend_cache[i].src    == rs->blend_src    &&
            s_blend_cache[i].dst    == rs->blend_dst    &&
            s_blend_cache[i].eq     == rs->blend_eq     &&
            s_blend_cache[i].mask   == (uint32_t)mask) {
            return s_blend_cache[i].bs;
        }
        if (!s_blend_cache[i].bs)
            free_idx = i;
    }

    if (s_blend_cache[free_idx].bs)
        ID3D11BlendState_Release(s_blend_cache[free_idx].bs);

    memset(&bd, 0, sizeof(bd));
    bd.RenderTarget[0].BlendEnable = rs->blend_enable ? TRUE : FALSE;
    bd.RenderTarget[0].SrcBlend = map_gl_blend(rs->blend_src, 0);
    bd.RenderTarget[0].DestBlend = map_gl_blend(rs->blend_dst, 0);
    bd.RenderTarget[0].BlendOp = map_gl_blend_op(rs->blend_eq);
    bd.RenderTarget[0].SrcBlendAlpha = map_gl_blend(rs->blend_src, 1);
    bd.RenderTarget[0].DestBlendAlpha = map_gl_blend(rs->blend_dst, 1);
    bd.RenderTarget[0].BlendOpAlpha = map_gl_blend_op(rs->blend_eq);
    bd.RenderTarget[0].RenderTargetWriteMask = mask;

    s_blend_cache[free_idx].enable = rs->blend_enable;
    s_blend_cache[free_idx].src    = rs->blend_src;
    s_blend_cache[free_idx].dst    = rs->blend_dst;
    s_blend_cache[free_idx].eq     = rs->blend_eq;
    s_blend_cache[free_idx].mask   = (uint32_t)mask;
    ID3D11Device_CreateBlendState(s_dev, &bd, &s_blend_cache[free_idx].bs);
    return s_blend_cache[free_idx].bs;
}

static ID3D11DepthStencilState *get_depth_state(const Nv2aRenderState *rs)
{
    D3D11_DEPTH_STENCIL_DESC dsd;
    int free_idx = 0;

    for (int i = 0; i < STATE_CACHE_SLOTS; i++) {
        if (s_ds_cache[i].dss &&
            s_ds_cache[i].enable == rs->depth_test_enable &&
            s_ds_cache[i].func   == rs->depth_func        &&
            s_ds_cache[i].write  == rs->depth_write) {
            return s_ds_cache[i].dss;
        }
        if (!s_ds_cache[i].dss)
            free_idx = i;
    }

    if (s_ds_cache[free_idx].dss)
        ID3D11DepthStencilState_Release(s_ds_cache[free_idx].dss);

    memset(&dsd, 0, sizeof(dsd));
    dsd.DepthEnable = rs->depth_test_enable ? TRUE : FALSE;
    dsd.DepthWriteMask = rs->depth_write
        ? D3D11_DEPTH_WRITE_MASK_ALL
        : D3D11_DEPTH_WRITE_MASK_ZERO;
    dsd.DepthFunc = map_gl_cmp(rs->depth_func);

    s_ds_cache[free_idx].enable = rs->depth_test_enable;
    s_ds_cache[free_idx].func   = rs->depth_func;
    s_ds_cache[free_idx].write  = rs->depth_write;
    ID3D11Device_CreateDepthStencilState(s_dev, &dsd, &s_ds_cache[free_idx].dss);
    return s_ds_cache[free_idx].dss;
}

static ID3D11SamplerState *get_sampler(uint32_t addr_u, uint32_t addr_v)
{
    int cu = (addr_u == 3u) ? 1 : 0;
    int cv = (addr_v == 3u) ? 1 : 0;
    int idx = cu | (cv << 1);

    if (!s_samplers[idx]) {
        D3D11_SAMPLER_DESC sd;
        memset(&sd, 0, sizeof(sd));
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU = cu ? D3D11_TEXTURE_ADDRESS_CLAMP : D3D11_TEXTURE_ADDRESS_WRAP;
        sd.AddressV = cv ? D3D11_TEXTURE_ADDRESS_CLAMP : D3D11_TEXTURE_ADDRESS_WRAP;
        sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxAnisotropy = 1;
        sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        ID3D11Device_CreateSamplerState(s_dev, &sd, &s_samplers[idx]);
    }
    return s_samplers[idx];
}

/* ── Window & SwapChain Management ────────────────────────────────────── */

static void toggle_fullscreen(HWND hwnd)
{
    DWORD style = (DWORD)GetWindowLongW(hwnd, GWL_STYLE);
    if (!s_fullscreen) {
        MONITORINFO mi = { sizeof(mi) };
        GetWindowPlacement(hwnd, &s_saved_wp);
        if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi)) {
            SetWindowLongW(hwnd, GWL_STYLE, (LONG)(style & ~WS_OVERLAPPEDWINDOW));
            SetWindowPos(hwnd, HWND_TOP,
                         mi.rcMonitor.left, mi.rcMonitor.top,
                         mi.rcMonitor.right - mi.rcMonitor.left,
                         mi.rcMonitor.bottom - mi.rcMonitor.top,
                         SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
            s_fullscreen = true;
        }
    } else {
        SetWindowLongW(hwnd, GWL_STYLE, (LONG)(style | WS_OVERLAPPEDWINDOW));
        SetWindowPlacement(hwnd, &s_saved_wp);
        SetWindowPos(hwnd, NULL, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                     SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        s_fullscreen = false;
    }
}

static LRESULT CALLBACK d3d11_wndproc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    switch (msg) {
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN: {
        int vk = (int)wparam;
        int side = xbox_InputWin32SideVk(vk, (uint32_t)lparam);
        xbox_InputKeySet(vk, 1);
        if (side)
            xbox_InputKeySet(side, 1);
        if (vk == VK_F11 || (vk == VK_RETURN && (GetKeyState(VK_MENU) & 0x8000))) {
            toggle_fullscreen(hwnd);
            return 0;
        }
        return 0;
    }
    case WM_KEYUP:
    case WM_SYSKEYUP: {
        int vk = (int)wparam;
        int side = xbox_InputWin32SideVk(vk, (uint32_t)lparam);
        xbox_InputKeySet(vk, 0);
        if (side)
            xbox_InputKeySet(side, 0);
        return 0;
    }
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
    case WM_MBUTTONDOWN:
    case WM_MBUTTONUP:
    case WM_XBUTTONDOWN:
    case WM_XBUTTONUP: {
        int down = 0;
        int mvk = xbox_InputWin32MouseVk((unsigned)msg, (uint32_t)wparam, &down);
        if (mvk)
            xbox_InputKeySet(mvk, down);
        break;
    }
    case WM_KILLFOCUS:
        xbox_InputKeysClear();
        return 0;
    case WM_SIZE:
        if (wparam != SIZE_MINIMIZED) {
            UINT nw = (UINT)LOWORD(lparam);
            UINT nh = (UINT)HIWORD(lparam);
            if (nw > 0 && nh > 0 && (nw != s_client_w || nh != s_client_h)) {
                s_client_w = nw;
                s_client_h = nh;
                s_resize_pending = true;
            }
        }
        return 0;
    case WM_CLOSE:
    case WM_DESTROY:
        dump_diag_summary();
        recomp_exit_hook_run("window");
        ExitProcess(0);
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

static bool create_render_targets(UINT w, UINT h)
{
    ID3D11Texture2D *bb = NULL;
    D3D11_TEXTURE2D_DESC dsd;

    if (s_rtv) { ID3D11RenderTargetView_Release(s_rtv); s_rtv = NULL; }
    s_msaa_va = 0;
    s_fb_h = 480u;

    if (s_dsv) { ID3D11DepthStencilView_Release(s_dsv); s_dsv = NULL; }
    if (s_ds_tex) { ID3D11Texture2D_Release(s_ds_tex); s_ds_tex = NULL; }

    if (FAILED(IDXGISwapChain_GetBuffer(s_chain, 0, &IID_ID3D11Texture2D, (void **)&bb)))
        return false;
    if (FAILED(ID3D11Device_CreateRenderTargetView(s_dev, (ID3D11Resource *)bb, NULL, &s_rtv))) {
        ID3D11Texture2D_Release(bb);
        return false;
    }
    ID3D11Texture2D_Release(bb);

    memset(&dsd, 0, sizeof(dsd));
    dsd.Width = w;
    dsd.Height = h;
    dsd.MipLevels = 1;
    dsd.ArraySize = 1;
    dsd.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    dsd.SampleDesc.Count = 1;
    dsd.Usage = D3D11_USAGE_DEFAULT;
    dsd.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &dsd, NULL, &s_ds_tex)))
        return false;
    if (FAILED(ID3D11Device_CreateDepthStencilView(s_dev, (ID3D11Resource *)s_ds_tex, NULL, &s_dsv)))
        return false;

    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 1, &s_rtv, s_dsv);
    return true;
}

static bool lazy_init(void)
{
    WNDCLASSEXW wc;
    RECT rc;
    DXGI_SWAP_CHAIN_DESC scd;
    D3D_FEATURE_LEVEL fl;
    ID3DBlob *vsb = NULL, *psb = NULL, *err = NULL;
    D3D11_INPUT_ELEMENT_DESC ied[7];
    D3D11_BUFFER_DESC cbd;
    D3D11_RASTERIZER_DESC rsd;

    if (s_init_attempted)
        return s_init_ok;
    s_init_attempted = true;

    s_client_w = (s_cfg_set && s_cfg.width  >= 320) ? (UINT)s_cfg.width  : 1280u;
    s_client_h = (s_cfg_set && s_cfg.height >= 240) ? (UINT)s_cfg.height : 720u;

    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = d3d11_wndproc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.lpszClassName = L"AnimaniRecompD3D11";
    RegisterClassExW(&wc);

    rc.left = 0; rc.top = 0;
    rc.right = (LONG)s_client_w;
    rc.bottom = (LONG)s_client_h;
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);

    s_hwnd = CreateWindowExW(
        0, wc.lpszClassName, L"Animaniacs: The Great Edgar Hunt",
        WS_OVERLAPPEDWINDOW | WS_VISIBLE,
        CW_USEDEFAULT, CW_USEDEFAULT,
        rc.right - rc.left, rc.bottom - rc.top,
        NULL, NULL, wc.hInstance, NULL);
    if (!s_hwnd)
        return false;

    if (s_cfg_set && (s_cfg.display_mode == ANIMANI_DISPLAY_FULLSCREEN ||
                      s_cfg.display_mode == ANIMANI_DISPLAY_BORDERLESS)) {
        toggle_fullscreen(s_hwnd);
    }

    memset(&scd, 0, sizeof(scd));
    scd.BufferCount = 2;
    scd.BufferDesc.Width = s_client_w;
    scd.BufferDesc.Height = s_client_h;
    scd.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.OutputWindow = s_hwnd;
    scd.SampleDesc.Count = 1;
    scd.Windowed = TRUE;
    scd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    if (FAILED(D3D11CreateDeviceAndSwapChain(
            NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION,
            &scd, &s_chain, &s_dev, &fl, &s_ctx))) {
        return false;
    }

    if (!create_render_targets(s_client_w, s_client_h))
        return false;

    if (FAILED(D3DCompile(s_hlsl_src, sizeof(s_hlsl_src) - 1, "nv2a_d3d11",
                          NULL, NULL, "vs_main", "vs_4_0", 0, 0, &vsb, &err))) {
        if (err) {
            fprintf(stderr, "[D3D11] VS compile error: %s\n",
                    (const char *)ID3D10Blob_GetBufferPointer(err));
            ID3D10Blob_Release(err);
        }
        return false;
    }
    if (err) { ID3D10Blob_Release(err); err = NULL; }

    if (FAILED(D3DCompile(s_hlsl_src, sizeof(s_hlsl_src) - 1, "nv2a_d3d11",
                          NULL, NULL, "ps_main", "ps_4_0", 0, 0, &psb, &err))) {
        if (err) {
            fprintf(stderr, "[D3D11] PS compile error: %s\n",
                    (const char *)ID3D10Blob_GetBufferPointer(err));
            ID3D10Blob_Release(err);
        }
        ID3D10Blob_Release(vsb);
        return false;
    }
    if (err) { ID3D10Blob_Release(err); err = NULL; }

    ID3D11Device_CreateVertexShader(
        s_dev, ID3D10Blob_GetBufferPointer(vsb),
        ID3D10Blob_GetBufferSize(vsb), NULL, &s_vs);
    ID3D11Device_CreatePixelShader(
        s_dev, ID3D10Blob_GetBufferPointer(psb),
        ID3D10Blob_GetBufferSize(psb), NULL, &s_ps);

    memset(ied, 0, sizeof(ied));
    ied[0].SemanticName = "POSITION";
    ied[0].Format = DXGI_FORMAT_R32G32B32_FLOAT;
    ied[0].AlignedByteOffset = 0;
    ied[0].InputSlotClass = D3D11_INPUT_PER_VERTEX_DATA;

    ied[1].SemanticName = "TEXCOORD";
    ied[1].SemanticIndex = 0;
    ied[1].Format = DXGI_FORMAT_R32_FLOAT;
    ied[1].AlignedByteOffset = 12;
    ied[1].InputSlotClass = D3D11_INPUT_PER_VERTEX_DATA;

    ied[2].SemanticName = "COLOR";
    ied[2].Format = DXGI_FORMAT_R32_UINT;
    ied[2].AlignedByteOffset = 16;
    ied[2].InputSlotClass = D3D11_INPUT_PER_VERTEX_DATA;

    ied[3].SemanticName = "TEXCOORD";
    ied[3].SemanticIndex = 1;
    ied[3].Format = DXGI_FORMAT_R32G32_FLOAT;
    ied[3].AlignedByteOffset = 20;
    ied[3].InputSlotClass = D3D11_INPUT_PER_VERTEX_DATA;

    ied[4].SemanticName = "COLOR";
    ied[4].SemanticIndex = 1;
    ied[4].Format = DXGI_FORMAT_R32_UINT;
    ied[4].AlignedByteOffset = 28;
    ied[4].InputSlotClass = D3D11_INPUT_PER_VERTEX_DATA;

    ied[5].SemanticName = "TEXCOORD";
    ied[5].SemanticIndex = 2;
    ied[5].Format = DXGI_FORMAT_R32G32_FLOAT;
    ied[5].AlignedByteOffset = 32;
    ied[5].InputSlotClass = D3D11_INPUT_PER_VERTEX_DATA;

    ied[6].SemanticName = "TEXCOORD";
    ied[6].SemanticIndex = 3;
    ied[6].Format = DXGI_FORMAT_R32_FLOAT;
    ied[6].AlignedByteOffset = 40;
    ied[6].InputSlotClass = D3D11_INPUT_PER_VERTEX_DATA;

    ID3D11Device_CreateInputLayout(
        s_dev, ied, 7,
        ID3D10Blob_GetBufferPointer(vsb),
        ID3D10Blob_GetBufferSize(vsb), &s_il);
    ID3D10Blob_Release(vsb);
    ID3D10Blob_Release(psb);

    memset(&cbd, 0, sizeof(cbd));
    cbd.ByteWidth = sizeof(D3D11Nv2aCB);
    cbd.Usage = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    ID3D11Device_CreateBuffer(s_dev, &cbd, NULL, &s_cb);

    memset(&rsd, 0, sizeof(rsd));
    rsd.FillMode = D3D11_FILL_SOLID;
    rsd.CullMode = D3D11_CULL_NONE;
    rsd.DepthClipEnable = TRUE;
    rsd.ScissorEnable = TRUE;
    ID3D11Device_CreateRasterizerState(s_dev, &rsd, &s_rs_none);

    s_fps_t0 = GetTickCount();
    tex_buckets_rebuild();
    s_init_ok = true;
    fprintf(stderr, "  [D3D11] GPU backend initialized (%ux%u)\n",
            s_client_w, s_client_h);
    fflush(stderr);
    return true;
}

static void handle_resize(void)
{
    if (!s_resize_pending || !s_chain)
        return;
    s_resize_pending = false;
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 0, NULL, NULL);
    if (s_rtv) { ID3D11RenderTargetView_Release(s_rtv); s_rtv = NULL; }
    s_msaa_va = 0;
    s_fb_h = 480u;

    if (s_dsv) { ID3D11DepthStencilView_Release(s_dsv); s_dsv = NULL; }
    if (s_ds_tex) { ID3D11Texture2D_Release(s_ds_tex); s_ds_tex = NULL; }
    if (SUCCEEDED(IDXGISwapChain_ResizeBuffers(
            s_chain, 0, s_client_w, s_client_h, DXGI_FORMAT_UNKNOWN, 0))) {
        create_render_targets(s_client_w, s_client_h);
    }
}

static void compute_fb_dims(const Nv2aSurface *s, uint32_t *out_w, uint32_t *out_h)
{
    uint32_t aa_sy = (s->aa_sy > 0u) ? s->aa_sy : 1u;
    uint32_t fb_w = (s->pitch && s->bytes_per_pixel)
        ? (s->pitch / s->bytes_per_pixel)
        : (s->clip_x + s->width);
    uint32_t req_h = s->clip_y + s->height;
    uint32_t fb_h;

    if (s->clip_x + s->width > fb_w)
        fb_w = s->clip_x + s->width;
    if (fb_w == 0u)
        fb_w = 640u;

    if (req_h > s_fb_h)
        s_fb_h = req_h;
    fb_h = (s_fb_h >= 480u * aa_sy) ? s_fb_h : (480u * aa_sy);
    if (fb_w < 640u && req_h > 0u)
        fb_h = req_h;

    *out_w = fb_w;
    *out_h = fb_h;
}

static void set_letterbox_viewport_and_scissor(const Nv2aSurface *s,
                                               uint32_t fb_w, uint32_t fb_h)
{
    D3D11_VIEWPORT vp;
    D3D11_RECT sr;
    float cw = (float)s_client_w;
    float ch = (float)s_client_h;
    float target_aspect = 4.0f / 3.0f;
    float vw = cw, vh = ch, vx = 0.0f, vy = 0.0f;

    if (cw / ch > target_aspect) {
        vw = ch * target_aspect;
        vx = (cw - vw) * 0.5f;
    } else {
        vh = cw / target_aspect;
        vy = (ch - vh) * 0.5f;
    }
    vp.TopLeftX = vx;
    vp.TopLeftY = vy;
    vp.Width    = vw;
    vp.Height   = vh;
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);

    if (s && s->width > 0u && s->height > 0u && fb_w > 0u && fb_h > 0u) {
        sr.left   = (LONG)(vx + ((float)s->clip_x / (float)fb_w) * vw);
        sr.top    = (LONG)(vy + ((float)s->clip_y / (float)fb_h) * vh);
        sr.right  = (LONG)(vx + ((float)(s->clip_x + s->width)  / (float)fb_w) * vw + 0.5f);
        sr.bottom = (LONG)(vy + ((float)(s->clip_y + s->height) / (float)fb_h) * vh + 0.5f);
        if (sr.left < 0) sr.left = 0;
        if (sr.top < 0) sr.top = 0;
        if (sr.right > (LONG)s_client_w) sr.right = (LONG)s_client_w;
        if (sr.bottom > (LONG)s_client_h) sr.bottom = (LONG)s_client_h;
        if (sr.right < sr.left) sr.right = sr.left;
        if (sr.bottom < sr.top) sr.bottom = sr.top;
    } else {
        sr.left = 0;
        sr.top = 0;
        sr.right = (LONG)s_client_w;
        sr.bottom = (LONG)s_client_h;
    }
    ID3D11DeviceContext_RSSetScissorRects(s_ctx, 1, &sr);
}

/* ── Nv2aBackend Callbacks ────────────────────────────────────────────── */

static void backend_clear(const Nv2aSurface *s, const Nv2aRenderState *rs,
                          uint32_t flags, uint32_t argb, uint32_t zstencil)
{
    bool is_msaa;
    bool skip_color;

    (void)rs;
    if (!lazy_init())
        return;
    handle_resize();

    is_msaa = s && (s->aa_sx > 1u || s->aa_sy > 1u);
    if (is_msaa)
        s_msaa_va = s->color_va & 0x0FFFFFFFu;
    if (s && (s->clip_y + s->height > s_fb_h))
        s_fb_h = s->clip_y + s->height;
    skip_color = (!is_msaa && s_msaa_va != 0u);

    if ((flags & 0xF0u) && !skip_color) {
        float rgba[4];
        rgba[0] = (float)((argb >> 16) & 0xFFu) / 255.0f;
        rgba[1] = (float)((argb >>  8) & 0xFFu) / 255.0f;
        rgba[2] = (float)((argb      ) & 0xFFu) / 255.0f;
        rgba[3] = (float)((argb >> 24) & 0xFFu) / 255.0f;
        ID3D11DeviceContext_ClearRenderTargetView(s_ctx, s_rtv, rgba);
    }
    if (flags & 0x03u) {
        UINT cflags = 0;
        float depth = (float)(zstencil >> 8) / 16777215.0f;
        UINT8 stencil = (UINT8)(zstencil & 0xFFu);
        if (flags & 0x01u) cflags |= D3D11_CLEAR_DEPTH;
        if (flags & 0x02u) cflags |= D3D11_CLEAR_STENCIL;
        ID3D11DeviceContext_ClearDepthStencilView(s_ctx, s_dsv, cflags, depth, stencil);
    }
}

static void backend_draw(const Nv2aSurface *s, const Nv2aBatch *b)
{
    D3D11_MAPPED_SUBRESOURCE map;
    ID3D11ShaderResourceView *srv = NULL;
    ID3D11ShaderResourceView *srv1 = NULL;
    ID3D11ShaderResourceView *srvs[2];
    ID3D11SamplerState *smps[2];
    ID3D11DepthStencilView *dsv;
    uint32_t fb_w, fb_h;
    D3D11Nv2aCB cb;
    UINT stride = sizeof(Nv2aVertex);
    UINT offset = 0;
    bool is_msaa;

    if (!s || !b || !b->vertices || b->count == 0 || !b->state)
        return;
    if (!lazy_init())
        return;
    handle_resize();

    s_diag_draws_total++;
    is_msaa = (s->aa_sx > 1u || s->aa_sy > 1u);
    if (is_msaa) {
        s_msaa_va = s->color_va & 0x0FFFFFFFu;
    } else {
        s_diag_draws_non_msaa++;
        if (s_msaa_va != 0u && b->texture &&
            (b->texture->offset & 0x0FFFFFFFu) == s_msaa_va) {
            /* Skip redundant 2x MSAA -> display resolve pass; s_rtv already holds the frame. */
            s_diag_draws_msaa_skip++;
            return;
        }
    }

    if (b->count > s_vb_cap_verts) {
        D3D11_BUFFER_DESC vbd;
        UINT new_cap = b->count;
        if (new_cap < 65536u)
            new_cap = 65536u;
        if (s_vb) { ID3D11Buffer_Release(s_vb); s_vb = NULL; }
        memset(&vbd, 0, sizeof(vbd));
        vbd.ByteWidth = new_cap * sizeof(Nv2aVertex);
        vbd.Usage = D3D11_USAGE_DYNAMIC;
        vbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        vbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(ID3D11Device_CreateBuffer(s_dev, &vbd, NULL, &s_vb)))
            return;
        s_vb_cap_verts = new_cap;
    }

    if (FAILED(ID3D11DeviceContext_Map(
            s_ctx, (ID3D11Resource *)s_vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &map)))
        return;
    memcpy(map.pData, b->vertices, b->count * sizeof(Nv2aVertex));
    ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)s_vb, 0);

    if (b->vertices[0].diffuse == 0u)
        s_diag_draws_diffuse0++;

    if (b->texture) {
        srv = get_or_upload_texture(b->texture);
        if (srv) {
            s_diag_draws_tex_ok++;
            s_diag_fmt_ok[b->texture->color & 0xFFu]++;
        } else {
            s_diag_draws_tex_fail++;
        }
    } else {
        s_diag_draws_notex++;
    }

    if (b->texture1) {
        srv1 = get_or_upload_texture(b->texture1);
        if (srv1)
            s_diag_draws_tex1_ok++;
    }

    compute_fb_dims(s, &fb_w, &fb_h);
    memset(&cb, 0, sizeof(cb));
    cb.surf_w = (float)fb_w;
    cb.surf_h = (float)fb_h;
    cb.depth_scale = (b->state->depth_max > 1.0f) ? b->state->depth_max : 1.0f;
    cb.tex_w = b->texture ? (float)b->texture->width : 1.0f;
    cb.tex_h = b->texture ? (float)b->texture->height : 1.0f;
    cb.tex1_w = b->texture1 ? (float)b->texture1->width : 1.0f;
    cb.tex1_h = b->texture1 ? (float)b->texture1->height : 1.0f;
    cb.has_tex = srv ? 1u : 0u;
    cb.has_tex1 = srv1 ? 1u : 0u;
    cb.alpha_test = b->state->alpha_test_enable ? 1u : 0u;
    cb.alpha_func = b->state->alpha_func;
    cb.alpha_ref = (float)b->state->alpha_ref / 255.0f;
    if (b->combiner) {
        s_diag_draws_rc++;
        cb.rc_seen = 1u;
        cb.rc_control = b->combiner->control;
        cb.rc_stage_program = b->combiner->stage_program;
        cb.rc_fog_color = b->fog_color;
        cb.rc_final0 = b->combiner->final0;
        cb.rc_final1 = b->combiner->final1;
        cb.rc_final_c0 = b->combiner->final_c0;
        cb.rc_final_c1 = b->combiner->final_c1;
        uint32_t n = b->combiner->control & 0xFFu;
        if (n > 8u)
            n = 8u;
        for (uint32_t s_idx = 0; s_idx < n; s_idx++) {
            cb.rc_stage[s_idx][0] = b->combiner->color_icw[s_idx];
            cb.rc_stage[s_idx][1] = b->combiner->color_ocw[s_idx];
            cb.rc_stage[s_idx][2] = b->combiner->alpha_icw[s_idx];
            cb.rc_stage[s_idx][3] = b->combiner->alpha_ocw[s_idx];
            cb.rc_factor[s_idx][0] = b->combiner->factor0[s_idx];
            cb.rc_factor[s_idx][1] = b->combiner->factor1[s_idx];
        }
    }

    if (SUCCEEDED(ID3D11DeviceContext_Map(
            s_ctx, (ID3D11Resource *)s_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &map))) {
        memcpy(map.pData, &cb, sizeof(cb));
        ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)s_cb, 0);
    }

    set_letterbox_viewport_and_scissor(s, fb_w, fb_h);
    dsv = (b->state->zeta_va != 0u) ? s_dsv : NULL;
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 1, &s_rtv, dsv);
    ID3D11DeviceContext_IASetInputLayout(s_ctx, s_il);
    ID3D11DeviceContext_IASetPrimitiveTopology(s_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_IASetVertexBuffers(s_ctx, 0, 1, &s_vb, &stride, &offset);

    ID3D11DeviceContext_VSSetShader(s_ctx, s_vs, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(s_ctx, 0, 1, &s_cb);
    ID3D11DeviceContext_PSSetShader(s_ctx, s_ps, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(s_ctx, 0, 1, &s_cb);
    srvs[0] = srv;
    srvs[1] = srv1;
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 2, srvs);
    smps[0] = b->texture ? get_sampler(b->texture->addr_u, b->texture->addr_v) : get_sampler(3u, 3u);
    smps[1] = b->texture1 ? get_sampler(b->texture1->addr_u, b->texture1->addr_v) : get_sampler(3u, 3u);
    ID3D11DeviceContext_PSSetSamplers(s_ctx, 0, 2, smps);

    ID3D11DeviceContext_RSSetState(s_ctx, s_rs_none);
    {
        float bf[4] = {
            (float)((b->state->blend_color >> 16) & 0xFFu) / 255.0f,
            (float)((b->state->blend_color >>  8) & 0xFFu) / 255.0f,
            (float)((b->state->blend_color      ) & 0xFFu) / 255.0f,
            (float)((b->state->blend_color >> 24) & 0xFFu) / 255.0f
        };
        ID3D11DeviceContext_OMSetBlendState(s_ctx, get_blend_state(b->state), bf, 0xFFFFFFFFu);
    }
    ID3D11DeviceContext_OMSetDepthStencilState(
        s_ctx, get_depth_state(b->state), b->state->stencil_ref);

    ID3D11DeviceContext_Draw(s_ctx, b->count, 0);
    s_frame_draws++;
}

static void backend_flip(void)
{
    MSG msg;
    DWORD now;
    UINT sync_interval;

    if (!lazy_init())
        return;

    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    {
        const char *fp = getenv("RECOMP_FLIP_PACING");
        bool flip_paced = (fp && fp[0] != '\0' && strcmp(fp, "0") != 0);
        sync_interval = (flip_paced || (s_cfg_set && !s_cfg.vsync)) ? 0u : 1u;
    }
    IDXGISwapChain_Present(s_chain, sync_interval, 0);

    s_frame_id++;
    s_fps_flips++;
    now = GetTickCount();
    if (now - s_fps_t0 >= 1000u) {
        wchar_t title[160];
        double fps = (double)s_fps_flips * 1000.0 / (double)(now - s_fps_t0);
        _snwprintf(title, 159,
                   L"Animaniacs: The Great Edgar Hunt | D3D11 | %.1f FPS | draws: %u",
                   fps, (unsigned)s_frame_draws);
        title[159] = 0;
        SetWindowTextW(s_hwnd, title);
        s_fps_t0 = now;
        s_fps_flips = 0;
    }
    s_frame_draws = 0;
}

static const Nv2aBackend s_d3d11_backend = {
    backend_clear,
    backend_draw,
    backend_flip
};

bool animani_d3d11_backend_enabled(void)
{
    if (env_truthy("RECOMP_HEADLESS") || env_truthy("RECOMP_SW_RASTER"))
        return false;
    return true;
}

void animani_d3d11_backend_register(const AnimaniConfig *cfg)
{
    if (cfg) {
        s_cfg = *cfg;
        s_cfg_set = true;
    }
    if (!animani_d3d11_backend_enabled())
        return;
    nv2a_backend_register(&s_d3d11_backend);
    s_registered = true;
}

void animani_d3d11_backend_shutdown(void)
{
    dump_diag_summary();
    if (s_registered) {
        nv2a_backend_register(NULL);
        s_registered = false;
    }
    for (int i = 0; i < TEX_CACHE_SLOTS; i++) {
        if (s_tex_cache[i].srv) ID3D11ShaderResourceView_Release(s_tex_cache[i].srv);
        if (s_tex_cache[i].tex) ID3D11Texture2D_Release(s_tex_cache[i].tex);
        memset(&s_tex_cache[i], 0, sizeof(s_tex_cache[i]));
    }
    for (int i = 0; i < TEX_HASH_BUCKETS; i++)
        s_tex_buckets[i] = -1;
    for (int i = 0; i < STATE_CACHE_SLOTS; i++) {
        if (s_blend_cache[i].bs) { ID3D11BlendState_Release(s_blend_cache[i].bs); s_blend_cache[i].bs = NULL; }
        if (s_ds_cache[i].dss) { ID3D11DepthStencilState_Release(s_ds_cache[i].dss); s_ds_cache[i].dss = NULL; }
    }
    for (int i = 0; i < 4; i++) {
        if (s_samplers[i]) { ID3D11SamplerState_Release(s_samplers[i]); s_samplers[i] = NULL; }
    }
    free(s_tex_scratch);
    s_tex_scratch = NULL;
    s_tex_scratch_cap = 0;

    if (s_rs_none) { ID3D11RasterizerState_Release(s_rs_none); s_rs_none = NULL; }
    if (s_vb) { ID3D11Buffer_Release(s_vb); s_vb = NULL; }
    if (s_cb) { ID3D11Buffer_Release(s_cb); s_cb = NULL; }
    if (s_il) { ID3D11InputLayout_Release(s_il); s_il = NULL; }
    if (s_ps) { ID3D11PixelShader_Release(s_ps); s_ps = NULL; }
    if (s_vs) { ID3D11VertexShader_Release(s_vs); s_vs = NULL; }
    s_msaa_va = 0;
    s_fb_h = 480u;

    if (s_dsv) { ID3D11DepthStencilView_Release(s_dsv); s_dsv = NULL; }
    if (s_ds_tex) { ID3D11Texture2D_Release(s_ds_tex); s_ds_tex = NULL; }
    if (s_rtv) { ID3D11RenderTargetView_Release(s_rtv); s_rtv = NULL; }
    if (s_chain) { IDXGISwapChain_Release(s_chain); s_chain = NULL; }
    if (s_ctx) { ID3D11DeviceContext_Release(s_ctx); s_ctx = NULL; }
    if (s_dev) { ID3D11Device_Release(s_dev); s_dev = NULL; }
    if (s_hwnd) { DestroyWindow(s_hwnd); s_hwnd = NULL; }
    s_init_attempted = false;
    s_init_ok = false;
}

#else

bool animani_d3d11_backend_enabled(void)
{
    return false;
}

void animani_d3d11_backend_register(const AnimaniConfig *cfg)
{
    (void)cfg;
}

void animani_d3d11_backend_shutdown(void)
{
}

#endif
