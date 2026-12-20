/* Direct3D 11 presentation (pvr.h pvr_d3d11_*) of the software renderer's
 * picture (its widescreen / scaled slot picture, else the native scan-out;
 * pvr_display.c window_present): the
 * presenter when the Vulkan swapchain is not used (the software renderer:
 * no usable Vulkan 1.3 device, Vulkan crashed at an earlier start, the
 * player's choice, ILLBLEED_PRESENT=d3d11).  GDI stays the last resort.
 *
 * d3d11.dll is opened at run time; the device is a hardware one, else WARP
 * (Microsoft's software rasteriser, part of Windows), feature level 10_0 or
 * higher.  A flip-model swapchain (FLIP_DISCARD, else FLIP_SEQUENTIAL, else
 * the old blt model) of the client area's size; tearing allowed when the
 * system supports it and VSync is off.  Alt+Enter is the game's own
 * (DXGI_MWA_NO_ALT_ENTER); the swapchain is never in DXGI's full-screen
 * state: exclusive mode is display_modes.c's mode change with a popup
 * window, as for Vulkan.
 *
 * Everything runs on the emulation thread, which owns the window: Present is
 * called with DXGI_PRESENT_DO_NOT_WAIT, so a full queue (VSync) drops that
 * vblank instead of waiting (presentation never paces the guest), and the
 * device keeps at most one frame queued (SetMaximumFrameLatency(1)).
 *
 * The picture is letterboxed at its aspect as the Vulkan presenter does:
 * enlarged with linear filtering, reduced with the area filter
 * (ILLBLEED_PRESENT_FILTER=linear: linear both ways); the display gamma is
 * applied to the uploaded copy (hostopt_gamma_lut), as on the GDI path.  The
 * overlay (Settings, toasts, start screen) is rasterised in software into a
 * premultiplied layer of the client area's size (overlay_layer, overlay.cpp,
 * only the changed rectangle uploaded) and blended over the picture.
 * Shaders: runtime/shaders/present_d3d11.hlsl, embedded as DXBC
 * (tools/gen_dxbc.py).
 */
#include "pvr.h"
#include "hostopt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include "d3d11_abi.h"
#include "pvr_d3d11_shaders.h"

typedef struct {
    int ok;                       /* device and swapchain made */
    int warp;
    void *dev, *ctx, *factory, *sc, *rtv;
    void *vs, *ps, *cb, *smp_lin, *smp_pt, *blend, *rast;
    void *pic, *pic_srv;          /* the picture (B8G8R8A8) */
    int pic_w, pic_h;
    void *ovl, *ovl_srv;          /* the overlay layer, client-sized */
    int ovl_w, ovl_h, ovl_fresh;
    int bw, bh;                   /* swapchain buffer size */
    UINT sc_flags;
    int tearing, flip;
    UINT fl;
    char name[160];
    uint32_t *gbuf;               /* the gamma copy */
    size_t gcap;
    float aspect;
    long presented, dropped;
} d3p;

static d3p g_p;
static int g_failed;              /* gave up: the caller presents with GDI */
static int g_lost;                /* device removals survived */
static int g_resized;

static X11_PFN_CREATE_DEVICE g_create;

static int d3p_load_dll(void) {
    static int tried;
    if (!tried) {
        tried = 1;
        HMODULE m = LoadLibraryA("d3d11.dll");
        if (m) g_create = (X11_PFN_CREATE_DEVICE)(void *)GetProcAddress(m, "D3D11CreateDevice");
        if (!g_create) fprintf(stderr, "[d3d11] d3d11.dll or D3D11CreateDevice not found\n");
    }
    return g_create != NULL;
}

static void d3p_p_free(d3p *p) {
    if (p->ctx) X11_FN(p->ctx, X11_CTX_CLEARSTATE, void, (void *))(p->ctx);
    X11_RELEASE(p->ovl_srv);
    X11_RELEASE(p->ovl);
    X11_RELEASE(p->pic_srv);
    X11_RELEASE(p->pic);
    X11_RELEASE(p->rtv);
    X11_RELEASE(p->sc);
    X11_RELEASE(p->rast);
    X11_RELEASE(p->blend);
    X11_RELEASE(p->smp_pt);
    X11_RELEASE(p->smp_lin);
    X11_RELEASE(p->cb);
    X11_RELEASE(p->ps);
    X11_RELEASE(p->vs);
    X11_RELEASE(p->factory);
    X11_RELEASE(p->ctx);
    X11_RELEASE(p->dev);
    free(p->gbuf);
    memset(p, 0, sizeof *p);
}

static const char *d3p_fl_name(UINT fl) {
    switch (fl) {
    case X11_FL_11_1: return "11_1";
    case X11_FL_11_0: return "11_0";
    case X11_FL_10_1: return "10_1";
    case X11_FL_10_0: return "10_0";
    default: return "?";
    }
}

/* device, context, factory, adapter name, the fixed pipeline objects */
static int d3p_make_device(d3p *p, int warp) {
    static const UINT levels[] = {X11_FL_11_1, X11_FL_11_0, X11_FL_10_1, X11_FL_10_0};
    UINT type = warp ? X11_DRIVER_TYPE_WARP : X11_DRIVER_TYPE_HARDWARE;
    HRESULT hr = g_create(NULL, type, NULL, X11_CREATE_DEVICE_BGRA_SUPPORT, levels, 4, X11_SDK_VERSION, &p->dev, &p->fl, &p->ctx);
    if (hr == E_INVALIDARG)   /* a runtime without 11_1 */
        hr = g_create(NULL, type, NULL, X11_CREATE_DEVICE_BGRA_SUPPORT, levels + 1, 3, X11_SDK_VERSION, &p->dev, &p->fl, &p->ctx);
    if (FAILED(hr) || !p->dev || !p->ctx) {
        fprintf(stderr, "[d3d11] %s device: D3D11CreateDevice failed (0x%08lX)\n", warp ? "WARP" : "hardware", (unsigned long)hr);
        return 0;
    }
    p->warp = warp;
    void *dxdev = NULL, *adapter = NULL;
    hr = X11_FN(p->dev, X11_QUERYINTERFACE, HRESULT, (void *, const GUID *, void **))(p->dev, &X11_IID_IDXGIDevice, &dxdev);
    if (SUCCEEDED(hr)) hr = X11_FN(dxdev, X11_DXGIDEV_GETADAPTER, HRESULT, (void *, void **))(dxdev, &adapter);
    if (SUCCEEDED(hr)) {
        X11_ADAPTER_DESC d;
        memset(&d, 0, sizeof d);
        if (SUCCEEDED(X11_FN(adapter, X11_ADAPTER_GETDESC, HRESULT, (void *, X11_ADAPTER_DESC *))(adapter, &d))) {
            char n[128];
            WideCharToMultiByte(CP_UTF8, 0, d.Description, -1, n, sizeof n, NULL, NULL);
            snprintf(p->name, sizeof p->name, "%s", n);
        }
        hr = X11_FN(adapter, X11_DXGI_GETPARENT, HRESULT, (void *, const GUID *, void **))(adapter, &X11_IID_IDXGIFactory2, &p->factory);
    }
    if (dxdev) {   /* at most one frame queued */
        void *d1 = NULL;
        if (SUCCEEDED(X11_FN(dxdev, X11_QUERYINTERFACE, HRESULT, (void *, const GUID *, void **))(dxdev, &X11_IID_IDXGIDevice1, &d1))) {
            X11_FN(d1, X11_DXGIDEV_SETMAXIMUMFRAMELATENCY, HRESULT, (void *, UINT))(d1, 1);
            X11_RELEASE(d1);
        }
    }
    X11_RELEASE(adapter);
    X11_RELEASE(dxdev);
    if (FAILED(hr) || !p->factory) {
        fprintf(stderr, "[d3d11] no DXGI 1.2 factory (0x%08lX): Windows 8 or newer is needed\n", (unsigned long)hr);
        return 0;
    }
    void *f5 = NULL;
    BOOL tear = FALSE;
    if (SUCCEEDED(X11_FN(p->factory, X11_QUERYINTERFACE, HRESULT, (void *, const GUID *, void **))(p->factory, &X11_IID_IDXGIFactory5, &f5))) {
        if (FAILED(X11_FN(f5, X11_FACTORY5_CHECKFEATURESUPPORT, HRESULT, (void *, UINT, void *, UINT))(f5, X11_FEATURE_PRESENT_ALLOW_TEARING, &tear, sizeof tear)))
            tear = FALSE;
        X11_RELEASE(f5);
    }
    p->tearing = tear != 0;
    /* shaders and states */
    hr = X11_FN(p->dev, X11_DEV_CREATEVS, HRESULT, (void *, const void *, SIZE_T, void *, void **))(p->dev, k_d3d11_vs, sizeof k_d3d11_vs, NULL, &p->vs);
    if (SUCCEEDED(hr))
        hr = X11_FN(p->dev, X11_DEV_CREATEPS, HRESULT, (void *, const void *, SIZE_T, void *, void **))(p->dev, k_d3d11_ps, sizeof k_d3d11_ps, NULL, &p->ps);
    if (SUCCEEDED(hr)) {
        X11_BUFFER_DESC b = {32, X11_USAGE_DYNAMIC, X11_BIND_CONSTANT_BUFFER, X11_CPU_ACCESS_WRITE, 0, 0};
        hr = X11_FN(p->dev, X11_DEV_CREATEBUFFER, HRESULT, (void *, const X11_BUFFER_DESC *, const void *, void **))(p->dev, &b, NULL, &p->cb);
    }
    for (int i = 0; i < 2 && SUCCEEDED(hr); i++) {
        X11_SAMPLER_DESC s;
        memset(&s, 0, sizeof s);
        s.Filter = i ? X11_FILTER_POINT : X11_FILTER_LINEAR;
        s.AddressU = s.AddressV = s.AddressW = X11_ADDRESS_CLAMP;
        s.ComparisonFunc = X11_COMPARISON_NEVER;
        s.MaxAnisotropy = 1;
        s.MaxLOD = 3.402823466e+38f;
        hr = X11_FN(p->dev, X11_DEV_CREATESAMPLERSTATE, HRESULT, (void *, const X11_SAMPLER_DESC *, void **))(p->dev, &s, i ? &p->smp_pt : &p->smp_lin);
    }
    if (SUCCEEDED(hr)) {
        X11_BLEND_DESC bd;
        memset(&bd, 0, sizeof bd);
        bd.RenderTarget[0].BlendEnable = TRUE;
        bd.RenderTarget[0].SrcBlend = bd.RenderTarget[0].SrcBlendAlpha = X11_BLEND_ONE;
        bd.RenderTarget[0].DestBlend = bd.RenderTarget[0].DestBlendAlpha = X11_BLEND_INV_SRC_ALPHA;
        bd.RenderTarget[0].BlendOp = bd.RenderTarget[0].BlendOpAlpha = X11_BLEND_OP_ADD;
        bd.RenderTarget[0].RenderTargetWriteMask = X11_COLOR_WRITE_ALL;
        hr = X11_FN(p->dev, X11_DEV_CREATEBLENDSTATE, HRESULT, (void *, const X11_BLEND_DESC *, void **))(p->dev, &bd, &p->blend);
    }
    if (SUCCEEDED(hr)) {
        X11_RASTERIZER_DESC r;
        memset(&r, 0, sizeof r);
        r.FillMode = X11_FILL_SOLID;
        r.CullMode = X11_CULL_NONE;
        r.DepthClipEnable = TRUE;
        hr = X11_FN(p->dev, X11_DEV_CREATERASTERIZERSTATE, HRESULT, (void *, const X11_RASTERIZER_DESC *, void **))(p->dev, &r, &p->rast);
    }
    if (FAILED(hr)) {
        fprintf(stderr, "[d3d11] %s device: pipeline objects failed (0x%08lX)\n", warp ? "WARP" : "hardware", (unsigned long)hr);
        return 0;
    }
    return 1;
}

static int d3p_make_rtv(d3p *p) {
    void *bb = NULL;
    HRESULT hr = X11_FN(p->sc, X11_SC_GETBUFFER, HRESULT, (void *, UINT, const GUID *, void **))(p->sc, 0, &X11_IID_ID3D11Texture2D, &bb);
    if (SUCCEEDED(hr)) hr = X11_FN(p->dev, X11_DEV_CREATERTV, HRESULT, (void *, void *, const void *, void **))(p->dev, bb, NULL, &p->rtv);
    X11_RELEASE(bb);
    return SUCCEEDED(hr);
}

static int d3p_make_swapchain(d3p *p, HWND hwnd, int w, int h) {
    static const UINT effects[3] = {X11_SWAP_EFFECT_FLIP_DISCARD, X11_SWAP_EFFECT_FLIP_SEQUENTIAL, X11_SWAP_EFFECT_DISCARD};
    HRESULT hr = E_FAIL;
    for (int i = 0; i < 3; i++) {
        X11_SWAP_CHAIN_DESC1 d;
        memset(&d, 0, sizeof d);
        d.Width = (UINT)w;
        d.Height = (UINT)h;
        d.Format = X11_FMT_B8G8R8A8_UNORM;
        d.SampleDesc.Count = 1;
        d.BufferUsage = X11_DXGI_USAGE_RENDER_TARGET_OUTPUT;
        d.BufferCount = i < 2 ? 2 : 1;
        d.Scaling = X11_SCALING_STRETCH;
        d.SwapEffect = effects[i];
        d.AlphaMode = X11_ALPHA_MODE_UNSPECIFIED;
        d.Flags = i == 0 && p->tearing ? X11_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
        hr = X11_FN(p->factory, X11_FACTORY2_CREATESWAPCHAINFORHWND, HRESULT,
                    (void *, void *, HWND, const X11_SWAP_CHAIN_DESC1 *, const void *, void *, void **))(p->factory, p->dev, hwnd, &d, NULL, NULL, &p->sc);
        if (SUCCEEDED(hr)) {
            p->sc_flags = d.Flags;
            p->flip = i;
            if (i) p->tearing = 0;
            break;
        }
    }
    if (FAILED(hr)) {
        fprintf(stderr, "[d3d11] swapchain failed (0x%08lX)\n", (unsigned long)hr);
        return 0;
    }
    X11_FN(p->factory, X11_FACTORY_MAKEWINDOWASSOCIATION, HRESULT, (void *, HWND, UINT))(p->factory, hwnd, X11_MWA_NO_ALT_ENTER);
    p->bw = w;
    p->bh = h;
    return d3p_make_rtv(p);
}

static int d3p_client_size(HWND hwnd, int *w, int *h) {
    RECT rc;
    if (!GetClientRect(hwnd, &rc)) return 0;
    *w = rc.right - rc.left;
    *h = rc.bottom - rc.top;
    return *w > 0 && *h > 0;
}

/* a device and a swapchain for hwnd: hardware first, then WARP
 * (ILLBLEED_D3D11_DRIVER=warp: WARP only, =hardware: no WARP) */
static int d3p_p_init(d3p *p, HWND hwnd, int want_warp, int log) {
    int w, h;
    if (!d3p_load_dll() || !d3p_client_size(hwnd, &w, &h)) return 0;
    for (int warp = want_warp > 0 ? 1 : 0; warp < 2; warp++) {
        if (warp && want_warp == 0) break;
        if (d3p_make_device(p, warp) && d3p_make_swapchain(p, hwnd, w, h)) {
            p->ok = 1;
            if (log)
                fprintf(stderr, "[d3d11] device: %s (%s, feature level %s), swapchain %s %dx%d%s\n",
                        p->name[0] ? p->name : "?", warp ? "WARP software rasteriser" : "hardware", d3p_fl_name(p->fl),
                        p->flip == 0 ? "flip discard" : p->flip == 1 ? "flip sequential" : "blt discard", w, h,
                        p->tearing ? ", tearing allowed without VSync" : "");
            return 1;
        }
        d3p_p_free(p);
    }
    return 0;
}

static int d3p_want_warp_env(void) {
    const char *e = getenv("ILLBLEED_D3D11_DRIVER");
    if (e && !strcmp(e, "warp")) return 1;
    if (e && !strcmp(e, "hardware")) return 0;
    return -1;   /* hardware, then WARP */
}

static int d3p_ensure_texture(d3p *p, void **tex, void **srv, int w, int h) {
    X11_RELEASE(*srv);
    X11_RELEASE(*tex);
    X11_TEXTURE2D_DESC t;
    memset(&t, 0, sizeof t);
    t.Width = (UINT)w;
    t.Height = (UINT)h;
    t.MipLevels = t.ArraySize = 1;
    t.Format = X11_FMT_B8G8R8A8_UNORM;
    t.SampleDesc.Count = 1;
    t.Usage = X11_USAGE_DEFAULT;
    t.BindFlags = X11_BIND_SHADER_RESOURCE;
    HRESULT hr = X11_FN(p->dev, X11_DEV_CREATETEXTURE2D, HRESULT, (void *, const X11_TEXTURE2D_DESC *, const void *, void **))(p->dev, &t, NULL, tex);
    if (SUCCEEDED(hr)) hr = X11_FN(p->dev, X11_DEV_CREATESRV, HRESULT, (void *, void *, const void *, void **))(p->dev, *tex, NULL, srv);
    return SUCCEEDED(hr);
}

static void d3p_upload(d3p *p, void *tex, const uint32_t *px, int pitch_px, const int box[4]) {
    X11_BOX b = {(UINT)box[0], (UINT)box[1], 0, (UINT)box[2], (UINT)box[3], 1};
    const uint32_t *start = px + (size_t)box[1] * (size_t)pitch_px + box[0];
    X11_FN(p->ctx, X11_CTX_UPDATESUBRESOURCE, void, (void *, void *, UINT, const X11_BOX *, const void *, UINT, UINT))(
        p->ctx, tex, 0, &b, start, (UINT)pitch_px * 4u, 0);
}

static void d3p_set_cb(d3p *p, float sw, float sh, float vw, float vh, float mode) {
    X11_MAPPED_SUBRESOURCE m;
    if (FAILED(X11_FN(p->ctx, X11_CTX_MAP, HRESULT, (void *, void *, UINT, UINT, UINT, X11_MAPPED_SUBRESOURCE *))(p->ctx, p->cb, 0, X11_MAP_WRITE_DISCARD, 0, &m)))
        return;
    float v[8] = {sw, sh, 0.f, 0.f, vw, vh, mode, 0.f};
    memcpy(m.pData, v, sizeof v);
    X11_FN(p->ctx, X11_CTX_UNMAP, void, (void *, void *, UINT))(p->ctx, p->cb, 0);
}

static void d3p_draw(d3p *p, void *srv, void *smp, float x, float y, float w, float h, float sw, float sh, float mode, int blend) {
    void *ctx = p->ctx;
    X11_VIEWPORT vp = {x, y, w, h, 0.f, 1.f};
    d3p_set_cb(p, sw, sh, w, h, mode);
    X11_FN(ctx, X11_CTX_RSSETVIEWPORTS, void, (void *, UINT, const X11_VIEWPORT *))(ctx, 1, &vp);
    X11_FN(ctx, X11_CTX_PSSETSHADERRESOURCES, void, (void *, UINT, UINT, void *const *))(ctx, 0, 1, &srv);
    X11_FN(ctx, X11_CTX_PSSETSAMPLERS, void, (void *, UINT, UINT, void *const *))(ctx, 0, 1, &smp);
    static const float zero[4] = {0, 0, 0, 0};
    X11_FN(ctx, X11_CTX_OMSETBLENDSTATE, void, (void *, void *, const float *, UINT))(ctx, blend ? p->blend : NULL, zero, 0xFFFFFFFFu);
    X11_FN(ctx, X11_CTX_DRAW, void, (void *, UINT, UINT))(ctx, 3, 0);
}

/* everything into the back buffer (cw x ch); layer: the overlay, NULL for none */
typedef int (*layer_fn)(int w, int h, const uint32_t **px, int dirty[4]);
static int d3p_render(d3p *p, const uint32_t *argb, int w, int h, float aspect, int gamma, layer_fn layer, int cw, int ch) {
    void *ctx = p->ctx;
    if (argb && w > 0 && h > 0) {
        if (!p->pic || p->pic_w != w || p->pic_h != h) {
            if (!d3p_ensure_texture(p, &p->pic, &p->pic_srv, w, h)) return 0;
            p->pic_w = w;
            p->pic_h = h;
        }
        const uint32_t *src = argb;
        if (gamma != GAMMA_DEFAULT) {   /* the display gamma on a copy (as the GDI path) */
            static uint8_t lut[256];
            static int lut_g = -1;
            size_t n = (size_t)w * (size_t)h;
            if (n > p->gcap) {
                uint32_t *nb = (uint32_t *)realloc(p->gbuf, n * 4);
                if (nb) { p->gbuf = nb; p->gcap = n; }
            }
            if (n <= p->gcap) {
                if (lut_g != gamma) { hostopt_gamma_lut(gamma, lut); lut_g = gamma; }
                for (size_t i = 0; i < n; i++) {
                    uint32_t c = argb[i];
                    p->gbuf[i] = 0xFF000000u | (uint32_t)lut[c >> 16 & 255] << 16 | (uint32_t)lut[c >> 8 & 255] << 8 | lut[c & 255];
                }
                src = p->gbuf;
            }
        }
        int box[4] = {0, 0, w, h};
        d3p_upload(p, p->pic, src, w, box);
        p->aspect = aspect;
    }
    static const float black[4] = {0.f, 0.f, 0.f, 1.f};
    X11_FN(ctx, X11_CTX_OMSETRENDERTARGETS, void, (void *, UINT, void *const *, void *))(ctx, 1, &p->rtv, NULL);
    X11_FN(ctx, X11_CTX_CLEARRENDERTARGETVIEW, void, (void *, void *, const float *))(ctx, p->rtv, black);
    X11_FN(ctx, X11_CTX_IASETINPUTLAYOUT, void, (void *, void *))(ctx, NULL);
    X11_FN(ctx, X11_CTX_IASETPRIMITIVETOPOLOGY, void, (void *, UINT))(ctx, X11_TOPOLOGY_TRIANGLELIST);
    X11_FN(ctx, X11_CTX_VSSETSHADER, void, (void *, void *, void *const *, UINT))(ctx, p->vs, NULL, 0);
    X11_FN(ctx, X11_CTX_PSSETSHADER, void, (void *, void *, void *const *, UINT))(ctx, p->ps, NULL, 0);
    X11_FN(ctx, X11_CTX_PSSETCONSTANTBUFFERS, void, (void *, UINT, UINT, void *const *))(ctx, 0, 1, &p->cb);
    X11_FN(ctx, X11_CTX_RSSETSTATE, void, (void *, void *))(ctx, p->rast);
    if (p->pic && p->pic_w > 0) {
        float a = p->aspect > 0.f ? p->aspect : 4.f / 3.f;
        int dw = cw, dh = (int)((float)cw / a + 0.5f);
        if (dh > ch) { dh = ch; dw = (int)((float)ch * a + 0.5f); }
        int dx = (cw - dw) / 2, dy = (ch - dh) / 2;
        if (dw > 0 && dh > 0) {
            static int lin = -1;
            if (lin < 0) { const char *e = getenv("ILLBLEED_PRESENT_FILTER"); lin = e && !strcmp(e, "linear"); }
            int shrink = !lin && p->pic_w >= dw && p->pic_h >= dh && (p->pic_w > dw || p->pic_h > dh);
            d3p_draw(p, p->pic_srv, shrink ? p->smp_pt : p->smp_lin, (float)dx, (float)dy, (float)dw, (float)dh, (float)p->pic_w,
                 (float)p->pic_h, shrink ? 2.f : 0.f, 0);
        }
    }
    const uint32_t *lp = NULL;
    int dirty[4] = {0, 0, 0, 0};
    if (layer && layer(cw, ch, &lp, dirty) && lp) {
        if (!p->ovl || p->ovl_w != cw || p->ovl_h != ch) {
            if (!d3p_ensure_texture(p, &p->ovl, &p->ovl_srv, cw, ch)) return 0;
            p->ovl_w = cw;
            p->ovl_h = ch;
            p->ovl_fresh = 1;
        }
        if (p->ovl_fresh) { dirty[0] = dirty[1] = 0; dirty[2] = cw; dirty[3] = ch; p->ovl_fresh = 0; }
        if (dirty[2] > dirty[0] && dirty[3] > dirty[1]) d3p_upload(p, p->ovl, lp, cw, dirty);
        d3p_draw(p, p->ovl_srv, p->smp_pt, 0.f, 0.f, (float)cw, (float)ch, (float)cw, (float)ch, 1.f, 1);
    }
    return 1;
}

static int d3p_resize_if_needed(d3p *p, HWND hwnd, int *cw, int *ch) {
    if (!d3p_client_size(hwnd, cw, ch)) return 2;   /* minimised: nothing to show */
    if (*cw == p->bw && *ch == p->bh && !g_resized) return 1;
    g_resized = 0;
    if (*cw == p->bw && *ch == p->bh) return 1;
    X11_FN(p->ctx, X11_CTX_OMSETRENDERTARGETS, void, (void *, UINT, void *const *, void *))(p->ctx, 0, NULL, NULL);
    X11_RELEASE(p->rtv);
    X11_FN(p->ctx, X11_CTX_FLUSH, void, (void *))(p->ctx);
    HRESULT hr = X11_FN(p->sc, X11_SC_RESIZEBUFFERS, HRESULT, (void *, UINT, UINT, UINT, UINT, UINT))(p->sc, 0, (UINT)*cw, (UINT)*ch, 0, p->sc_flags);
    if (FAILED(hr)) {
        fprintf(stderr, "[d3d11] ResizeBuffers %dx%d failed (0x%08lX)\n", *cw, *ch, (unsigned long)hr);
        return 0;
    }
    p->bw = *cw;
    p->bh = *ch;
    return d3p_make_rtv(p);
}

void pvr_d3d11_resized(void) { g_resized = 1; }

static void d3p_lost(const char *why, HRESULT hr) {
    HRESULT r = g_p.dev ? X11_FN(g_p.dev, X11_DEV_GETDEVICEREMOVEDREASON, HRESULT, (void *))(g_p.dev) : hr;
    fprintf(stderr, "[d3d11] %s (0x%08lX, reason 0x%08lX): the device is made again\n", why, (unsigned long)hr, (unsigned long)r);
    d3p_p_free(&g_p);
    if (++g_lost > 3) {
        fprintf(stderr, "[d3d11] the device was lost %d times: presenting with GDI from now on\n", g_lost);
        g_failed = 1;
    }
}

int pvr_d3d11_present(void *hwnd, const uint32_t *argb, int w, int h, float aspect, int vsync) {
    if (g_failed || !hwnd) return 0;
    if (!g_p.ok) {
        if (!d3p_p_init(&g_p, (HWND)hwnd, d3p_want_warp_env(), 1)) {
            int cw, ch;
            if (!d3p_client_size((HWND)hwnd, &cw, &ch)) return 1;   /* minimised at start: try again later */
            g_failed = 1;
            return 0;
        }
    }
    int cw, ch;
    int r = d3p_resize_if_needed(&g_p, (HWND)hwnd, &cw, &ch);
    if (r == 2) return 1;
    if (!r) { d3p_lost("swapchain resize failed", E_FAIL); return g_failed ? 0 : 1; }
    if (!d3p_render(&g_p, argb, w, h, aspect, g_present_gamma, overlay_layer, cw, ch)) {
        d3p_lost("drawing failed", E_FAIL);
        return g_failed ? 0 : 1;
    }
    UINT flags = X11_PRESENT_DO_NOT_WAIT;
    if (!vsync && g_p.tearing) flags |= X11_PRESENT_ALLOW_TEARING;
    HRESULT hr = X11_FN(g_p.sc, X11_SC_PRESENT, HRESULT, (void *, UINT, UINT))(g_p.sc, vsync ? 1u : 0u, flags);
    if (hr == X11_ERROR_WAS_STILL_DRAWING) { g_p.dropped++; return 1; }   /* the queue is full: this vblank is not shown */
    if (hr == X11_ERROR_DEVICE_REMOVED || hr == X11_ERROR_DEVICE_RESET) { d3p_lost("device removed", hr); return g_failed ? 0 : 1; }
    if (FAILED(hr)) {
        static int warned;
        if (!warned++) fprintf(stderr, "[d3d11] Present failed (0x%08lX)\n", (unsigned long)hr);
        return 1;
    }
    g_p.presented++;
    return 1;
}

const char *pvr_d3d11_device(void) {
    static char s[224];
    if (!g_p.ok) return "";
    snprintf(s, sizeof s, "%s, %s, feature level %s", g_p.name[0] ? g_p.name : "?", g_p.warp ? "WARP" : "hardware", d3p_fl_name(g_p.fl));
    return s;
}

/* ---- the offscreen self-test (runtime/tests/test_d3d11.c) ----
 * A hidden window (never shown), a device of the asked kind, one frame
 * rendered into the back buffer as the presenter does and read back before
 * any Present. */
static const uint32_t *g_test_layer;
static int d3p_test_layer(int w, int h, const uint32_t **px, int dirty[4]) {
    if (!g_test_layer) return 0;
    *px = g_test_layer;
    dirty[0] = dirty[1] = 0;
    dirty[2] = w;
    dirty[3] = h;
    return 1;
}
static LRESULT CALLBACK d3p_test_wndproc(HWND h, UINT m, WPARAM wp, LPARAM lp) { return DefWindowProcA(h, m, wp, lp); }

int pvr_d3d11_selftest(int warp, int cw, int ch, const uint32_t *argb, int w, int h, float aspect, int gamma,
                       const uint32_t *layer, uint32_t *out, char *dev, size_t cap) {
    if (dev && cap) dev[0] = 0;
    if (!d3p_load_dll()) return 0;
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = d3p_test_wndproc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = "StillbleedD3D11SelfTest";
    RegisterClassA(&wc);
    /* WS_POPUP without WS_VISIBLE, never ShowWindow: nothing on screen */
    HWND hwnd = CreateWindowExA(WS_EX_TOOLWINDOW, wc.lpszClassName, "", WS_POPUP, 0, 0, cw, ch, NULL, NULL, wc.hInstance, NULL);
    if (!hwnd) return 0;
    d3p p;
    memset(&p, 0, sizeof p);
    int ok = 0;
    if (d3p_p_init(&p, hwnd, warp ? 1 : 0, 0)) {
        if (dev && cap)
            snprintf(dev, cap, "%s (%s, feature level %s, %s%s)", p.name, warp ? "WARP" : "hardware", d3p_fl_name(p.fl),
                     p.flip == 0 ? "flip discard" : p.flip == 1 ? "flip sequential" : "blt discard",
                     p.tearing ? ", tearing supported" : "");
        g_test_layer = layer;
        if (p.bw == cw && p.bh == ch && d3p_render(&p, argb, w, h, aspect, gamma, d3p_test_layer, cw, ch)) {
            void *bb = NULL, *st = NULL;
            X11_TEXTURE2D_DESC t;
            memset(&t, 0, sizeof t);
            t.Width = (UINT)cw;
            t.Height = (UINT)ch;
            t.MipLevels = t.ArraySize = 1;
            t.Format = X11_FMT_B8G8R8A8_UNORM;
            t.SampleDesc.Count = 1;
            t.Usage = X11_USAGE_STAGING;
            t.CPUAccessFlags = X11_CPU_ACCESS_READ;
            HRESULT hr = X11_FN(p.sc, X11_SC_GETBUFFER, HRESULT, (void *, UINT, const GUID *, void **))(p.sc, 0, &X11_IID_ID3D11Texture2D, &bb);
            if (SUCCEEDED(hr))
                hr = X11_FN(p.dev, X11_DEV_CREATETEXTURE2D, HRESULT, (void *, const X11_TEXTURE2D_DESC *, const void *, void **))(p.dev, &t, NULL, &st);
            if (SUCCEEDED(hr)) {
                X11_FN(p.ctx, X11_CTX_COPYRESOURCE, void, (void *, void *, void *))(p.ctx, st, bb);
                X11_MAPPED_SUBRESOURCE m;
                hr = X11_FN(p.ctx, X11_CTX_MAP, HRESULT, (void *, void *, UINT, UINT, UINT, X11_MAPPED_SUBRESOURCE *))(p.ctx, st, 0, X11_MAP_READ, 0, &m);
                if (SUCCEEDED(hr)) {
                    for (int y = 0; y < ch; y++) memcpy(out + (size_t)y * cw, (const uint8_t *)m.pData + (size_t)y * m.RowPitch, (size_t)cw * 4);
                    X11_FN(p.ctx, X11_CTX_UNMAP, void, (void *, void *, UINT))(p.ctx, st, 0);
                    ok = 1;
                }
            }
            X11_RELEASE(st);
            X11_RELEASE(bb);
            /* and one Present, which must not fail on a hidden window */
            if (ok) {
                hr = X11_FN(p.sc, X11_SC_PRESENT, HRESULT, (void *, UINT, UINT))(p.sc, 0, X11_PRESENT_DO_NOT_WAIT);
                if (FAILED(hr) && hr != X11_ERROR_WAS_STILL_DRAWING) ok = 0;
            }
        }
        g_test_layer = NULL;
    }
    d3p_p_free(&p);
    DestroyWindow(hwnd);
    return ok;
}
#else
int pvr_d3d11_present(void *hwnd, const uint32_t *argb, int w, int h, float aspect, int vsync) {
    (void)hwnd; (void)argb; (void)w; (void)h; (void)aspect; (void)vsync;
    return 0;
}
void pvr_d3d11_resized(void) {}
const char *pvr_d3d11_device(void) { return ""; }
int pvr_d3d11_selftest(int warp, int cw, int ch, const uint32_t *argb, int w, int h, float aspect, int gamma,
                       const uint32_t *layer, uint32_t *out, char *dev, size_t cap) {
    (void)warp; (void)cw; (void)ch; (void)argb; (void)w; (void)h; (void)aspect; (void)gamma; (void)layer; (void)out;
    if (dev && cap) dev[0] = 0;
    return 0;
}
#endif
