// Freestanding C11 Direct3D 11.0 / DXGI 1.0 guest COM runtime and state tracker.
// Designed for Dark Souls II: Scholar of the First Sin (DLCG2/DLGR backend)
// and portable across Windows tests and ARM64 iOS Metal.
#ifndef PEAKSOULS_D3D11_RUNTIME_H
#define PEAKSOULS_D3D11_RUNTIME_H

#include <stddef.h>
#include <stdint.h>
#include "dxbc_msl.h"

#ifdef __cplusplus
extern "C" {
#endif

// ---- HRESULT & DXGI/D3D11 Constants ----
#define PS_S_OK                 0x00000000u
#define PS_S_FALSE              0x00000001u
#define PS_E_NOTIMPL            0x80004001u
#define PS_E_NOINTERFACE        0x80004002u
#define PS_E_FAIL               0x80004005u
#define PS_E_OUTOFMEMORY        0x8007000Eu
#define PS_E_INVALIDARG         0x80070057u
#define PS_DXGI_ERR_NOT_FOUND   0x887A0002u
#define PS_DXGI_ERR_INVALID_CALL 0x887A0001u

// DXGI_FORMAT values observed in DS2 SotFS + standard index/vertex formats
typedef enum PSDxgiFormat {
    PS_FMT_UNKNOWN              = 0,
    PS_FMT_R32G32B32A32_FLOAT   = 2,
    PS_FMT_R32G32B32A32_UINT    = 3,
    PS_FMT_R32G32B32_FLOAT      = 6,
    PS_FMT_R16G16B16A16_FLOAT   = 10,
    PS_FMT_R16G16B16A16_UNORM   = 11,
    PS_FMT_R16G16B16A16_UINT    = 12,
    PS_FMT_R16G16B16A16_SNORM   = 13,
    PS_FMT_R16G16B16A16_SINT    = 14,
    PS_FMT_R32G32_FLOAT         = 16,
    PS_FMT_R32G32_UINT          = 17,
    PS_FMT_R10G10B10A2_UNORM    = 24,
    PS_FMT_R11G11B10_FLOAT      = 26,
    PS_FMT_R8G8B8A8_TYPELESS    = 27,
    PS_FMT_R8G8B8A8_UNORM       = 28,
    PS_FMT_R8G8B8A8_UNORM_SRGB  = 29,
    PS_FMT_R8G8B8A8_UINT        = 30,
    PS_FMT_R8G8B8A8_SNORM       = 31,
    PS_FMT_R8G8B8A8_SINT        = 32,
    PS_FMT_R16G16_FLOAT         = 34,
    PS_FMT_R16G16_UNORM         = 35,
    PS_FMT_R16G16_UINT          = 36,
    PS_FMT_R16G16_SNORM         = 37,
    PS_FMT_R16G16_SINT          = 38,
    PS_FMT_R32_TYPELESS         = 39,
    PS_FMT_D32_FLOAT            = 40,
    PS_FMT_R32_FLOAT            = 41,
    PS_FMT_R32_UINT             = 42,
    PS_FMT_R24G8_TYPELESS       = 44,
    PS_FMT_D24_UNORM_S8_UINT    = 45,
    PS_FMT_R24_UNORM_X8_TYPELESS = 46,
    PS_FMT_X24_TYPELESS_G8_UINT = 47,
    PS_FMT_R16_TYPELESS         = 53,
    PS_FMT_R16_FLOAT            = 54,
    PS_FMT_D16_UNORM            = 55,
    PS_FMT_R16_UNORM            = 56,
    PS_FMT_R16_UINT             = 57,
    PS_FMT_R8_UNORM             = 61,
    PS_FMT_A8_UNORM             = 65,
    PS_FMT_BC1_TYPELESS         = 70,
    PS_FMT_BC1_UNORM            = 71,
    PS_FMT_BC1_UNORM_SRGB       = 72,
    PS_FMT_BC2_TYPELESS         = 73,
    PS_FMT_BC2_UNORM            = 74,
    PS_FMT_BC2_UNORM_SRGB       = 75,
    PS_FMT_BC3_TYPELESS         = 76,
    PS_FMT_BC3_UNORM            = 77,
    PS_FMT_BC3_UNORM_SRGB       = 78,
    PS_FMT_B8G8R8A8_UNORM       = 87,
    PS_FMT_B8G8R8A8_UNORM_SRGB  = 91
} PSDxgiFormat;

// D3D11_USAGE
enum {
    PS_D3D_USAGE_DEFAULT   = 0,
    PS_D3D_USAGE_IMMUTABLE = 1,
    PS_D3D_USAGE_DYNAMIC   = 2,
    PS_D3D_USAGE_STAGING   = 3
};

// D3D11_BIND_FLAG
enum {
    PS_D3D_BIND_VB  = 0x01u,
    PS_D3D_BIND_IB  = 0x02u,
    PS_D3D_BIND_CB  = 0x04u,
    PS_D3D_BIND_SRV = 0x08u,
    PS_D3D_BIND_SO  = 0x10u,
    PS_D3D_BIND_RTV = 0x20u,
    PS_D3D_BIND_DSV = 0x40u,
    PS_D3D_BIND_UAV = 0x80u
};

// D3D11_CPU_ACCESS_FLAG
enum {
    PS_D3D_CPU_WRITE = 0x10000u,
    PS_D3D_CPU_READ  = 0x20000u
};

// D3D11_RESOURCE_MISC_FLAG
enum {
    PS_D3D_MISC_GENMIPS = 0x01u,
    PS_D3D_MISC_CUBE    = 0x04u
};

// D3D11_MAP
enum {
    PS_D3D_MAP_READ               = 1,
    PS_D3D_MAP_WRITE              = 2,
    PS_D3D_MAP_READ_WRITE         = 3,
    PS_D3D_MAP_WRITE_DISCARD      = 4,
    PS_D3D_MAP_WRITE_NO_OVERWRITE = 5
};

// D3D11_DSV_FLAG
enum {
    PS_D3D_DSV_READ_ONLY_DEPTH   = 0x01u,
    PS_D3D_DSV_READ_ONLY_STENCIL = 0x02u
};

// D3D11_CLEAR_FLAG
enum {
    PS_D3D_CLEAR_DEPTH   = 0x01u,
    PS_D3D_CLEAR_STENCIL = 0x02u
};

// ---- Exact Win64 ABI Descriptors ----
typedef struct PSD3D11BufferDesc {
    uint32_t ByteWidth;
    uint32_t Usage;
    uint32_t BindFlags;
    uint32_t CPUAccessFlags;
    uint32_t MiscFlags;
    uint32_t StructureByteStride;
} PSD3D11BufferDesc;

typedef struct PSD3D11Tex1DDesc {
    uint32_t Width;
    uint32_t MipLevels;
    uint32_t ArraySize;
    uint32_t Format;
    uint32_t Usage;
    uint32_t BindFlags;
    uint32_t CPUAccessFlags;
    uint32_t MiscFlags;
} PSD3D11Tex1DDesc;

typedef struct PSD3D11Tex2DDesc {
    uint32_t Width;
    uint32_t Height;
    uint32_t MipLevels;
    uint32_t ArraySize;
    uint32_t Format;
    uint32_t SampleCount;
    uint32_t SampleQuality;
    uint32_t Usage;
    uint32_t BindFlags;
    uint32_t CPUAccessFlags;
    uint32_t MiscFlags;
} PSD3D11Tex2DDesc;

typedef struct PSD3D11Tex3DDesc {
    uint32_t Width;
    uint32_t Height;
    uint32_t Depth;
    uint32_t MipLevels;
    uint32_t Format;
    uint32_t Usage;
    uint32_t BindFlags;
    uint32_t CPUAccessFlags;
    uint32_t MiscFlags;
} PSD3D11Tex3DDesc;

typedef struct PSD3D11SubresourceData {
    const void *pSysMem;
    uint32_t SysMemPitch;
    uint32_t SysMemSlicePitch;
} PSD3D11SubresourceData;

typedef struct PSD3D11MappedSubresource {
    void    *pData;
    uint32_t RowPitch;
    uint32_t DepthPitch;
} PSD3D11MappedSubresource;

typedef struct PSD3D11Box {
    uint32_t left, top, front;
    uint32_t right, bottom, back;
} PSD3D11Box;

typedef struct PSD3D11Viewport {
    float TopLeftX, TopLeftY;
    float Width, Height;
    float MinDepth, MaxDepth;
} PSD3D11Viewport;

typedef struct PSD3D11Rect {
    int32_t left, top, right, bottom;
} PSD3D11Rect;

typedef struct PSD3D11ViewDesc {
    uint32_t Format;
    uint32_t ViewDimension; // Unified D3D11_SRV_DIMENSION numbering (1=BUF, 2=1D, 3=1DARRAY, 4=2D, 5=2DARRAY, 8=3D, 9=CUBE, 10=CUBEARRAY, 11=BUFEX)
    uint32_t FirstMip;      // MostDetailedMip / MipSlice / FirstElement
    uint32_t MipCount;      // MipLevels (SRV, 0 or UINT_MAX = all) / NumElements (BUF); 1 for RTV/DSV
    uint32_t FirstSlice;    // FirstArraySlice / FirstWSlice / First2DArrayFace
    uint32_t SliceCount;    // ArraySize / WSize / NumCubes (0 or UINT_MAX = all)
    uint32_t Flags;         // DSV read-only flags / BufferEx flags
} PSD3D11ViewDesc;

typedef struct PSD3D11InputElement {
    char     SemanticName[32];
    uint32_t SemanticIndex;
    uint32_t Format;
    uint32_t InputSlot;
    uint32_t AlignedByteOffset;
    uint32_t InputSlotClass;
    uint32_t InstanceDataStepRate;
} PSD3D11InputElement;

typedef struct PSD3D11InputLayoutDesc {
    uint32_t            Count;
    PSD3D11InputElement Elements[16];
} PSD3D11InputLayoutDesc;

typedef struct PSD3D11RTBlendDesc {
    uint32_t BlendEnable;
    uint32_t SrcBlend;
    uint32_t DestBlend;
    uint32_t BlendOp;
    uint32_t SrcBlendAlpha;
    uint32_t DestBlendAlpha;
    uint32_t BlendOpAlpha;
    uint8_t  RenderTargetWriteMask;
    uint8_t  _pad[3];
} PSD3D11RTBlendDesc;

typedef struct PSD3D11BlendDesc {
    uint32_t AlphaToCoverageEnable;
    uint32_t IndependentBlendEnable;
    PSD3D11RTBlendDesc RenderTarget[8];
} PSD3D11BlendDesc;

typedef struct PSD3D11StencilOpDesc {
    uint32_t StencilFailOp;
    uint32_t StencilDepthFailOp;
    uint32_t StencilPassOp;
    uint32_t StencilFunc;
} PSD3D11StencilOpDesc;

typedef struct PSD3D11DepthStencilDesc {
    uint32_t DepthEnable;
    uint32_t DepthWriteMask;
    uint32_t DepthFunc;
    uint32_t StencilEnable;
    uint8_t  StencilReadMask;
    uint8_t  StencilWriteMask;
    uint8_t  _pad[2];
    PSD3D11StencilOpDesc FrontFace;
    PSD3D11StencilOpDesc BackFace;
} PSD3D11DepthStencilDesc;

typedef struct PSD3D11RasterizerDesc {
    uint32_t FillMode;
    uint32_t CullMode;
    uint32_t FrontCounterClockwise;
    int32_t  DepthBias;
    float    DepthBiasClamp;
    float    SlopeScaledDepthBias;
    uint32_t DepthClipEnable;
    uint32_t ScissorEnable;
    uint32_t MultisampleEnable;
    uint32_t AntialiasedLineEnable;
} PSD3D11RasterizerDesc;

typedef struct PSD3D11SamplerDesc {
    uint32_t Filter;
    uint32_t AddressU;
    uint32_t AddressV;
    uint32_t AddressW;
    float    MipLODBias;
    uint32_t MaxAnisotropy;
    uint32_t ComparisonFunc;
    float    BorderColor[4];
    float    MinLOD;
    float    MaxLOD;
} PSD3D11SamplerDesc;

typedef struct PSDxgiSwapChainDesc {
    uint32_t Width;
    uint32_t Height;
    uint32_t RefreshNum;
    uint32_t RefreshDen;
    uint32_t Format;
    uint32_t ScanlineOrdering;
    uint32_t Scaling;
    uint32_t SampleCount;
    uint32_t SampleQuality;
    uint32_t BufferUsage;
    uint32_t BufferCount;
    uint64_t OutputWindow;
    uint32_t Windowed;
    uint32_t SwapEffect;
    uint32_t Flags;
} PSDxgiSwapChainDesc;

typedef struct PSDxgiModeDesc {
    uint32_t Width;
    uint32_t Height;
    uint32_t RefreshNum;
    uint32_t RefreshDen;
    uint32_t Format;
    uint32_t ScanlineOrdering;
    uint32_t Scaling;
} PSDxgiModeDesc;

// ---- Object Kinds & Handle Table ----
typedef enum PSObjKind {
    PS_OBJ_FREE          = 0,
    PS_OBJ_FACTORY       = 1,
    PS_OBJ_ADAPTER       = 2,
    PS_OBJ_OUTPUT        = 3,
    PS_OBJ_SWAPCHAIN     = 4,
    PS_OBJ_DEVICE        = 5,
    PS_OBJ_DXGI_DEVICE   = 6,
    PS_OBJ_CONTEXT       = 7,
    PS_OBJ_BUFFER        = 9,
    PS_OBJ_TEX1D         = 10,
    PS_OBJ_TEX2D         = 11,
    PS_OBJ_TEX3D         = 12,
    PS_OBJ_SRV           = 13,
    PS_OBJ_RTV           = 14,
    PS_OBJ_DSV           = 15,
    PS_OBJ_VS            = 16,
    PS_OBJ_PS            = 17,
    PS_OBJ_INPUT_LAYOUT  = 18,
    PS_OBJ_BLEND_STATE   = 19,
    PS_OBJ_DS_STATE      = 20,
    PS_OBJ_RS_STATE      = 21,
    PS_OBJ_SAMPLER       = 22,
    PS_OBJ_QUERY         = 23
} PSObjKind;

// Index 0 is null. Level loading needs considerably more handles than the UI.
#define PS_D3D11_MAX_OBJECTS  65536u
// Occlusion reports a sample count, unlike the boolean EVENT query.
// Without hardware visibility data, assume a small visible area (4 x 4).
// Scholar rejects counts <= 10 when deciding which scenery to draw.
#define PS_D3D11_VISIBLE_SAMPLES 16u
#define PS_D3D11_MAX_CB       14u
#define PS_D3D11_MAX_SRV      17u
#define PS_D3D11_MAX_SAMPLER  16u
#define PS_D3D11_MAX_VB       16u
#define PS_D3D11_MAX_RTV      8u
#define PS_D3D11_MAX_BACKBUF  4u

typedef uint32_t PSHandleId;

// Complete bound graphics pipeline state snapshot passed to backend on Draw*.
typedef struct PSD3D11PipelineState {
    PSHandleId vs, ps;
    PSHandleId input_layout;
    PSHandleId blend_state, ds_state, rs_state;
    float      blend_factor[4];
    uint32_t   sample_mask;
    uint32_t   stencil_ref;
    uint32_t   topology;

    PSHandleId vs_cb[PS_D3D11_MAX_CB];
    PSHandleId ps_cb[PS_D3D11_MAX_CB];
    PSHandleId vs_srv[PS_D3D11_MAX_SRV];
    PSHandleId ps_srv[PS_D3D11_MAX_SRV];
    uint32_t   vs_srv_mask;
    uint32_t   ps_srv_mask;
    PSHandleId vs_sampler[PS_D3D11_MAX_SAMPLER];
    PSHandleId ps_sampler[PS_D3D11_MAX_SAMPLER];

    PSHandleId vb[PS_D3D11_MAX_VB];
    uint32_t   vb_stride[PS_D3D11_MAX_VB];
    uint32_t   vb_offset[PS_D3D11_MAX_VB];

    PSHandleId ib;
    uint32_t   ib_format;
    uint32_t   ib_offset;

    uint32_t   rtv_count;
    PSHandleId rtv[PS_D3D11_MAX_RTV];
    PSHandleId dsv;

    uint32_t        vp_count;
    PSD3D11Viewport vp[8];
    uint32_t        scissor_count;
    PSD3D11Rect     scissor[8];
} PSD3D11PipelineState;

typedef struct PSD3D11DrawArgs {
    uint32_t indexed;
    uint32_t count;        // VertexCount or IndexCount
    uint32_t start;        // StartVertexLocation or StartIndexLocation
    int32_t  base_vertex;  // BaseVertexLocation (indexed)
    uint32_t instance_count;
    uint32_t start_instance;
} PSD3D11DrawArgs;

// Pluggable backend callbacks (implemented by MetalD3D11.m on iOS or a mock/recorder on Windows).
typedef struct PSD3D11Backend {
    void *user;
    int  (*create_buffer)(void *u, PSHandleId id, const PSD3D11BufferDesc *desc, const PSD3D11SubresourceData *init);
    int  (*create_tex1d)(void *u, PSHandleId id, const PSD3D11Tex1DDesc *desc, const PSD3D11SubresourceData *init);
    int  (*create_tex2d)(void *u, PSHandleId id, const PSD3D11Tex2DDesc *desc, const PSD3D11SubresourceData *init);
    int  (*create_tex3d)(void *u, PSHandleId id, const PSD3D11Tex3DDesc *desc, const PSD3D11SubresourceData *init);
    int  (*create_view)(void *u, PSHandleId id, PSObjKind kind, PSHandleId res_id, const PSD3D11ViewDesc *desc);
    int  (*reuse_shader)(void *u, PSHandleId id, PSObjKind kind, uint64_t h1, uint64_t h2);
    int  (*create_shader)(void *u, PSHandleId id, PSObjKind kind, const void *dxbc, size_t len,
                          const char *msl, size_t msl_len, const PSDxbcShaderInfo *info);
    int  (*create_input_layout)(void *u, PSHandleId id, const PSD3D11InputLayoutDesc *desc);
    int  (*create_blend_state)(void *u, PSHandleId id, const PSD3D11BlendDesc *desc);
    int  (*create_ds_state)(void *u, PSHandleId id, const PSD3D11DepthStencilDesc *desc);
    int  (*create_rs_state)(void *u, PSHandleId id, const PSD3D11RasterizerDesc *desc);
    int  (*create_sampler)(void *u, PSHandleId id, const PSD3D11SamplerDesc *desc);
    void (*destroy_object)(void *u, PSHandleId id, PSObjKind kind);

    int  (*update_subresource)(void *u, PSHandleId res_id, uint32_t subres, const PSD3D11Box *box,
                               const void *data, uint32_t row_pitch, uint32_t depth_pitch);
    int  (*map_resource)(void *u, PSHandleId res_id, uint32_t subres, uint32_t map_type,
                         PSD3D11MappedSubresource *out);
    void (*unmap_resource)(void *u, PSHandleId res_id, uint32_t subres);
    void (*copy_resource)(void *u, PSHandleId dst_id, PSHandleId src_id);
    void (*copy_subresource)(void *u, PSHandleId dst_id, uint32_t dst_sub, uint32_t dx, uint32_t dy, uint32_t dz,
                             PSHandleId src_id, uint32_t src_sub, const PSD3D11Box *src_box);
    void (*clear_rtv)(void *u, PSHandleId rtv_id, const float rgba[4]);
    void (*clear_dsv)(void *u, PSHandleId dsv_id, uint32_t flags, float depth, uint8_t stencil);
    void (*begin_query)(void *u, PSHandleId id, uint32_t query_type);
    void (*end_query)(void *u, PSHandleId id, uint32_t query_type);
    int  (*get_query_data)(void *u, PSHandleId id, uint32_t query_type, uint32_t flags, uint64_t *out_value);
    void (*draw)(void *u, const PSD3D11PipelineState *state, const PSD3D11DrawArgs *args);
    int  (*present)(void *u, PSHandleId sc_id, PSHandleId backbuf_id, uint32_t sync_interval, uint32_t flags);
    // Called after the guest's window procedure finishes rebuilding its targets.
    void (*display_changed)(void *u, int applied);
    void (*flush)(void *u);
} PSD3D11Backend;

typedef struct PSD3D11Object {
    PSObjKind  kind;
    uint32_t   refs;
    PSHandleId parent; // e.g. resource for views, device for swapchain/contexts
    union {
        PSD3D11BufferDesc       buf;
        PSD3D11Tex1DDesc        tex1d;
        PSD3D11Tex2DDesc        tex2d;
        PSD3D11Tex3DDesc        tex3d;
        PSD3D11ViewDesc         view;
        // Layouts, shader reflection, blend descs, and swapchains live outside
        // PSD3D11Object.u so the 65,536-entry handle table stays compact (~4.5 MiB).
        PSHandleId              next_free;
        uint16_t                blend_idx;
        uint16_t                swapchain_idx;
        PSD3D11DepthStencilDesc ds;
        PSD3D11RasterizerDesc   rs;
        PSD3D11SamplerDesc      sampler;
        struct {
            uint32_t query_type;
            uint32_t ready;
            uint64_t value;
        } query;
    } u;
    uint8_t mapped;
} PSD3D11Object;

typedef struct PSD3D11SwapChainState {
    PSDxgiSwapChainDesc desc;
    PSHandleId          backbuffers[PS_D3D11_MAX_BACKBUF];
} PSD3D11SwapChainState;

typedef struct PSD3D11Stats {
    uint32_t live_objects;
    uint32_t peak_objects;
    uint32_t allocation_failures;
    uint32_t queries_created;
    uint32_t queries_ended;
    uint32_t occlusion_ended;
    uint32_t queries_read;
    uint32_t missing_query_commands;
    uint32_t missing_query_polls;
    uint32_t total_created;
    uint32_t total_released;
    uint32_t buffers_created;
    uint32_t tex1d_created;
    uint32_t tex2d_created;
    uint32_t shaders_created;
    uint32_t draws;
    uint32_t clears;
    uint32_t updates;
    uint32_t maps;
    uint32_t presents;
    uint32_t resizes;
    uint32_t errors;
    uint32_t invalid_addrefs, invalid_releases, invalid_unmaps, shader_errors;
    // Serialized host dispatch time, split at each successful Metal submission.
    uint64_t dispatch_started_ticks, dispatch_ticks;
} PSD3D11Stats;

#ifdef __APPLE__
static inline uint64_t PSD3D11DispatchTicks(void) {
    extern uint64_t mach_continuous_time(void);
    return mach_continuous_time();
}

static inline double PSD3D11DispatchTickSeconds(void) {
    typedef struct { uint32_t numer, denom; } PSD3D11MachTimebase;
    extern int mach_timebase_info(PSD3D11MachTimebase *info);
    PSD3D11MachTimebase tb = {1, 1};
    if (mach_timebase_info(&tb) == 0 && tb.denom)
        return ((double)tb.numer / (double)tb.denom) * 1e-9;
    return (125.0 / 3.0) * 1e-9;
}
#endif

#define PS_D3D11_MAX_BLEND_STATES 512
#define PS_D3D11_MAX_SWAPCHAINS   4
#define PS_D3D11_MSL_SCRATCH_BYTES 32768

typedef struct PSD3D11Runtime {
    PSD3D11Backend        backend;
    PSD3D11Object         objects[PS_D3D11_MAX_OBJECTS];
    PSD3D11BlendDesc      blend_pool[PS_D3D11_MAX_BLEND_STATES];
    uint8_t               blend_used[PS_D3D11_MAX_BLEND_STATES];
    PSD3D11SwapChainState swapchain_pool[PS_D3D11_MAX_SWAPCHAINS];
    uint8_t               swapchain_used[PS_D3D11_MAX_SWAPCHAINS];
    PSHandleId           next_unused;
    PSHandleId           free_head;
    PSD3D11PipelineState immediate;
    PSD3D11Stats         stats;
    uint32_t             display_width;
    uint32_t             display_height;
    uint32_t             fixed_display; // one host-selected mode for the borderless guest
    uint32_t             display_request; // atomic WM_SIZE lParam, consumed by the window thread
    uint32_t             feature_level;
    uint32_t             creation_flags;
    PSHandleId           device_id;
    PSHandleId           imm_ctx_id;
    PSHandleId           adapter_id;
    char                 msl_scratch[PS_D3D11_MSL_SCRATCH_BYTES];
    char                 last_error[256];
} PSD3D11Runtime;

static inline int PSD3D11RequestDisplaySize(PSD3D11Runtime *rt, uint32_t width, uint32_t height) {
    if (!rt || !rt->fixed_display || width < 800 || height < 450 ||
        width > UINT16_MAX || height > UINT16_MAX) return 0;
    uint32_t empty = 0;
    return __atomic_compare_exchange_n(&rt->display_request, &empty, width | (height << 16),
                                       0, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
}

// ---- Initialization & Lifecycle ----
void PSD3D11Init(PSD3D11Runtime *rt, const PSD3D11Backend *backend, uint32_t display_w, uint32_t display_h);
void PSD3D11Shutdown(PSD3D11Runtime *rt);

// Standard IIDs (16-byte Windows GUID layout)
extern const uint8_t PS_IID_IDXGIFactory[16];
extern const uint8_t PS_IID_IDXGIDevice[16];
extern const uint8_t PS_IID_ID3D11Texture2D[16];

// ---- COM Common ----
uint32_t PSD3D11AddRef(PSD3D11Runtime *rt, PSHandleId id);
uint32_t PSD3D11Release(PSD3D11Runtime *rt, PSHandleId id);
uint32_t PSD3D11QueryInterface(PSD3D11Runtime *rt, PSHandleId id, const uint8_t iid[16], PSHandleId *out_id);
const PSD3D11Object *PSD3D11GetObject(const PSD3D11Runtime *rt, PSHandleId id);
const PSD3D11BlendDesc *PSD3D11GetBlendDesc(const PSD3D11Runtime *rt, PSHandleId id);
const PSDxgiSwapChainDesc *PSD3D11GetSwapChainDesc(const PSD3D11Runtime *rt, PSHandleId id);
const PSD3D11DepthStencilDesc *PSD3D11GetDSDesc(const PSD3D11Runtime *rt, PSHandleId id);
uint32_t PSD3D11GetDSVFlags(const PSD3D11Runtime *rt, PSHandleId dsv_id);
void PSD3D11RecordError(PSD3D11Runtime *rt);

// ---- Query Commands ----
uint32_t PSD3D11QueryDataSize(uint32_t query_type);
uint32_t PSD3D11CtxBeginQuery(PSD3D11Runtime *rt, PSHandleId id);
uint32_t PSD3D11CtxEndQuery(PSD3D11Runtime *rt, PSHandleId id, uint64_t timestamp_ns);
uint32_t PSD3D11CtxGetQueryData(PSD3D11Runtime *rt, PSHandleId id, uint32_t flags, uint64_t out_result[2], uint32_t *out_size);

// ---- DXGI 1.0 ----
uint32_t PSDxgiCreateFactory(PSD3D11Runtime *rt, const uint8_t iid[16], PSHandleId *out_factory);
uint32_t PSDxgiEnumAdapters(PSD3D11Runtime *rt, PSHandleId factory, uint32_t index, PSHandleId *out_adapter);
uint32_t PSDxgiEnumOutputs(PSD3D11Runtime *rt, PSHandleId adapter, uint32_t index, PSHandleId *out_output);
uint32_t PSDxgiGetDisplayModeList(PSD3D11Runtime *rt, PSHandleId output, uint32_t format, uint32_t flags,
                                  uint32_t *num_modes, PSDxgiModeDesc *modes);
uint32_t PSDxgiCreateSwapChain(PSD3D11Runtime *rt, PSHandleId factory, PSHandleId device,
                               const PSDxgiSwapChainDesc *desc, PSHandleId *out_sc);
uint32_t PSDxgiSwapChainGetBuffer(PSD3D11Runtime *rt, PSHandleId sc, uint32_t index,
                                  const uint8_t iid[16], PSHandleId *out_tex);
uint32_t PSDxgiSwapChainPresent(PSD3D11Runtime *rt, PSHandleId sc, uint32_t sync_interval, uint32_t flags);
uint32_t PSDxgiSwapChainResizeBuffers(PSD3D11Runtime *rt, PSHandleId sc, uint32_t buffer_count,
                                      uint32_t width, uint32_t height, uint32_t format, uint32_t flags);
uint32_t PSDxgiDeviceGetAdapter(PSD3D11Runtime *rt, PSHandleId dxgi_dev, PSHandleId *out_adapter);

// ---- D3D11.0 Device ----
uint32_t PSD3D11CreateDevice(PSD3D11Runtime *rt, PSHandleId adapter, uint32_t flags,
                             uint32_t *out_feature_level, PSHandleId *out_dev, PSHandleId *out_ctx);
uint32_t PSD3D11CreateBuffer(PSD3D11Runtime *rt, PSHandleId dev, const PSD3D11BufferDesc *desc,
                             const PSD3D11SubresourceData *init, PSHandleId *out_buf);
uint32_t PSD3D11CreateTexture1D(PSD3D11Runtime *rt, PSHandleId dev, const PSD3D11Tex1DDesc *desc,
                                const PSD3D11SubresourceData *init, PSHandleId *out_tex);
uint32_t PSD3D11CreateTexture2D(PSD3D11Runtime *rt, PSHandleId dev, const PSD3D11Tex2DDesc *desc,
                                const PSD3D11SubresourceData *init, PSHandleId *out_tex);
uint32_t PSD3D11CreateTexture3D(PSD3D11Runtime *rt, PSHandleId dev, const PSD3D11Tex3DDesc *desc,
                                const PSD3D11SubresourceData *init, PSHandleId *out_tex);
uint32_t PSD3D11CreateSRV(PSD3D11Runtime *rt, PSHandleId dev, PSHandleId res,
                          const PSD3D11ViewDesc *desc, PSHandleId *out_view);
uint32_t PSD3D11CreateRTV(PSD3D11Runtime *rt, PSHandleId dev, PSHandleId res,
                          const PSD3D11ViewDesc *desc, PSHandleId *out_view);
uint32_t PSD3D11CreateDSV(PSD3D11Runtime *rt, PSHandleId dev, PSHandleId res,
                          const PSD3D11ViewDesc *desc, PSHandleId *out_view);
uint32_t PSD3D11CreateVertexShader(PSD3D11Runtime *rt, PSHandleId dev, const void *dxbc, size_t len,
                                   PSHandleId *out_vs);
uint32_t PSD3D11CreatePixelShader(PSD3D11Runtime *rt, PSHandleId dev, const void *dxbc, size_t len,
                                  PSHandleId *out_ps);
uint32_t PSD3D11CreateInputLayout(PSD3D11Runtime *rt, PSHandleId dev, const PSD3D11InputLayoutDesc *desc,
                                  PSHandleId *out_layout);
uint32_t PSD3D11CreateBlendState(PSD3D11Runtime *rt, PSHandleId dev, const PSD3D11BlendDesc *desc, PSHandleId *out);
uint32_t PSD3D11CreateDepthStencilState(PSD3D11Runtime *rt, PSHandleId dev, const PSD3D11DepthStencilDesc *desc, PSHandleId *out);
uint32_t PSD3D11CreateRasterizerState(PSD3D11Runtime *rt, PSHandleId dev, const PSD3D11RasterizerDesc *desc, PSHandleId *out);
uint32_t PSD3D11CreateSamplerState(PSD3D11Runtime *rt, PSHandleId dev, const PSD3D11SamplerDesc *desc, PSHandleId *out);
uint32_t PSD3D11CreateQuery(PSD3D11Runtime *rt, PSHandleId dev, uint32_t query_type, PSHandleId *out_query);
uint32_t PSD3D11CheckFormatSupport(PSD3D11Runtime *rt, PSHandleId dev, uint32_t format, uint32_t *out_support);

// ---- D3D11.0 DeviceContext ----
void PSD3D11CtxVSSetShader(PSD3D11Runtime *rt, PSHandleId ctx, PSHandleId vs);
void PSD3D11CtxPSSetShader(PSD3D11Runtime *rt, PSHandleId ctx, PSHandleId ps);
void PSD3D11CtxVSSetConstantBuffers(PSD3D11Runtime *rt, PSHandleId ctx, uint32_t start, uint32_t count, const PSHandleId *cbs);
void PSD3D11CtxPSSetConstantBuffers(PSD3D11Runtime *rt, PSHandleId ctx, uint32_t start, uint32_t count, const PSHandleId *cbs);
void PSD3D11CtxVSSetShaderResources(PSD3D11Runtime *rt, PSHandleId ctx, uint32_t start, uint32_t count, const PSHandleId *srvs);
void PSD3D11CtxPSSetShaderResources(PSD3D11Runtime *rt, PSHandleId ctx, uint32_t start, uint32_t count, const PSHandleId *srvs);
void PSD3D11CtxVSSetSamplers(PSD3D11Runtime *rt, PSHandleId ctx, uint32_t start, uint32_t count, const PSHandleId *samps);
void PSD3D11CtxPSSetSamplers(PSD3D11Runtime *rt, PSHandleId ctx, uint32_t start, uint32_t count, const PSHandleId *samps);
void PSD3D11CtxIASetInputLayout(PSD3D11Runtime *rt, PSHandleId ctx, PSHandleId layout);
void PSD3D11CtxIASetVertexBuffers(PSD3D11Runtime *rt, PSHandleId ctx, uint32_t start, uint32_t count,
                                  const PSHandleId *vbs, const uint32_t *strides, const uint32_t *offsets);
void PSD3D11CtxIASetIndexBuffer(PSD3D11Runtime *rt, PSHandleId ctx, PSHandleId ib, uint32_t format, uint32_t offset);
void PSD3D11CtxIASetPrimitiveTopology(PSD3D11Runtime *rt, PSHandleId ctx, uint32_t topology);
void PSD3D11CtxOMSetRenderTargets(PSD3D11Runtime *rt, PSHandleId ctx, uint32_t count, const PSHandleId *rtvs, PSHandleId dsv);
void PSD3D11CtxOMSetBlendState(PSD3D11Runtime *rt, PSHandleId ctx, PSHandleId state, const float factor[4], uint32_t mask);
void PSD3D11CtxOMSetDepthStencilState(PSD3D11Runtime *rt, PSHandleId ctx, PSHandleId state, uint32_t ref);
void PSD3D11CtxRSSetState(PSD3D11Runtime *rt, PSHandleId ctx, PSHandleId state);
void PSD3D11CtxRSSetViewports(PSD3D11Runtime *rt, PSHandleId ctx, uint32_t count, const PSD3D11Viewport *vps);
void PSD3D11CtxRSSetScissorRects(PSD3D11Runtime *rt, PSHandleId ctx, uint32_t count, const PSD3D11Rect *rects);

uint32_t PSD3D11CtxUpdateSubresource(PSD3D11Runtime *rt, PSHandleId ctx, PSHandleId res, uint32_t subres,
                                     const PSD3D11Box *box, const void *data, uint32_t row_pitch, uint32_t depth_pitch);
uint32_t PSD3D11CtxMap(PSD3D11Runtime *rt, PSHandleId ctx, PSHandleId res, uint32_t subres,
                       uint32_t map_type, PSD3D11MappedSubresource *out);
void PSD3D11CtxUnmap(PSD3D11Runtime *rt, PSHandleId ctx, PSHandleId res, uint32_t subres);
void PSD3D11CtxCopyResource(PSD3D11Runtime *rt, PSHandleId ctx, PSHandleId dst, PSHandleId src);
void PSD3D11CtxCopySubresourceRegion(PSD3D11Runtime *rt, PSHandleId ctx, PSHandleId dst, uint32_t dst_sub,
                                     uint32_t dx, uint32_t dy, uint32_t dz, PSHandleId src, uint32_t src_sub,
                                     const PSD3D11Box *src_box);
void PSD3D11CtxClearRTV(PSD3D11Runtime *rt, PSHandleId ctx, PSHandleId rtv, const float rgba[4]);
void PSD3D11CtxClearDSV(PSD3D11Runtime *rt, PSHandleId ctx, PSHandleId dsv, uint32_t flags, float depth, uint8_t stencil);
void PSD3D11CtxDraw(PSD3D11Runtime *rt, PSHandleId ctx, uint32_t vertex_count, uint32_t start_vertex);
void PSD3D11CtxDrawIndexed(PSD3D11Runtime *rt, PSHandleId ctx, uint32_t index_count, uint32_t start_index, int32_t base_vertex);
void PSD3D11CtxDrawInstanced(PSD3D11Runtime *rt, PSHandleId ctx, uint32_t vtx_per_inst, uint32_t inst_count,
                             uint32_t start_vtx, uint32_t start_inst);
void PSD3D11CtxDrawIndexedInstanced(PSD3D11Runtime *rt, PSHandleId ctx, uint32_t idx_per_inst, uint32_t inst_count,
                                    uint32_t start_idx, int32_t base_vtx, uint32_t start_inst);
void PSD3D11CtxClearState(PSD3D11Runtime *rt, PSHandleId ctx);
void PSD3D11CtxFlush(PSD3D11Runtime *rt, PSHandleId ctx);

#ifdef __cplusplus
}
#endif

#endif
