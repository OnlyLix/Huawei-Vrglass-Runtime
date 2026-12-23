// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Menu pointer gun (Desert Eagle + SteamVR-like laser), see ov_gun.h.
 */
#include "ov_gun.h"
#include "ov_eagle_mesh.h"
#include "ov_hand_mesh.h"

#include "../../monado/src/xrt/drivers/huawei/hwrx_shm.h"

#include <d3dcompiler.h>
#include <mmsystem.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

int
ov_gun_test_mode(void)
{
	static int v = -1;
	if (v < 0) {
		const char *s = getenv("HWRX_GUN_TEST");
		v = (s != NULL && s[0] == '1') ? 1 : 0;
	}
	return v;
}

static void
gun_dump_bmp(ID3D11Device *dev, ID3D11DeviceContext *ctx, ID3D11Texture2D *src, int tag)
{
	static int counter = 0;
	if (counter >= 60) {
		return;
	}
	wchar_t path[MAX_PATH];
	swprintf(path, MAX_PATH, L"D:\\huawei\\monado\\tools\\overlay\\gun_dump_%02d_%d.bmp", counter++, tag);
	D3D11_TEXTURE2D_DESC sd;
	src->GetDesc(&sd);
	sd.Usage = D3D11_USAGE_STAGING;
	sd.BindFlags = 0;
	sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	sd.MiscFlags = 0;
	ID3D11Texture2D *stg = NULL;
	if (FAILED(dev->CreateTexture2D(&sd, NULL, &stg)) || stg == NULL) {
		return;
	}
	ctx->CopyResource(stg, src);
	D3D11_MAPPED_SUBRESOURCE map;
	if (SUCCEEDED(ctx->Map(stg, 0, D3D11_MAP_READ, 0, &map))) {
		int w = (int)sd.Width, h = (int)sd.Height;
		int row = (w * 3 + 3) & ~3;
		FILE *f = NULL;
		_wfopen_s(&f, path, L"wb");
		if (f != NULL) {
			BITMAPFILEHEADER fh;
			BITMAPINFOHEADER ih;
			memset(&fh, 0, sizeof(fh));
			memset(&ih, 0, sizeof(ih));
			fh.bfType = 0x4D42;
			fh.bfOffBits = sizeof(fh) + sizeof(ih);
			fh.bfSize = fh.bfOffBits + (DWORD)(row * h);
			ih.biSize = sizeof(ih);
			ih.biWidth = w;
			ih.biHeight = h;
			ih.biPlanes = 1;
			ih.biBitCount = 24;
			fwrite(&fh, 1, sizeof(fh), f);
			fwrite(&ih, 1, sizeof(ih), f);
			unsigned char *line = (unsigned char *)malloc((size_t)row);
			for (int y = h - 1; y >= 0; y--) {
				const unsigned char *s = (const unsigned char *)map.pData + (size_t)y * map.RowPitch;
				for (int x = 0; x < w; x++) {
					line[x * 3 + 0] = s[x * 4 + 0];
					line[x * 3 + 1] = s[x * 4 + 1];
					line[x * 3 + 2] = s[x * 4 + 2];
				}
				fwrite(line, 1, (size_t)row, f);
			}
			free(line);
			fclose(f);
		}
		ctx->Unmap(stg, 0);
	}
	stg->Release();
}

/* ------------------------------------------------------------------ look */

#define GUN_TEX 1024
#define GUN_NEAR 0.02f
#define GUN_FAR 8.0f
#define GUN_QUAD_DIST 0.30f /* the per-eye impostor quad plane sits 30 cm ahead */
#define GUN_BEAM_W 0.0035f  /* SteamVR-like laser thickness (3.5 mm) */
#define GUN_TIP_SIZE 0.016f /* laser end dot (glow disc) */
#define GUN_TIP_CORE 0.007f
#define GUN_FLASH_MS 65
#define GUN_ANIM_MS 300
#define GUN_SHOT_DELAY_MS 30

#define GUN_LIGHT_X 0.30f
#define GUN_LIGHT_Y 0.90f
#define GUN_LIGHT_Z 0.30f

/* ---------------------------------------------------------------- helpers */

struct V3
{
	float x, y, z;
};

static inline V3
v3(float x, float y, float z)
{
	V3 o = {x, y, z};
	return o;
}

static inline V3
vadd(V3 a, V3 b)
{
	return v3(a.x + b.x, a.y + b.y, a.z + b.z);
}

static inline V3
vsub(V3 a, V3 b)
{
	return v3(a.x - b.x, a.y - b.y, a.z - b.z);
}

static inline V3
vmul(V3 a, float s)
{
	return v3(a.x * s, a.y * s, a.z * s);
}

static inline float
vdot(V3 a, V3 b)
{
	return a.x * b.x + a.y * b.y + a.z * b.z;
}

static inline V3
vcross(V3 a, V3 b)
{
	return v3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
}

static inline V3
vnorm(V3 a)
{
	float l = sqrtf(vdot(a, a));
	if (l < 1e-8f) {
		return v3(0, 0, 0);
	}
	return vmul(a, 1.0f / l);
}

static V3
qrot(float qx, float qy, float qz, float qw, V3 p)
{
	float ox = 0, oy = 0, oz = 0;
	ov_quat_rotate(qx, qy, qz, qw, p.x, p.y, p.z, &ox, &oy, &oz);
	return v3(ox, oy, oz);
}

/* Row-vector 4x4 matrix: p' = p * M. */
struct M4
{
	float m[4][4];
};

static M4
m_identity(void)
{
	M4 r;
	memset(&r, 0, sizeof(r));
	r.m[0][0] = r.m[1][1] = r.m[2][2] = r.m[3][3] = 1.0f;
	return r;
}

static M4
m_mul(const M4 &a, const M4 &b)
{
	M4 r;
	memset(&r, 0, sizeof(r));
	for (int i = 0; i < 4; i++) {
		for (int j = 0; j < 4; j++) {
			float s = 0;
			for (int k = 0; k < 4; k++) {
				s += a.m[i][k] * b.m[k][j];
			}
			r.m[i][j] = s;
		}
	}
	return r;
}

/* Rigid pose (quat rotation + translation) as a row-vector matrix. */
static M4
m_pose(V3 t, float qx, float qy, float qz, float qw)
{
	M4 r = m_identity();
	V3 ax = qrot(qx, qy, qz, qw, v3(1, 0, 0));
	V3 ay = qrot(qx, qy, qz, qw, v3(0, 1, 0));
	V3 az = qrot(qx, qy, qz, qw, v3(0, 0, 1));
	r.m[0][0] = ax.x;
	r.m[0][1] = ax.y;
	r.m[0][2] = ax.z;
	r.m[1][0] = ay.x;
	r.m[1][1] = ay.y;
	r.m[1][2] = ay.z;
	r.m[2][0] = az.x;
	r.m[2][1] = az.y;
	r.m[2][2] = az.z;
	r.m[3][0] = t.x;
	r.m[3][1] = t.y;
	r.m[3][2] = t.z;
	return r;
}

static M4
m_translate(float x, float y, float z)
{
	M4 r = m_identity();
	r.m[3][0] = x;
	r.m[3][1] = y;
	r.m[3][2] = z;
	return r;
}

static M4
m_scale(float s)
{
	M4 r = m_identity();
	r.m[0][0] = s;
	r.m[1][1] = s;
	r.m[2][2] = s;
	return r;
}

static M4
m_rotx(float a)
{
	M4 r = m_identity();
	float c = cosf(a), s = sinf(a);
	/* row-vector rotation about +X by a: forward (0,0,-1) -> (0, sin a, -cos a) */
	r.m[1][1] = c;
	r.m[1][2] = s;
	r.m[2][1] = -s;
	r.m[2][2] = c;
	return r;
}

static V3
xform(const M4 &m, V3 p)
{
	return v3(p.x * m.m[0][0] + p.y * m.m[1][0] + p.z * m.m[2][0] + m.m[3][0],
	          p.x * m.m[0][1] + p.y * m.m[1][1] + p.z * m.m[2][1] + m.m[3][1],
	          p.x * m.m[0][2] + p.y * m.m[1][2] + p.z * m.m[2][2] + m.m[3][2]);
}

/* ------------------------------------------------------------------ D3D */

struct GunCB
{
	float model[16];
	float vp[16];
	float cam[4];
	float light[4];
};

struct GunDynV
{
	float p[3];
	float n[3];
	float c[4];
};

#define GUN_DYN_MAX 1024

struct OvGun
{
	ID3D11Device *dev = NULL;
	ID3D11DeviceContext *ctx = NULL;
	XrSession session = XR_NULL_HANDLE;
	XrSpace space = XR_NULL_HANDLE;

	XrSwapchain sc[2] = {XR_NULL_HANDLE, XR_NULL_HANDLE};
	std::vector<XrSwapchainImageD3D11KHR> images[2];

	ID3D11Texture2D *rt_own[2] = {NULL, NULL};
	ID3D11Texture2D *rt_msaa = NULL;
	ID3D11RenderTargetView *rtv = NULL;
	ID3D11Texture2D *ds_tex = NULL;
	ID3D11DepthStencilView *dsv = NULL;
	UINT samples = 4;

	ID3D11VertexShader *vs = NULL;
	ID3D11PixelShader *ps_lit = NULL;
	ID3D11PixelShader *ps_flat = NULL;
	ID3D11InputLayout *il = NULL;
	ID3D11Buffer *cb = NULL;
	ID3D11Buffer *vb_static = NULL;
	ID3D11Buffer *vb_slide = NULL;
	ID3D11Buffer *vb_hand = NULL;
	ID3D11Buffer *vb_dyn = NULL;
	ID3D11RasterizerState *rs = NULL;
	ID3D11DepthStencilState *ds_opaque = NULL;
	ID3D11DepthStencilState *ds_add = NULL;
	ID3D11BlendState *bs_add = NULL;

	XrCompositionLayerQuad layer[2];
	bool ready = false;

	/* firing state */
	uint64_t fire_start = 0; /* ms; recoil clock origin (can be in the future) */
	bool firing = false;
	bool pulse_pending = false;
	uint64_t pulse_at = 0;
	int hand = 1;

	/* haptics block */
	struct hwrx_shm_block *hap = NULL;

	/* gunshot wav */
	wchar_t wav_path[MAX_PATH] = {0};
	bool wav_ready = false;
	int wav_vol = -1;

	DWORD saved_rs = 0;
};

static const char *GUN_HLSL = R"(
cbuffer CB : register(b0) {
    row_major float4x4 uModel;
    row_major float4x4 uVP;
    float4 uCam;
    float4 uLight;
};
struct VSIn { float3 pos : POSITION; float3 nrm : NORMAL; float4 col : COLOR0; };
struct VSOut { float4 pos : SV_POSITION; float3 wp : TEXCOORD0; float3 wn : TEXCOORD1; float4 col : COLOR0; };
VSOut vs_main(VSIn v) {
    VSOut o;
    float4 w = float4(v.pos, 1.0);
    float4 wp = mul(w, uModel);
    o.wp = wp.xyz;
    o.pos = mul(wp, uVP);
    o.wn = mul(float4(v.nrm, 0.0), uModel).xyz;
    o.col = v.col;
    return o;
}
float4 ps_lit(VSOut i) : SV_Target {
    float3 n = normalize(i.wn);
    float3 L = normalize(uLight.xyz);
    float3 V = normalize(uCam.xyz - i.wp);
    float ndl = saturate(dot(n, L));
    float3 H = normalize(L + V);
    float sp = pow(saturate(dot(n, H)), 42.0) * i.col.a;
    float rim = pow(1.0 - saturate(dot(n, V)), 3.0) * 0.22;
    float3 c = i.col.rgb * (float3(0.30, 0.31, 0.35) + ndl * 0.95);
    c += sp * float3(1.0, 1.0, 1.0);
    c += rim * float3(0.45, 0.55, 0.75);
    return float4(c, 1.0);
}
float4 ps_flat(VSOut i) : SV_Target {
    return float4(i.col.rgb * i.col.a, 0.0);
}
)";

static bool
gun_compile(void **vs_blob, void **ps_lit_blob, void **ps_flat_blob)
{
	struct
	{
		const char *entry;
		const char *target;
		void **out;
	} jobs[3] = {
	    {"vs_main", "vs_4_0", vs_blob},
	    {"ps_lit", "ps_4_0", ps_lit_blob},
	    {"ps_flat", "ps_4_0", ps_flat_blob},
	};
	for (int i = 0; i < 3; i++) {
		ID3DBlob *b = NULL;
		ID3DBlob *err = NULL;
		HRESULT hr = D3DCompile(GUN_HLSL, strlen(GUN_HLSL), "ov_gun.hlsl", NULL, NULL, jobs[i].entry, jobs[i].target, 0,
		                        0, &b, &err);
		if (FAILED(hr) || b == NULL) {
			ov_log("gun: D3DCompile(%s) failed 0x%08lx: %s", jobs[i].entry, (unsigned long)hr,
			       err ? (const char *)err->GetBufferPointer() : "");
			if (err) err->Release();
			if (b) b->Release();
			return false;
		}
		if (err) err->Release();
		*jobs[i].out = b;
	}
	return true;
}

static bool
gun_create_targets(OvGun *g)
{
	/* MSAA colour target (shared by both eyes) + resolve targets. */
	D3D11_TEXTURE2D_DESC d = {};
	d.Width = GUN_TEX;
	d.Height = GUN_TEX;
	d.MipLevels = 1;
	d.ArraySize = 1;
	d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	d.SampleDesc.Count = g->samples;
	d.SampleDesc.Quality = 0;
	d.Usage = D3D11_USAGE_DEFAULT;
	d.BindFlags = D3D11_BIND_RENDER_TARGET;
	HRESULT hr = g->dev->CreateTexture2D(&d, NULL, &g->rt_msaa);
	if (FAILED(hr) && g->samples > 1) {
		g->samples = 1;
		d.SampleDesc.Count = 1;
		hr = g->dev->CreateTexture2D(&d, NULL, &g->rt_msaa);
	}
	if (FAILED(hr) || g->rt_msaa == NULL) {
		ov_log("gun: CreateTexture2D(rt) failed 0x%08lx", (unsigned long)hr);
		return false;
	}
	hr = g->dev->CreateRenderTargetView(g->rt_msaa, NULL, &g->rtv);
	if (FAILED(hr)) {
		return false;
	}
	D3D11_TEXTURE2D_DESC dd = {};
	dd.Width = GUN_TEX;
	dd.Height = GUN_TEX;
	dd.MipLevels = 1;
	dd.ArraySize = 1;
	dd.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
	dd.SampleDesc.Count = g->samples;
	dd.Usage = D3D11_USAGE_DEFAULT;
	dd.BindFlags = D3D11_BIND_DEPTH_STENCIL;
	hr = g->dev->CreateTexture2D(&dd, NULL, &g->ds_tex);
	if (FAILED(hr) || g->ds_tex == NULL) {
		ov_log("gun: CreateTexture2D(depth) failed 0x%08lx", (unsigned long)hr);
		return false;
	}
	hr = g->dev->CreateDepthStencilView(g->ds_tex, NULL, &g->dsv);
	if (FAILED(hr)) {
		return false;
	}

	D3D11_TEXTURE2D_DESC od = {};
	od.Width = GUN_TEX;
	od.Height = GUN_TEX;
	od.MipLevels = 1;
	od.ArraySize = 1;
	od.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	od.SampleDesc.Count = 1;
	od.Usage = D3D11_USAGE_DEFAULT;
	od.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
	for (int e = 0; e < 2; e++) {
		hr = g->dev->CreateTexture2D(&od, NULL, &g->rt_own[e]);
		if (FAILED(hr) || g->rt_own[e] == NULL) {
			ov_log("gun: CreateTexture2D(own %d) failed 0x%08lx", e, (unsigned long)hr);
			return false;
		}
	}
	return true;
}

static bool
gun_create_pipeline(OvGun *g)
{
	ID3DBlob *vsb = NULL, *plb = NULL, *pfb = NULL;
	if (!gun_compile((void **)&vsb, (void **)&plb, (void **)&pfb)) {
		return false;
	}
	HRESULT hr = g->dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), NULL, &g->vs);
	if (SUCCEEDED(hr)) {
		hr = g->dev->CreatePixelShader(plb->GetBufferPointer(), plb->GetBufferSize(), NULL, &g->ps_lit);
	}
	if (SUCCEEDED(hr)) {
		hr = g->dev->CreatePixelShader(pfb->GetBufferPointer(), pfb->GetBufferSize(), NULL, &g->ps_flat);
	}
	if (SUCCEEDED(hr)) {
		D3D11_INPUT_ELEMENT_DESC ie[3] = {
		    {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
		    {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
		    {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0},
		};
		hr = g->dev->CreateInputLayout(ie, 3, vsb->GetBufferPointer(), vsb->GetBufferSize(), &g->il);
	}
	vsb->Release();
	plb->Release();
	pfb->Release();
	if (FAILED(hr)) {
		ov_log("gun: pipeline creation failed 0x%08lx", (unsigned long)hr);
		return false;
	}

	D3D11_BUFFER_DESC cbd = {};
	cbd.ByteWidth = sizeof(GunCB);
	cbd.Usage = D3D11_USAGE_DYNAMIC;
	cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	if (FAILED(g->dev->CreateBuffer(&cbd, NULL, &g->cb))) {
		return false;
	}

	auto mk_vb = [&](const void *data, UINT bytes) -> ID3D11Buffer * {
		D3D11_BUFFER_DESC bd = {};
		bd.ByteWidth = bytes;
		bd.Usage = D3D11_USAGE_IMMUTABLE;
		bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
		D3D11_SUBRESOURCE_DATA sd = {};
		sd.pSysMem = data;
		ID3D11Buffer *b = NULL;
		if (FAILED(g->dev->CreateBuffer(&bd, &sd, &b))) {
			return NULL;
		}
		return b;
	};
	g->vb_static = mk_vb(OV_EAGLE_STATIC, (UINT)sizeof(OV_EAGLE_STATIC));
	g->vb_slide = mk_vb(OV_EAGLE_SLIDE, (UINT)sizeof(OV_EAGLE_SLIDE));
	g->vb_hand = mk_vb(OV_HAND_STATIC, (UINT)sizeof(OV_HAND_STATIC));
	if (g->vb_static == NULL || g->vb_slide == NULL || g->vb_hand == NULL) {
		return false;
	}
	D3D11_BUFFER_DESC dbd = {};
	dbd.ByteWidth = GUN_DYN_MAX * sizeof(GunDynV);
	dbd.Usage = D3D11_USAGE_DYNAMIC;
	dbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
	dbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	if (FAILED(g->dev->CreateBuffer(&dbd, NULL, &g->vb_dyn))) {
		return false;
	}

	D3D11_RASTERIZER_DESC rd = {};
	rd.FillMode = D3D11_FILL_SOLID;
	rd.CullMode = D3D11_CULL_NONE;
	rd.DepthClipEnable = TRUE;
	rd.FrontCounterClockwise = FALSE;
	if (FAILED(g->dev->CreateRasterizerState(&rd, &g->rs))) {
		return false;
	}
	D3D11_DEPTH_STENCIL_DESC ds = {};
	ds.DepthEnable = TRUE;
	ds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
	ds.DepthFunc = D3D11_COMPARISON_LESS;
	if (FAILED(g->dev->CreateDepthStencilState(&ds, &g->ds_opaque))) {
		return false;
	}
	ds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
	ds.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
	if (FAILED(g->dev->CreateDepthStencilState(&ds, &g->ds_add))) {
		return false;
	}
	D3D11_BLEND_DESC bd = {};
	bd.RenderTarget[0].BlendEnable = TRUE;
	bd.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
	bd.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
	bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
	bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
	bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
	bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
	bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
	if (FAILED(g->dev->CreateBlendState(&bd, &g->bs_add))) {
		return false;
	}
	return true;
}

OvGun *
ov_gun_create(OvXr *x, int64_t fmt)
{
	if (x == NULL || x->dev == NULL || x->session == XR_NULL_HANDLE) {
		return NULL;
	}
	OvGun *g = new OvGun();
	g->dev = x->dev;
	g->ctx = x->ctx;
	g->session = x->session;
	g->space = x->stage_space;

	if (!gun_create_pipeline(g) || !gun_create_targets(g)) {
		ov_gun_destroy(g);
		return NULL;
	}
	for (int e = 0; e < 2; e++) {
		if (!ov_xr_create_swapchain(x, GUN_TEX, GUN_TEX, fmt, &g->sc[e], &g->images[e])) {
			ov_log("gun: swapchain %d failed", e);
			ov_gun_destroy(g);
			return NULL;
		}
	}
	g->ready = true;
	ov_log("gun: ready (tex %d, samples %u, beam %.1f m / %.1f mm)", GUN_TEX, (unsigned)g->samples, (double)OV_GUN_RAY_LEN,
	       (double)(GUN_BEAM_W * 1000.0f));
	return g;
}

void
ov_gun_destroy(OvGun *g)
{
	if (g == NULL) {
		return;
	}
	for (int e = 0; e < 2; e++) {
		if (g->sc[e] != XR_NULL_HANDLE) {
			xrDestroySwapchain(g->sc[e]);
			g->sc[e] = XR_NULL_HANDLE;
		}
		if (g->rt_own[e] != NULL) {
			g->rt_own[e]->Release();
			g->rt_own[e] = NULL;
		}
		g->images[e].clear();
	}
#define REL(x)                                                                                                         \
	do {                                                                                                           \
		if ((x) != NULL) {                                                                                     \
			(x)->Release();                                                                                \
			(x) = NULL;                                                                                    \
		}                                                                                                      \
	} while (0)
	REL(g->rt_msaa);
	REL(g->rtv);
	REL(g->ds_tex);
	REL(g->dsv);
	REL(g->vs);
	REL(g->ps_lit);
	REL(g->ps_flat);
	REL(g->il);
	REL(g->cb);
	REL(g->vb_static);
	REL(g->vb_slide);
	REL(g->vb_hand);
	REL(g->vb_dyn);
	REL(g->rs);
	REL(g->ds_opaque);
	REL(g->ds_add);
	REL(g->bs_add);
#undef REL
	delete g;
}

/* --------------------------------------------------- haptics + gunshot */

static void
gun_haptic(OvGun *g, int hand, float amp, float dur)
{
	if (g->hap == NULL) {
		g->hap = (struct hwrx_shm_block *)hwrx_shm_open_existing(HWRX_SHM_NAME, HWRX_SHM_SIZE);
	}
	if (g->hap == NULL) {
		return;
	}
	if (!(amp >= 0.0f)) {
		amp = 0.0f;
	}
	if (amp < 0.2f) {
		amp = 0.2f; /* vendor minimum, same as huawei_ctrl.c */
	}
	if (amp > 1.0f) {
		amp = 1.0f;
	}
	if (!(dur > 0.0f)) {
		dur = 0.03f;
	}
	if (dur > 0.12f) {
		dur = 0.12f;
	}
	struct hwrx_haptic *hh = &g->hap->haptic[hand ? 1 : 0];
	hh->amplitude = amp;
	hh->duration_s = dur;
	_ReadWriteBarrier();
	InterlockedIncrement((volatile LONG *)&hh->seq);
}

static float
gun_cfg(const char *key, float def)
{
	float v = def;
	if (!hwrx_settings_get(key, &v)) {
		return def;
	}
	return v;
}

/* Synthesise a .50 AE style gunshot: bright crack, low body, sub thump and a
 * short room tail, scaled by vol (0..1). 44.1 kHz mono 16-bit. */
static bool
gun_write_wav(const wchar_t *path, float vol)
{
	const int SR = 44100;
	const int N = (int)(0.55f * SR);
	short *pcm = (short *)malloc((size_t)N * sizeof(short));
	if (pcm == NULL) {
		return false;
	}
	unsigned rng = 0x9e3779b9u;
	float lp1 = 0, lp2 = 0;
	for (int i = 0; i < N; i++) {
		float t = (float)i / (float)SR;
		rng ^= rng << 13;
		rng ^= rng >> 17;
		rng ^= rng << 5;
		float w = ((float)(rng & 0xFFFFFFu) / 8388607.5f) - 1.0f;
		lp1 += 0.25f * (w - lp1);
		lp2 += 0.05f * (w - lp2);
		float crack = w * expf(-t / 0.008f);
		float body = lp1 * expf(-t / 0.045f) * 2.2f;
		float tail = lp2 * (1.0f - expf(-t / 0.03f)) * expf(-t / 0.16f) * 3.0f;
		float thump = sinf(6.2831853f * 82.0f * t) * expf(-t / 0.05f) * 0.85f;
		float s = crack * 1.1f + body + tail + thump;
		s = tanhf(s * 1.3f);
		float fade = 1.0f;
		if (t > 0.50f) {
			fade = (0.55f - t) / 0.05f;
			if (fade < 0) {
				fade = 0;
			}
		}
		s *= vol * fade;
		if (s > 1.0f) s = 1.0f;
		if (s < -1.0f) s = -1.0f;
		pcm[i] = (short)(s * 32767.0f);
	}
	FILE *f = NULL;
	_wfopen_s(&f, path, L"wb");
	if (f == NULL) {
		free(pcm);
		return false;
	}
	unsigned data_bytes = (unsigned)N * 2u;
	unsigned char hdr[44] = {
	    'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ',
	    16,  0,   0,   0,   1, 0, 1, 0, 0,   0,   0,   0,   0,   0,   0,   0,
	    2,   0,   16,  0,   'd', 'a', 't', 'a', 0, 0, 0, 0,
	};
	unsigned riff = 36 + data_bytes;
	memcpy(hdr + 4, &riff, 4);
	memcpy(hdr + 40, &data_bytes, 4);
	unsigned sr = SR, br = SR * 2u;
	memcpy(hdr + 24, &sr, 4);
	memcpy(hdr + 28, &br, 4);
	fwrite(hdr, 1, 44, f);
	fwrite(pcm, 2, (size_t)N, f);
	fclose(f);
	free(pcm);
	return true;
}

static void
gun_play_sound(OvGun *g, float vol)
{
	if (vol <= 0.005f) {
		return;
	}
	if (!g->wav_ready) {
		wchar_t tmp[MAX_PATH];
		DWORD n = GetTempPathW(MAX_PATH, tmp);
		if (n == 0 || n + 32 >= MAX_PATH) {
			return;
		}
		swprintf(g->wav_path, MAX_PATH, L"%ls%ls", tmp, L"hwrx_eagle_shot.wav");
		g->wav_vol = -1;
		g->wav_ready = true;
	}
	int iv = (int)(vol * 100.0f + 0.5f);
	if (iv < 5) iv = 5;
	if (iv > 100) iv = 100;
	if (iv != g->wav_vol) {
		if (gun_write_wav(g->wav_path, (float)iv / 100.0f)) {
			g->wav_vol = iv;
		} else {
			return;
		}
	}
	if (ov_gun_test_mode()) {
		return; /* self-test: keep the desktop quiet */
	}
	PlaySoundW(g->wav_path, NULL, SND_FILENAME | SND_ASYNC | SND_NODEFAULT);
}

void
ov_gun_fire(OvGun *g, int hand)
{
	if (g == NULL) {
		return;
	}
	uint64_t now = GetTickCount64();
	/* Press tick: a light, always-present click feel on the trigger hand. */
	gun_haptic(g, hand, 0.32f, 0.025f);
	g->hand = hand ? 1 : 0;
	g->pulse_pending = true;
	g->pulse_at = now + GUN_SHOT_DELAY_MS;
	g->fire_start = now + GUN_SHOT_DELAY_MS; /* recoil starts with the bang */
	g->firing = true;
}

void
ov_gun_tick(OvGun *g, uint64_t now)
{
	if (g == NULL) {
		return;
	}
	if (g->pulse_pending && (int64_t)(now - g->pulse_at) >= 0) {
		g->pulse_pending = false;
		/* Read the settings now, so a click that just changed them is heard. */
		float vib = gun_cfg("gun_vib", 70.0f);
		if (vib > 0.5f) {
			if (vib > 100.0f) vib = 100.0f;
			gun_haptic(g, g->hand, 0.18f + 0.82f * (vib / 100.0f), 0.11f);
		}
		float snd = gun_cfg("gun_sound", 0.0f);
		if (snd > 0.5f) {
			if (snd > 100.0f) snd = 100.0f;
			gun_play_sound(g, snd / 100.0f);
		}
	}
	if (g->firing && (int64_t)(now - g->fire_start) > GUN_ANIM_MS) {
		g->firing = false;
	}
}

/* ---------------------------------------------------------------- render */

struct DynBuf
{
	GunDynV v[GUN_DYN_MAX];
	int n = 0;
	void
	tri(V3 a, V3 b, V3 c, float r, float g, float b_, float al)
	{
		if (n + 3 > GUN_DYN_MAX) {
			return;
		}
		V3 pts[3] = {a, b, c};
		for (int i = 0; i < 3; i++) {
			GunDynV &d = v[n++];
			d.p[0] = pts[i].x;
			d.p[1] = pts[i].y;
			d.p[2] = pts[i].z;
			d.n[0] = 0;
			d.n[1] = 0;
			d.n[2] = 1;
			d.c[0] = r;
			d.c[1] = g;
			d.c[2] = b_;
			d.c[3] = al;
		}
	}
};

/* Soft billboard disc: centre alpha ac, rim alpha 0. */
static void
dyn_disc(DynBuf &db, V3 c, V3 ax, V3 ay, float rad, V3 col, float ac)
{
	const int SEG = 14;
	for (int i = 0; i < SEG; i++) {
		float a0 = 6.2831853f * (float)i / SEG;
		float a1 = 6.2831853f * (float)(i + 1) / SEG;
		V3 p0 = vadd(c, vadd(vmul(ax, cosf(a0) * rad), vmul(ay, sinf(a0) * rad)));
		V3 p1 = vadd(c, vadd(vmul(ax, cosf(a1) * rad), vmul(ay, sinf(a1) * rad)));
		db.tri(c, p0, p1, col.x, col.y, col.z, 0.0f);
		/* overwrite: vertices were added as centre(0), p0(0), p1(0); fix centre alpha */
		db.v[db.n - 3].c[3] = ac;
	}
}

static void
set_cb(OvGun *g, const M4 &model, const M4 &vp, V3 cam)
{
	D3D11_MAPPED_SUBRESOURCE map;
	if (SUCCEEDED(g->ctx->Map((ID3D11Resource *)g->cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &map))) {
		GunCB *cb = (GunCB *)map.pData;
		memset(cb, 0, sizeof(*cb));
		memcpy(cb->model, model.m, sizeof(cb->model));
		memcpy(cb->vp, vp.m, sizeof(cb->vp));
		cb->cam[0] = cam.x;
		cb->cam[1] = cam.y;
		cb->cam[2] = cam.z;
		cb->cam[3] = 1.0f;
		float ll = sqrtf(GUN_LIGHT_X * GUN_LIGHT_X + GUN_LIGHT_Y * GUN_LIGHT_Y + GUN_LIGHT_Z * GUN_LIGHT_Z);
		cb->light[0] = GUN_LIGHT_X / ll;
		cb->light[1] = GUN_LIGHT_Y / ll;
		cb->light[2] = GUN_LIGHT_Z / ll;
		cb->light[3] = 0.0f;
		g->ctx->Unmap((ID3D11Resource *)g->cb, 0);
		g->ctx->PSSetConstantBuffers(0, 1, &g->cb);
		g->ctx->VSSetConstantBuffers(0, 1, &g->cb);
	}
}

static bool
gun_render_eye(OvGun *g, int e, const XrView &v, const hwrx_shm_pose *hand_l, const hwrx_shm_pose *hand_r, float beam_l, float beam_r)
{
	XrSwapchainImageAcquireInfo ai = {XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
	uint32_t idx = 0;
	if (xrAcquireSwapchainImage(g->sc[e], &ai, &idx) != XR_SUCCESS) {
		return false;
	}
	XrSwapchainImageWaitInfo wi = {XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
	wi.timeout = XR_INFINITE_DURATION;
	if (xrWaitSwapchainImage(g->sc[e], &wi) != XR_SUCCESS) {
		XrSwapchainImageReleaseInfo ri = {XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
		xrReleaseSwapchainImage(g->sc[e], &ri);
		return false;
	}
	if (idx >= g->images[e].size()) {
		XrSwapchainImageReleaseInfo ri = {XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
		xrReleaseSwapchainImage(g->sc[e], &ri);
		return false;
	}

	V3 eye = v3(v.pose.position.x, v.pose.position.y, v.pose.position.z);
	float ex = v.pose.orientation.x, ey = v.pose.orientation.y, ez = v.pose.orientation.z, ew = v.pose.orientation.w;
	V3 right = qrot(ex, ey, ez, ew, v3(1, 0, 0));
	V3 up = qrot(ex, ey, ez, ew, v3(0, 1, 0));
	V3 fwd = qrot(ex, ey, ez, ew, v3(0, 0, -1));

	float tanL = tanf(v.fov.angleLeft), tanR = tanf(v.fov.angleRight);
	float tanT = tanf(v.fov.angleUp), tanB = tanf(v.fov.angleDown);
	if (!(tanR > tanL) || !(tanT > tanB)) {
		XrSwapchainImageReleaseInfo ri = {XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
		xrReleaseSwapchainImage(g->sc[e], &ri);
		return false;
	}

	/* View (world -> eye, row-vector). */
	M4 V = m_identity();
	V.m[0][0] = right.x;
	V.m[0][1] = up.x;
	V.m[0][2] = -fwd.x;
	V.m[1][0] = right.y;
	V.m[1][1] = up.y;
	V.m[1][2] = -fwd.y;
	V.m[2][0] = right.z;
	V.m[2][1] = up.z;
	V.m[2][2] = -fwd.z;
	V.m[3][0] = -vdot(right, eye);
	V.m[3][1] = -vdot(up, eye);
	V.m[3][2] = vdot(fwd, eye);

	/* Off-centre perspective matching the runtime's tangents (z_ndc in 0..1). */
	M4 P;
	memset(&P, 0, sizeof(P));
	float ax = 2.0f / (tanR - tanL);
	float bx = (tanR + tanL) / (tanR - tanL);
	float ay = 2.0f / (tanT - tanB);
	float by = (tanT + tanB) / (tanT - tanB);
	float cz = -GUN_FAR / (GUN_FAR - GUN_NEAR);
	float dz = cz * GUN_NEAR;
	P.m[0][0] = ax;
	P.m[0][2] = bx;
	P.m[1][1] = ay;
	P.m[1][2] = by;
	P.m[2][2] = cz;
	P.m[2][3] = -1.0f;
	P.m[3][2] = dz;
	M4 VP = m_mul(V, P);

	ID3D11DeviceContext *c = g->ctx;
	const float clear[4] = {0, 0, 0, 0};
	c->ClearRenderTargetView(g->rtv, clear);
	c->ClearDepthStencilView(g->dsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
	ID3D11RenderTargetView *rtv = g->rtv;
	c->OMSetRenderTargets(1, &rtv, g->dsv);
	D3D11_VIEWPORT vp = {};
	vp.Width = (float)GUN_TEX;
	vp.Height = (float)GUN_TEX;
	vp.MaxDepth = 1.0f;
	c->RSSetViewports(1, &vp);
	c->RSSetState(g->rs);
	c->OMSetBlendState(NULL, NULL, 0xFFFFFFFF);
	c->IASetInputLayout(g->il);
	c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	c->VSSetShader(g->vs, NULL, 0);
	c->PSSetShader(g->ps_lit, NULL, 0);

	uint64_t now = GetTickCount64();

	/* --- right hand: Desert Eagle gun; left hand: human hand + wristwatch --- */
	UINT stride = sizeof(GunDynV);
	UINT off = 0;
	const hwrx_shm_pose *hands[2] = {hand_l, hand_r};
	float beams[2] = {beam_l, beam_r};
	for (int h = 0; h < 2; h++) {
		const hwrx_shm_pose *hp = hands[h];
		if (hp == NULL) {
			continue;
		}
		/* current shader/blend state may be the additive pass of the previous hand */
		c->PSSetShader(g->ps_lit, NULL, 0);
		c->OMSetBlendState(NULL, NULL, 0xFFFFFFFF);
		c->OMSetDepthStencilState(g->ds_opaque, 0);
		c->IASetVertexBuffers(0, 1, &g->vb_static, &stride, &off);

		float beam_len = beams[h];
		bool this_fire = (g->hand == h) && (g->firing || g->pulse_pending);
		float u = -1.0f;
		if (this_fire) {
			u = ((int64_t)now - (int64_t)g->fire_start) / 1000.0f;
		}
		if (this_fire && g->pulse_pending) {
			u = -1.0f; /* still waiting for the bang */
		}
		float pitch = 0, back = 0, slide = 0;
		bool flash = false;
		float flash_i = 0;
		if (h == 1 && u >= 0 && u < (float)GUN_ANIM_MS / 1000.0f) {
			float atk = u / 0.022f;
			if (atk > 1.0f) atk = 1.0f;
			float dec = expf(-(u > 0.022f ? u - 0.022f : 0.0f) / 0.055f);
			pitch = 0.115f * atk * dec;
			back = 0.022f * atk * dec;
			if (u < 0.012f) {
				slide = 0;
			} else if (u < 0.045f) {
				slide = (u - 0.012f) / 0.033f;
			} else if (u < 0.060f) {
				slide = 1.0f;
			} else if (u < 0.150f) {
				slide = 1.0f - (u - 0.060f) / 0.090f;
			} else {
				slide = 0;
			}
			slide *= 0.034f;
			if (u * 1000.0f < (float)GUN_FLASH_MS) {
				flash = true;
				flash_i = 1.0f - (u * 1000.0f) / (float)GUN_FLASH_MS;
			}
		}

		/* --- model --- */
		const float mscale = OV_MENU_MODEL_SCALE;
		M4 scale_m = m_scale(mscale);
		{
		M4 hand = m_pose(v3(hp->px, hp->py, hp->pz), hp->qx, hp->qy, hp->qz, hp->qw);
		M4 hand_scaled = m_mul(scale_m, hand);
		M4 recoil = m_mul(m_rotx(pitch), m_translate(0, 0, back * mscale));
		M4 M_static = m_mul(recoil, hand_scaled);
		M4 M_slide = m_mul(m_translate(0, 0, slide * mscale), M_static);

		if (h == 1) {
			c->IASetVertexBuffers(0, 1, &g->vb_static, &stride, &off);
			set_cb(g, M_static, VP, eye);
			c->Draw((UINT)OV_EAGLE_STATIC_N, 0);
			c->IASetVertexBuffers(0, 1, &g->vb_slide, &stride, &off);
			set_cb(g, M_slide, VP, eye);
			c->Draw((UINT)OV_EAGLE_SLIDE_N, 0);
		} else {
			c->IASetVertexBuffers(0, 1, &g->vb_hand, &stride, &off);
			set_cb(g, M_static, VP, eye);
			c->Draw((UINT)OV_HAND_STATIC_N, 0);
		}

		/* --- additive layer: beam, end dot, wristwatch dial (left), muzzle flash (right gun) --- */
		DynBuf db;
		V3 muzzle_l = (h == 1) ? v3(OV_EAGLE_MUZZLE_X, OV_EAGLE_MUZZLE_Y, OV_EAGLE_MUZZLE_Z)
		                       : v3(OV_HAND_TIP_X, OV_HAND_TIP_Y, OV_HAND_TIP_Z);
		V3 mz = xform(hand_scaled, muzzle_l); /* beam origin: scaled muzzle / finger tip, no recoil */
		V3 dir = qrot(hp->qx, hp->qy, hp->qz, hp->qw, v3(0, 0, -1));
		float len = beam_len;
		if (!(len > 0.05f)) {
			len = OV_GUN_RAY_LEN;
		}
		if (len > OV_GUN_RAY_LEN) {
			len = OV_GUN_RAY_LEN;
		}
		V3 end = vadd(mz, vmul(dir, len));
		V3 to_eye = vnorm(vsub(eye, mz));
		V3 side = vcross(dir, to_eye);
		if (vdot(side, side) < 1e-8f) {
			side = vcross(dir, up);
		}
		side = vnorm(side);
		/* Laser ribbon: 3 columns (edge / core / edge), alpha falls to the edge. */
		float hw = GUN_BEAM_W * 0.5f;
		V3 o0 = vadd(mz, vmul(side, -hw));
		V3 o1 = mz;
		V3 o2 = vadd(mz, vmul(side, hw));
		V3 e0 = vadd(end, vmul(side, -hw));
		V3 e1 = end;
		V3 e2 = vadd(end, vmul(side, hw));
		const float br = 0.30f, bg = 0.78f, bb = 1.00f;
		/* quad with per-vertex alpha (core = 0.9, edges = 0) */
		auto quad = [&](V3 a, float aa, V3 b, float ab, V3 cc, float ac, V3 d, float ad, float r, float g_, float b_) {
			db.tri(a, b, cc, r, g_, b_, aa);
			db.v[db.n - 3].c[3] = aa;
			db.v[db.n - 2].c[3] = ab;
			db.v[db.n - 1].c[3] = ac;
			db.tri(a, cc, d, r, g_, b_, aa);
			db.v[db.n - 3].c[3] = aa;
			db.v[db.n - 2].c[3] = ac;
			db.v[db.n - 1].c[3] = ad;
		};
		quad(o0, 0.0f, o1, 0.9f, e1, 0.9f, e0, 0.0f, br, bg, bb);
		quad(o1, 0.9f, o2, 0.0f, e2, 0.0f, e1, 0.9f, br, bg, bb);

		/* End dot: soft glow + small bright core, billboarded to this eye. */
		dyn_disc(db, end, right, up, GUN_TIP_SIZE * 0.5f, v3(0.35f, 0.82f, 1.0f), 0.85f);
		dyn_disc(db, end, right, up, GUN_TIP_CORE * 0.5f, v3(0.95f, 0.99f, 1.0f), 0.9f);

		if (h == 0) {
			/* Wristwatch dial on the inner (+x) side of the left wrist: dark plate is
			 * part of the static mesh, the ticks and hands below are drawn additively
			 * and show the real local time (12 o'clock = +y, 3 o'clock = +z). */
			const V3 C = v3(OV_WATCH_CX, OV_WATCH_CY, OV_WATCH_CZ);
			V3 U = qrot(hp->qx, hp->qy, hp->qz, hp->qw, v3(0, 1, 0));
			V3 Rv = qrot(hp->qx, hp->qy, hp->qz, hp->qw, v3(0, 0, 1));
			V3 Cw = xform(hand_scaled, C);
			SYSTEMTIME st;
			GetLocalTime(&st);
			float ang_h = (float)((st.wHour % 12) + st.wMinute / 60.0f) * (float)(M_PI / 6.0);
			float ang_m = (float)(st.wMinute + st.wSecond / 60.0f) * (float)(M_PI / 30.0);
			float ang_s = (float)(st.wSecond + st.wMilliseconds / 1000.0f) * (float)(M_PI / 30.0);
			auto dvec = [&](float a) { return vadd(vmul(U, cosf(a)), vmul(Rv, sinf(a))); };
			auto qvec = [&](float a) { return vadd(vmul(Rv, cosf(a)), vmul(U, -sinf(a))); };
			float R = OV_WATCH_R * mscale;
			for (int i = 0; i < 12; i++) {
				float a = (float)i * (float)(M_PI / 6.0);
				V3 d = dvec(a), q = qvec(a);
				float r0 = (i % 3 == 0) ? R * 0.72f : R * 0.80f;
				float r1 = R * 0.94f;
				float w = (i % 3 == 0) ? R * 0.10f : R * 0.055f;
				V3 p0 = vadd(Cw, vadd(vmul(d, r0), vmul(q, w)));
				V3 p1 = vadd(Cw, vadd(vmul(d, r0), vmul(q, -w)));
				V3 p2 = vadd(Cw, vadd(vmul(d, r1), vmul(q, -w)));
				V3 p3 = vadd(Cw, vadd(vmul(d, r1), vmul(q, w)));
				db.tri(p0, p1, p2, 0.95f, 0.80f, 0.35f, 0.95f);
				db.tri(p0, p2, p3, 0.95f, 0.80f, 0.35f, 0.95f);
			}
			auto hand_tri = [&](float a, float len, float w, float cr, float cg, float cb) {
				V3 d = dvec(a), q = qvec(a);
				V3 tip = vadd(Cw, vmul(d, len));
				V3 bl = vadd(Cw, vmul(q, w));
				V3 br = vadd(Cw, vmul(q, -w));
				db.tri(bl, br, tip, cr, cg, cb, 1.0f);
			};
			hand_tri(ang_h, R * 0.52f, R * 0.085f, 1.0f, 0.88f, 0.45f);
			hand_tri(ang_m, R * 0.78f, R * 0.060f, 1.0f, 0.90f, 0.55f);
			hand_tri(ang_s, R * 0.86f, R * 0.022f, 1.0f, 0.22f, 0.18f);
		}

		if (flash) {
			M4 rec_hand = m_mul(recoil, hand_scaled);
			V3 fmz = xform(rec_hand, muzzle_l);
			V3 fdir = qrot(hp->qx, hp->qy, hp->qz, hp->qw, v3(0, 0, -1));
			/* rotate the barrel direction up by the recoil pitch */
			fdir = vadd(vmul(fdir, cosf(pitch)), vmul(qrot(hp->qx, hp->qy, hp->qz, hp->qw, v3(0, 1, 0)), sinf(pitch)));
			V3 fc = vadd(fmz, vmul(fdir, 0.045f * mscale));
			V3 r2 = qrot(ex, ey, ez, ew, v3(1, 0, 0));
			V3 u2 = qrot(ex, ey, ez, ew, v3(0, 1, 0));
			dyn_disc(db, fc, r2, u2, 0.060f * mscale * (0.6f + 0.4f * flash_i), v3(1.0f, 0.62f, 0.22f), flash_i);
			dyn_disc(db, fc, r2, u2, 0.030f * mscale * (0.6f + 0.4f * flash_i), v3(1.0f, 0.92f, 0.65f), flash_i);
			/* four spikes */
			for (int k = 0; k < 4; k++) {
				float ang = 0.785398f * (float)k + 0.39f;
				V3 ax2 = vadd(vmul(r2, cosf(ang) * 0.11f * mscale), vmul(u2, sinf(ang) * 0.11f * mscale));
				V3 ax3 = vadd(vmul(r2, -sinf(ang) * 0.012f * mscale), vmul(u2, cosf(ang) * 0.012f * mscale));
				V3 p1 = vadd(fc, ax2);
				V3 p2 = vadd(fc, ax3);
				V3 p3 = vsub(fc, ax3);
				db.tri(fc, p1, p2, 1.0f, 0.72f, 0.35f, flash_i * 0.8f);
				db.tri(fc, p3, p1, 1.0f, 0.72f, 0.35f, flash_i * 0.8f);
			}
		}

		if (db.n > 0) {
			D3D11_MAPPED_SUBRESOURCE map;
			if (SUCCEEDED(c->Map((ID3D11Resource *)g->vb_dyn, 0, D3D11_MAP_WRITE_DISCARD, 0, &map))) {
				memcpy(map.pData, db.v, (size_t)db.n * sizeof(GunDynV));
				c->Unmap((ID3D11Resource *)g->vb_dyn, 0);
				UINT st2 = sizeof(GunDynV);
				UINT of2 = 0;
				c->IASetVertexBuffers(0, 1, &g->vb_dyn, &st2, &of2);
				c->OMSetDepthStencilState(g->ds_add, 0);
				c->OMSetBlendState(g->bs_add, NULL, 0xFFFFFFFF);
				c->PSSetShader(g->ps_flat, NULL, 0);
				set_cb(g, m_identity(), VP, eye);
				c->Draw((UINT)db.n, 0);
			}
		}
		}
	}

	/* finish: resolve MSAA -> own texture -> swapchain image */
	if (g->samples > 1) {
		c->ResolveSubresource(g->rt_own[e], 0, g->rt_msaa, 0, DXGI_FORMAT_B8G8R8A8_UNORM);
	} else {
		c->CopyResource(g->rt_own[e], g->rt_msaa);
	}
	if (e == 1 && ov_gun_test_mode()) {
		gun_dump_bmp(g->dev, c, g->rt_own[e], e);
	}
	c->CopyResource(g->images[e][idx].texture, g->rt_own[e]);
	c->Flush();
	ID3D11RenderTargetView *nullrtv = NULL;
	c->OMSetRenderTargets(1, &nullrtv, NULL);
	c->OMSetBlendState(NULL, NULL, 0xFFFFFFFF);
	XrSwapchainImageReleaseInfo ri = {XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
	xrReleaseSwapchainImage(g->sc[e], &ri);
	return true;
}

bool
ov_gun_frame(OvGun *g,
             OvXr *x,
             XrTime display_time,
             const hwrx_shm_pose *hand_l,
             const hwrx_shm_pose *hand_r,
             float beam_l,
             float beam_r,
             const hwrx_shm_pose *head,
             float ipd_m,
             std::vector<const XrCompositionLayerBaseHeader *> &layers)
{
	const hwrx_shm_pose *hand_pose = hand_r != NULL ? hand_r : hand_l;
	if (g == NULL || !g->ready || x == NULL) {
		return false;
	}
	if (hand_pose == NULL && !ov_gun_test_mode()) {
		return false;
	}
	if (g->space == XR_NULL_HANDLE) {
		g->space = x->stage_space;
		g->session = x->session;
	}

	XrViewLocateInfo vli;
	memset(&vli, 0, sizeof(vli));
	vli.type = XR_TYPE_VIEW_LOCATE_INFO;
	vli.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
	vli.displayTime = display_time;
	vli.space = g->space;
	XrViewState vs;
	memset(&vs, 0, sizeof(vs));
	vs.type = XR_TYPE_VIEW_STATE;
	XrView views[2];
	memset(views, 0, sizeof(views));
	views[0].type = XR_TYPE_VIEW;
	views[1].type = XR_TYPE_VIEW;
	uint32_t vc = 0;
	XrResult r = xrLocateViews(g->session, &vli, &vs, 2, &vc, views);
	if (r != XR_SUCCESS || vc < 2) {
		static int budget = 6;
		if (budget > 0) {
			budget--;
			ov_log("gun: xrLocateViews failed %d (%s) vc=%u", (int)r, ov_xr_result_str(r), (unsigned)vc);
		}
		return false;
	}

	{
		static uint64_t gun_dbg_last_ms = 0;
		uint64_t gun_dbg_now = GetTickCount64();
		if (gun_dbg_now - gun_dbg_last_ms > 2000) {
			gun_dbg_last_ms = gun_dbg_now;
			ov_log("gun: locate displayTime=%lld view0 pos=(%.3f %.3f %.3f) q=(%.3f %.3f %.3f %.3f) view1 pos=(%.3f %.3f %.3f) q=(%.3f %.3f %.3f %.3f)",
			       (long long)display_time, views[0].pose.position.x, views[0].pose.position.y, views[0].pose.position.z,
			       views[0].pose.orientation.x, views[0].pose.orientation.y, views[0].pose.orientation.z,
			       views[0].pose.orientation.w, views[1].pose.position.x, views[1].pose.position.y,
			       views[1].pose.position.z, views[1].pose.orientation.x, views[1].pose.orientation.y,
			       views[1].pose.orientation.z, views[1].pose.orientation.w);
		}
	}

	/* HWRX: xrLocateViews() returns the head pose with the head device pose
	 * applied twice (locate_device(head, stage) already carries it), which
	 * pushes the views ~1.6 m above the real head. Rebuild the eye poses from
	 * the head pose in the very same local frame that the menu quad uses
	 * (and that handle_space() maps onto the world unchanged); only the FOV
	 * is taken from the runtime. */
	if (head != NULL) {
		float half = 0.5f * (ipd_m > 0.01f ? ipd_m : 0.064f);
		V3 hr = qrot(head->qx, head->qy, head->qz, head->qw, v3(1, 0, 0));
		for (int e = 0; e < 2; e++) {
			float off = (e == 0) ? -half : half;
			views[e].pose.position = {head->px + hr.x * off, head->py + hr.y * off, head->pz + hr.z * off};
			views[e].pose.orientation = {head->qx, head->qy, head->qz, head->qw};
		}
	}

	hwrx_shm_pose test_hand;
	if (hand_pose == NULL) {
		/* self-test without controllers: hold the gun in front of the right eye */
		const XrPosef &vp1 = views[1].pose;
		V3 r1 = qrot(vp1.orientation.x, vp1.orientation.y, vp1.orientation.z, vp1.orientation.w, v3(1, 0, 0));
		V3 u1 = qrot(vp1.orientation.x, vp1.orientation.y, vp1.orientation.z, vp1.orientation.w, v3(0, 1, 0));
		V3 f1 = qrot(vp1.orientation.x, vp1.orientation.y, vp1.orientation.z, vp1.orientation.w, v3(0, 0, -1));
		V3 p1 = vadd(v3(vp1.position.x, vp1.position.y, vp1.position.z),
		             vadd(vmul(f1, 0.35f), vadd(vmul(r1, 0.16f), vmul(u1, -0.20f))));
		memset(&test_hand, 0, sizeof(test_hand));
		test_hand.px = p1.x;
		test_hand.py = p1.y;
		test_hand.pz = p1.z;
		test_hand.qx = vp1.orientation.x;
		test_hand.qy = vp1.orientation.y;
		test_hand.qz = vp1.orientation.z;
		test_hand.qw = vp1.orientation.w;
		hand_pose = &test_hand;
		hand_r = hand_pose;
	}

	if (ov_gun_test_mode()) {
		static int dbg = 0;
		if (dbg < 3) {
			dbg++;
			ov_log("gun: [test] view1 pos=(%.3f %.3f %.3f) q=(%.3f %.3f %.3f %.3f) fov L%.3f R%.3f U%.3f D%.3f | hand pos=(%.3f %.3f %.3f) q=(%.3f %.3f %.3f %.3f)",
			       views[1].pose.position.x, views[1].pose.position.y, views[1].pose.position.z, views[1].pose.orientation.x,
			       views[1].pose.orientation.y, views[1].pose.orientation.z, views[1].pose.orientation.w, views[1].fov.angleLeft,
			       views[1].fov.angleRight, views[1].fov.angleUp, views[1].fov.angleDown, hand_pose->px, hand_pose->py,
			       hand_pose->pz, hand_pose->qx, hand_pose->qy, hand_pose->qz, hand_pose->qw);
		}
	}

	for (int e = 0; e < 2; e++) {
		if (!gun_render_eye(g, e, views[e], hand_l, hand_r, beam_l, beam_r)) {
			return false;
		}
	}

	/* Two head-locked quad layers covering each eye's full field of view,
	 * positioned with the very view pose / FOV used for the render above. */
	for (int e = 0; e < 2; e++) {
		const XrView &v = views[e];
		V3 eye = v3(v.pose.position.x, v.pose.position.y, v.pose.position.z);
		float ex = v.pose.orientation.x, ey = v.pose.orientation.y, ez = v.pose.orientation.z, ew = v.pose.orientation.w;
		V3 right = qrot(ex, ey, ez, ew, v3(1, 0, 0));
		V3 up = qrot(ex, ey, ez, ew, v3(0, 1, 0));
		V3 fwd = qrot(ex, ey, ez, ew, v3(0, 0, -1));
		float tanL = tanf(v.fov.angleLeft), tanR = tanf(v.fov.angleRight);
		float tanT = tanf(v.fov.angleUp), tanB = tanf(v.fov.angleDown);
		float d = GUN_QUAD_DIST;
		V3 c = vadd(eye, vmul(fwd, d));
		c = vadd(c, vmul(right, d * (tanR + tanL) * 0.5f));
		c = vadd(c, vmul(up, d * (tanT + tanB) * 0.5f));

		XrCompositionLayerQuad &q = g->layer[e];
		memset(&q, 0, sizeof(q));
		q.type = XR_TYPE_COMPOSITION_LAYER_QUAD;
		q.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
		q.space = g->space;
		q.eyeVisibility = (e == 0) ? XR_EYE_VISIBILITY_LEFT : XR_EYE_VISIBILITY_RIGHT;
		q.subImage.swapchain = g->sc[e];
		q.subImage.imageRect.offset.x = 0;
		q.subImage.imageRect.offset.y = 0;
		q.subImage.imageRect.extent.width = GUN_TEX;
		q.subImage.imageRect.extent.height = GUN_TEX;
		q.subImage.imageArrayIndex = 0;
		q.pose.orientation = {ex, ey, ez, ew};
		q.pose.position = {c.x, c.y, c.z};
		q.size = {d * (tanR - tanL), d * (tanT - tanB)};
		layers.push_back((const XrCompositionLayerBaseHeader *)&q);
	}
	return true;
}