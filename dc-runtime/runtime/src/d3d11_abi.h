/* The few Direct3D 11 / DXGI declarations the D3D11 presenter (pvr_d3d11.c)
 * uses, written here from Microsoft's documented interfaces: the release
 * toolchain's (llvm-mingw's) d3d11.h / dxgi.h are generated from Wine's IDL
 * (LGPL), which this MIT runtime does not pull in.  Methods are called through
 * their vtable slot (X11_FN), structures and constants are the documented
 * ones under an X11_ prefix, so nothing clashes with the SDK's names.
 *
 * Every slot, structure size, field offset, constant and GUID below is
 * checked against the Windows SDK's own headers by runtime/tests/
 * test_d3d11_abi.c (clang-cl / MSVC builds, which have the SDK): a wrong
 * number there fails the build of that test.  d3d11.dll and dxgi.dll are
 * opened at run time (LoadLibrary), so no import library is needed either.
 */
#ifndef D3D11_ABI_H
#define D3D11_ABI_H

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

/* a COM method by vtable slot: X11_FN(obj, slot, return type, (arg types)) */
#define X11_FN(o, slot, ret, args) ((ret(STDMETHODCALLTYPE *) args)((*(void ***)(o))[slot]))
#define X11_RELEASE(o) do { if (o) { X11_FN((o), 2, ULONG, (void *))(o); (o) = NULL; } } while (0)

/* ---- vtable slots ---- */
enum {
    X11_QUERYINTERFACE = 0,
    /* ID3D11Device */
    X11_DEV_CREATEBUFFER = 3, X11_DEV_CREATETEXTURE2D = 5, X11_DEV_CREATESRV = 7, X11_DEV_CREATERTV = 9,
    X11_DEV_CREATEVS = 12, X11_DEV_CREATEPS = 15, X11_DEV_CREATEBLENDSTATE = 20, X11_DEV_CREATERASTERIZERSTATE = 22,
    X11_DEV_CREATESAMPLERSTATE = 23, X11_DEV_GETFEATURELEVEL = 37, X11_DEV_GETDEVICEREMOVEDREASON = 39,
    X11_DEV_GETIMMEDIATECONTEXT = 40,
    /* ID3D11DeviceContext */
    X11_CTX_VSSETCONSTANTBUFFERS = 7, X11_CTX_PSSETSHADERRESOURCES = 8, X11_CTX_PSSETSHADER = 9, X11_CTX_PSSETSAMPLERS = 10,
    X11_CTX_VSSETSHADER = 11, X11_CTX_DRAW = 13, X11_CTX_MAP = 14, X11_CTX_UNMAP = 15, X11_CTX_PSSETCONSTANTBUFFERS = 16,
    X11_CTX_IASETINPUTLAYOUT = 17, X11_CTX_IASETPRIMITIVETOPOLOGY = 24, X11_CTX_OMSETRENDERTARGETS = 33,
    X11_CTX_OMSETBLENDSTATE = 35, X11_CTX_RSSETSTATE = 43, X11_CTX_RSSETVIEWPORTS = 44, X11_CTX_COPYRESOURCE = 47,
    X11_CTX_UPDATESUBRESOURCE = 48, X11_CTX_CLEARRENDERTARGETVIEW = 50, X11_CTX_CLEARSTATE = 110, X11_CTX_FLUSH = 111,
    /* IDXGIObject */
    X11_DXGI_GETPARENT = 6,
    /* IDXGIDevice / IDXGIDevice1 */
    X11_DXGIDEV_GETADAPTER = 7, X11_DXGIDEV_SETMAXIMUMFRAMELATENCY = 12,
    /* IDXGIAdapter */
    X11_ADAPTER_GETDESC = 8,
    /* IDXGIFactory / IDXGIFactory2 / IDXGIFactory5 */
    X11_FACTORY_MAKEWINDOWASSOCIATION = 8, X11_FACTORY2_CREATESWAPCHAINFORHWND = 15, X11_FACTORY5_CHECKFEATURESUPPORT = 28,
    /* IDXGISwapChain */
    X11_SC_PRESENT = 8, X11_SC_GETBUFFER = 9, X11_SC_RESIZEBUFFERS = 13,
};

/* ---- constants ---- */
enum {
    X11_DRIVER_TYPE_HARDWARE = 1, X11_DRIVER_TYPE_WARP = 5,
    X11_SDK_VERSION = 7,
    X11_CREATE_DEVICE_BGRA_SUPPORT = 0x20,
    X11_FL_9_1 = 0x9100, X11_FL_10_0 = 0xa000, X11_FL_10_1 = 0xa100, X11_FL_11_0 = 0xb000, X11_FL_11_1 = 0xb100,
    X11_FMT_B8G8R8A8_UNORM = 87,
    X11_USAGE_DEFAULT = 0, X11_USAGE_DYNAMIC = 2, X11_USAGE_STAGING = 3,
    X11_BIND_CONSTANT_BUFFER = 0x4, X11_BIND_SHADER_RESOURCE = 0x8, X11_BIND_RENDER_TARGET = 0x20,
    X11_CPU_ACCESS_WRITE = 0x10000, X11_CPU_ACCESS_READ = 0x20000,
    X11_MAP_READ = 1, X11_MAP_WRITE_DISCARD = 4,
    X11_FILTER_POINT = 0, X11_FILTER_LINEAR = 0x15,
    X11_ADDRESS_CLAMP = 3, X11_COMPARISON_NEVER = 1,
    X11_BLEND_ONE = 2, X11_BLEND_INV_SRC_ALPHA = 6, X11_BLEND_OP_ADD = 1, X11_COLOR_WRITE_ALL = 0xF,
    X11_FILL_SOLID = 3, X11_CULL_NONE = 1,
    X11_TOPOLOGY_TRIANGLELIST = 4,
    X11_DXGI_USAGE_RENDER_TARGET_OUTPUT = 0x20,
    X11_SCALING_STRETCH = 0,
    X11_SWAP_EFFECT_DISCARD = 0, X11_SWAP_EFFECT_FLIP_SEQUENTIAL = 3, X11_SWAP_EFFECT_FLIP_DISCARD = 4,
    X11_ALPHA_MODE_UNSPECIFIED = 0,
    X11_SWAP_CHAIN_FLAG_ALLOW_TEARING = 2048,
    X11_PRESENT_DO_NOT_WAIT = 0x8, X11_PRESENT_ALLOW_TEARING = 0x200,
    X11_MWA_NO_ALT_ENTER = 2,
    X11_FEATURE_PRESENT_ALLOW_TEARING = 0,
};
#define X11_ERROR_WAS_STILL_DRAWING ((HRESULT)0x887A000AL)
#define X11_ERROR_DEVICE_REMOVED ((HRESULT)0x887A0005L)
#define X11_ERROR_DEVICE_RESET ((HRESULT)0x887A0007L)
#define X11_ERROR_INVALID_CALL ((HRESULT)0x887A0001L)

/* ---- structures ---- */
typedef struct { UINT Count, Quality; } X11_SAMPLE_DESC;
typedef struct {
    UINT Width, Height, MipLevels, ArraySize;
    UINT Format;
    X11_SAMPLE_DESC SampleDesc;
    UINT Usage, BindFlags, CPUAccessFlags, MiscFlags;
} X11_TEXTURE2D_DESC;
typedef struct { const void *pSysMem; UINT SysMemPitch, SysMemSlicePitch; } X11_SUBRESOURCE_DATA;
typedef struct { void *pData; UINT RowPitch, DepthPitch; } X11_MAPPED_SUBRESOURCE;
typedef struct { UINT ByteWidth, Usage, BindFlags, CPUAccessFlags, MiscFlags, StructureByteStride; } X11_BUFFER_DESC;
typedef struct {
    UINT Filter, AddressU, AddressV, AddressW;
    FLOAT MipLODBias;
    UINT MaxAnisotropy, ComparisonFunc;
    FLOAT BorderColor[4];
    FLOAT MinLOD, MaxLOD;
} X11_SAMPLER_DESC;
typedef struct {
    BOOL BlendEnable;
    UINT SrcBlend, DestBlend, BlendOp, SrcBlendAlpha, DestBlendAlpha, BlendOpAlpha;
    UINT8 RenderTargetWriteMask;
} X11_RENDER_TARGET_BLEND_DESC;
typedef struct {
    BOOL AlphaToCoverageEnable, IndependentBlendEnable;
    X11_RENDER_TARGET_BLEND_DESC RenderTarget[8];
} X11_BLEND_DESC;
typedef struct {
    UINT FillMode, CullMode;
    BOOL FrontCounterClockwise;
    INT DepthBias;
    FLOAT DepthBiasClamp, SlopeScaledDepthBias;
    BOOL DepthClipEnable, ScissorEnable, MultisampleEnable, AntialiasedLineEnable;
} X11_RASTERIZER_DESC;
typedef struct { FLOAT TopLeftX, TopLeftY, Width, Height, MinDepth, MaxDepth; } X11_VIEWPORT;
typedef struct { UINT left, top, front, right, bottom, back; } X11_BOX;
typedef struct {
    UINT Width, Height, Format;
    BOOL Stereo;
    X11_SAMPLE_DESC SampleDesc;
    UINT BufferUsage, BufferCount, Scaling, SwapEffect, AlphaMode, Flags;
} X11_SWAP_CHAIN_DESC1;
typedef struct {
    WCHAR Description[128];
    UINT VendorId, DeviceId, SubSysId, Revision;
    SIZE_T DedicatedVideoMemory, DedicatedSystemMemory, SharedSystemMemory;
    LUID AdapterLuid;
} X11_ADAPTER_DESC;

/* ---- interface ids ---- */
static const GUID X11_IID_IDXGIDevice = {0x54ec77fa, 0x1377, 0x44e6, {0x8c, 0x32, 0x88, 0xfd, 0x5f, 0x44, 0xc8, 0x4c}};
static const GUID X11_IID_IDXGIDevice1 = {0x77db970f, 0x6276, 0x48ba, {0xba, 0x28, 0x07, 0x01, 0x43, 0xb4, 0x39, 0x2c}};
static const GUID X11_IID_IDXGIFactory2 = {0x50c83a1c, 0xe072, 0x4c48, {0x87, 0xb0, 0x36, 0x30, 0xfa, 0x36, 0xa6, 0xd0}};
static const GUID X11_IID_IDXGIFactory5 = {0x7632e1f5, 0xee65, 0x4dca, {0x87, 0xfd, 0x84, 0xcd, 0x75, 0xf8, 0x83, 0x8d}};
static const GUID X11_IID_ID3D11Texture2D = {0x6f15aaf2, 0xd208, 0x4e89, {0x9a, 0xb4, 0x48, 0x95, 0x35, 0xd3, 0x4f, 0x9c}};

/* D3D11CreateDevice (d3d11.dll) */
typedef HRESULT(WINAPI *X11_PFN_CREATE_DEVICE)(void *adapter, UINT driver_type, HMODULE software, UINT flags,
                                               const UINT *feature_levels, UINT nlevels, UINT sdk_version, void **device,
                                               UINT *feature_level, void **context);
#endif /* _WIN32 */
#endif
