// D3D11 resource creation, blit uploads, map/unmap, clear folding, queries, copy, and draw callbacks.
#import "MetalD3D11Private.h"

// ---- Format, Texture Usage & Subresource Helpers ----
static NSUInteger dxgiToMetalFormat(uint32_t fmt, BOOL supportsBC) {
    switch (fmt) {
        case PS_FMT_R8G8B8A8_UNORM:
        case PS_FMT_R8G8B8A8_TYPELESS:    return MTLPixelFormatRGBA8Unorm;
        case PS_FMT_R8G8B8A8_UNORM_SRGB:  return MTLPixelFormatRGBA8Unorm_sRGB;
        case PS_FMT_B8G8R8A8_UNORM:       return MTLPixelFormatBGRA8Unorm;
        case PS_FMT_B8G8R8A8_UNORM_SRGB:  return MTLPixelFormatBGRA8Unorm_sRGB;
        case PS_FMT_R11G11B10_FLOAT:      return MTLPixelFormatRG11B10Float;
        case PS_FMT_R16G16B16A16_FLOAT:   return MTLPixelFormatRGBA16Float;
        case PS_FMT_R16G16B16A16_UNORM:   return MTLPixelFormatRGBA16Unorm;
        case PS_FMT_R10G10B10A2_UNORM:    return MTLPixelFormatRGB10A2Unorm;
        case PS_FMT_R32_FLOAT:
        case PS_FMT_R32_TYPELESS:         return MTLPixelFormatR32Float;
        case PS_FMT_D32_FLOAT:            return MTLPixelFormatDepth32Float;
        // Apple Silicon has no D24S8: promote R24G8_TYPELESS / D24_UNORM_S8_UINT to Depth32Float_Stencil8.
        case PS_FMT_R24G8_TYPELESS:
        case PS_FMT_D24_UNORM_S8_UINT:
        case PS_FMT_R24_UNORM_X8_TYPELESS: return MTLPixelFormatDepth32Float_Stencil8;
        case PS_FMT_R16_TYPELESS:
        case PS_FMT_D16_UNORM:            return MTLPixelFormatDepth16Unorm;
        case PS_FMT_R16_UNORM:            return MTLPixelFormatR16Unorm;
        case PS_FMT_R16_FLOAT:            return MTLPixelFormatR16Float;
        case PS_FMT_R16G16_UNORM:         return MTLPixelFormatRG16Unorm;
        case PS_FMT_R16G16_FLOAT:         return MTLPixelFormatRG16Float;
        case PS_FMT_R8_UNORM:             return MTLPixelFormatR8Unorm;
        case PS_FMT_A8_UNORM:             return MTLPixelFormatA8Unorm;
        case PS_FMT_R32G32B32A32_FLOAT:   return MTLPixelFormatRGBA32Float;
        case PS_FMT_BC1_UNORM:
        case PS_FMT_BC1_TYPELESS:         return supportsBC ? MTLPixelFormatBC1_RGBA : MTLPixelFormatRGBA8Unorm;
        case PS_FMT_BC1_UNORM_SRGB:       return supportsBC ? MTLPixelFormatBC1_RGBA_sRGB : MTLPixelFormatRGBA8Unorm_sRGB;
        case PS_FMT_BC2_UNORM:
        case PS_FMT_BC2_TYPELESS:         return supportsBC ? MTLPixelFormatBC2_RGBA : MTLPixelFormatRGBA8Unorm;
        case PS_FMT_BC2_UNORM_SRGB:       return supportsBC ? MTLPixelFormatBC2_RGBA_sRGB : MTLPixelFormatRGBA8Unorm_sRGB;
        case PS_FMT_BC3_UNORM:
        case PS_FMT_BC3_TYPELESS:         return supportsBC ? MTLPixelFormatBC3_RGBA : MTLPixelFormatRGBA8Unorm;
        case PS_FMT_BC3_UNORM_SRGB:       return supportsBC ? MTLPixelFormatBC3_RGBA_sRGB : MTLPixelFormatRGBA8Unorm_sRGB;
        default:                          return MTLPixelFormatRGBA8Unorm;
    }
}

static NSUInteger d3dAddressToMetal(uint32_t a) {
    switch (a) {
        case 1: return MTLSamplerAddressModeRepeat;
        case 2: return MTLSamplerAddressModeMirrorRepeat;
        case 3: return MTLSamplerAddressModeClampToEdge;
        case 4: return MTLSamplerAddressModeClampToBorderColor;
        default: return MTLSamplerAddressModeClampToEdge;
    }
}

typedef struct {
    unsigned level, slice, w, h, d;
} PSSubresInfo;

static inline BOOL decodeSubres(id<MTLTexture> t, uint32_t subres, PSSubresInfo *out) {
    unsigned mips = (unsigned)t.mipmapLevelCount;
    if (!mips) mips = 1;
    unsigned level = subres % mips;
    unsigned slice = subres / mips;
    unsigned slices = (unsigned)(t.textureType == MTLTextureTypeCube ? 6 : t.arrayLength);
    if (slice >= slices) return 0;
    unsigned w = (unsigned)(t.width >> level);
    unsigned h = (unsigned)(t.height >> level);
    unsigned d = (unsigned)(t.depth >> level);
    *out = (PSSubresInfo){level, slice, w ? w : 1u, h ? h : 1u, d ? d : 1u};
    return 1;
}

static inline void textureRowLayout(uint32_t dxgiFmt, unsigned bcDecode, unsigned w, unsigned h,
                                    uint32_t *bprOut, uint32_t *rowsOut) {
    if (bcDecode) {
        *bprOut = w * 4u;
        *rowsOut = h;
    } else if (ps_is_bc_format(dxgiFmt)) {
        uint32_t blk = (dxgiFmt <= 72) ? 8u : 16u;
        *bprOut = ((w + 3u) / 4u) * blk;
        *rowsOut = (h + 3u) / 4u;
    } else {
        *bprOut = w * dxgiBytesPerPixel(dxgiFmt);
        *rowsOut = h;
    }
}

static NSUInteger d3dBindToMetalUsage(uint32_t bind) {
    NSUInteger u = 0;
    if (bind & PS_D3D_BIND_SRV) u |= MTLTextureUsageShaderRead;
    if (bind & (PS_D3D_BIND_RTV | PS_D3D_BIND_DSV)) u |= MTLTextureUsageRenderTarget;
    if (!u) u = MTLTextureUsageShaderRead;
    return u;
}

// Only request PixelFormatView when D3D can legally reinterpret the pixel format
// (typeless color formats). Leaving it off for concrete and depth formats lets
// Apple Silicon enable lossless texture and framebuffer compression.
static BOOL needsFormatView(uint32_t fmt, BOOL isDepth) {
    switch (fmt) {
        case PS_FMT_R8G8B8A8_TYPELESS:
        case PS_FMT_BC1_TYPELESS:
        case PS_FMT_BC2_TYPELESS:
        case PS_FMT_BC3_TYPELESS:
            return 1;
        case PS_FMT_R32_TYPELESS:
            return !isDepth;
        default:
            return 0;
    }
}

static inline NSUInteger d3dTexUsage(uint32_t bind, uint32_t dxgiFmt, BOOL isDepth, BOOL isCube) {
    return d3dBindToMetalUsage(bind) |
           ((needsFormatView(dxgiFmt, isDepth) || isCube) ? MTLTextureUsagePixelFormatView : 0u);
}

static inline BOOL isCpuAccessibleTex(uint32_t usage, uint32_t cpuAccess) {
    return cpuAccess != 0 || usage == PS_D3D_USAGE_STAGING || usage == PS_D3D_USAGE_DYNAMIC;
}

static void bindTextureSlot(PSMetalD3D11 *self, PSHandleId hid, id<MTLTexture> tex,
                            NSUInteger fmt, uint32_t dxgiFmt, unsigned bc, BOOL isPrivate) {
    PSMetalD3D11Slot *s = ps_metal_alloc_slot(self, hid);
    s->texture = tex;
    s->pixelFormat = fmt;
    s->dxgiFormat = dxgiFmt;
    s->bc = bc;
    s->isPrivate = isPrivate;
}

static id<MTLTexture> dummyForSrv(PSMetalD3D11 *self, const PSDxbcShaderInfo *info,
                                  unsigned slot, uint64_t *stampOut) {
    if ((info->depth_srv_mask | info->ld_srv_mask) & (1u << slot)) {
        *stampOut = 1u;
        return nil;
    }
    unsigned idx = 2u;
    switch (info->srv_dim[slot]) {
        case PS_DXBC_DIM_TEXTURE1D:      idx = 0u; break;
        case PS_DXBC_DIM_TEXTURE1DARRAY: idx = 1u; break;
        case PS_DXBC_DIM_TEXTURE2D:      idx = 2u; break;
        case PS_DXBC_DIM_TEXTURE2DARRAY: idx = 3u; break;
        case PS_DXBC_DIM_TEXTURECUBE:    idx = 4u; break;
        case PS_DXBC_DIM_TEXTURE3D:      idx = 5u; break;
        default: break;
    }
    *stampOut = 2u + idx;
    return self->_dummyTex[idx];
}

static void drainClearsSubset(PSMetalD3D11 *self, PSMetalClears *clear);

void ps_metal_drain_resource_clears(PSMetalD3D11 *self, const PSHandleId *resources, unsigned count) {
    if (!PSMetalHasPendingClears(&self->_clears)) return;
    PSMetalClearConflicts ctx = {&self->_rt, NULL, resources, count};
    PSMetalClears hit;
    if (PSMetalPartitionClears(&self->_clears, PSMetalMatchConflict, &ctx, &hit))
        drainClearsSubset(self, &hit);
}

// ---- Resource Creation & Destruction ----
static int bkCreateBuffer(void *u, PSHandleId hid, const PSD3D11BufferDesc *desc, const PSD3D11SubresourceData *init) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    double start = CACurrentMediaTime();
    BOOL inlineConst = PSInlineConstants(desc) != 0;
    if (inlineConst) {
        NSMutableData *shadow = [NSMutableData dataWithLength:desc->ByteWidth];
        if (!shadow) return 0;
        if (init && init->pSysMem)
            __builtin_memcpy(shadow.mutableBytes, init->pSysMem, desc->ByteWidth);
        PSMetalD3D11Slot *s = ps_metal_alloc_slot(self, hid);
        s->cbData = shadow;
        s->constantBytes = shadow.mutableBytes;
        s->byteWidth = desc->ByteWidth;
        ++self->_work.newBuffers;
        self->_work.creation += CACurrentMediaTime() - start;
        return 1;
    }
    id<MTLBuffer> buf = nil;
    if (desc->ByteWidth && desc->ByteWidth <= PS_BUF_SINGLE_MAX) {
        buf = ps_metal_acquire_buffer(self, desc->ByteWidth);
        if (buf && init && init->pSysMem)
            __builtin_memcpy([buf contents], init->pSysMem, desc->ByteWidth);
    } else {
        buf = (init && init->pSysMem)
            ? [self->_device newBufferWithBytes:init->pSysMem length:desc->ByteWidth options:MTLResourceStorageModeShared]
            : [self->_device newBufferWithLength:desc->ByteWidth options:MTLResourceStorageModeShared];
    }
    if (!buf) return 0;
    PSMetalD3D11Slot *s = ps_metal_alloc_slot(self, hid);
    s->buffer = buf;
    s->byteWidth = desc->ByteWidth;
    ++self->_work.newBuffers;
    self->_work.creation += CACurrentMediaTime() - start;
    return 1;
}

static int bkCreateTex1D(void *u, PSHandleId hid, const PSD3D11Tex1DDesc *desc, const PSD3D11SubresourceData *init) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    NSUInteger fmt = dxgiToMetalFormat(desc->Format, self->_supportsBC);
    NSUInteger type = (desc->ArraySize > 1) ? MTLTextureType1DArray : MTLTextureType1D;
    uint32_t slices = desc->ArraySize ? desc->ArraySize : 1u;
    id<MTLTexture> tex = ps_metal_create_texture(self->_device, type, fmt, desc->Width, 1, 1, 1, slices,
                                                 MTLStorageModeShared, d3dTexUsage(desc->BindFlags, desc->Format, 0, 0));
    if (!tex) return 0;
    if (init && init->pSysMem) {
        MTLRegion r = {{0, 0, 0}, {desc->Width, 1, 1}};
        for (uint32_t a = 0; a < desc->ArraySize; ++a) {
            [(id<MTLTexture>)tex replaceRegion:r mipmapLevel:0 slice:a
                                            withBytes:init[a].pSysMem bytesPerRow:0 bytesPerImage:0];
        }
    }
    bindTextureSlot(self, hid, tex, fmt, desc->Format, 0, 0);
    return 1;
}

static int upload2D(id<MTLTexture> tex, unsigned bc, MTLRegion region, unsigned mip, unsigned slice,
                    const void *bytes, unsigned pitch) {
    @autoreleasepool {
        NSMutableData *decoded = nil;
        if (bc) {
            unsigned w = (unsigned)region.size.width, h = (unsigned)region.size.height;
            if (!w || !h || w > 16384 || h > 16384) return 0;
            decoded = [NSMutableData dataWithLength:(NSUInteger)w * h * 4];
            if (!PSDecodeBC(bc, bytes, pitch, w, h, decoded.mutableBytes)) return 0;
            bytes = decoded.mutableBytes;
            pitch = w * 4;
        }
        [(id<MTLTexture>)tex replaceRegion:region mipmapLevel:mip slice:slice
                                     withBytes:bytes bytesPerRow:pitch bytesPerImage:0];
        return 1;
    }
}

static int stageTexToBlit(PSMetalD3D11 *self, id<MTLBlitCommandEncoder> enc, id<MTLTexture> tex,
                          uint32_t dxgiFmt, unsigned bc, MTLRegion region, unsigned mip, unsigned slice,
                          const void *bytes, unsigned row_pitch, unsigned depth_pitch, BOOL forUpload) {
    unsigned w = (unsigned)region.size.width;
    unsigned h = (unsigned)region.size.height;
    unsigned d = (unsigned)region.size.depth;
    unsigned maxDim = (tex.textureType == MTLTextureType3D) ? 4096u : 16384u;
    if (!w || !h || !d || w > maxDim || h > maxDim || d > maxDim) return 0;
    uint32_t bpr = 0, rows = 0;
    textureRowLayout(dxgiFmt, bc, w, h, &bpr, &rows);
    uint64_t bpi64 = (uint64_t)bpr * (uint64_t)rows;
    uint64_t total64 = bpi64 * (uint64_t)d;
    if (!total64 || total64 > (64u << 20)) return 0;
    uint32_t bpi = (uint32_t)bpi64;
    uint32_t total = (uint32_t)total64;
    uint32_t stageOff = 0;
    uint8_t *dst;
    id<MTLBuffer> staging = ps_metal_alloc_texture_stage(self, total, forUpload, &stageOff, &dst);
    if (!staging) return 0;
    if (bc) {
        if (!PSDecodeBC(bc, bytes, row_pitch, w, h, dst)) return 0;
    } else {
        uint32_t src_bpr = row_pitch ? row_pitch : bpr;
        uint32_t src_bpi = depth_pitch ? depth_pitch : src_bpr * rows;
        if (src_bpr == bpr && (d == 1 || src_bpi == bpi)) {
            __builtin_memcpy(dst, bytes, total);
        } else {
            const uint8_t *src = (const uint8_t *)bytes;
            uint32_t copy_w = src_bpr < bpr ? src_bpr : bpr;
            for (uint32_t z = 0; z < d; ++z) {
                const uint8_t *sz = src + (size_t)z * src_bpi;
                uint8_t *dz = dst + (size_t)z * bpi;
                for (uint32_t r = 0; r < rows; ++r)
                    __builtin_memcpy(dz + (size_t)r * bpr, sz + (size_t)r * src_bpr, copy_w);
            }
        }
    }
    [enc copyFromBuffer:staging sourceOffset:stageOff sourceBytesPerRow:bpr sourceBytesPerImage:bpi
             sourceSize:region.size toTexture:tex destinationSlice:slice destinationLevel:mip
      destinationOrigin:region.origin];
    if (forUpload) self->_uploadBytes += total;
    return 1;
}

static int bkCreateTex2D(void *u, PSHandleId hid, const PSD3D11Tex2DDesc *desc, const PSD3D11SubresourceData *init) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    double start = CACurrentMediaTime();
    NSUInteger fmt = dxgiToMetalFormat(desc->Format, self->_supportsBC);
    unsigned bc = !self->_supportsBC && ps_is_bc_format(desc->Format) ? 1 + (desc->Format - 70) / 3 : 0;
    if (desc->Format == PS_FMT_R32_TYPELESS && (desc->BindFlags & PS_D3D_BIND_DSV)) fmt = MTLPixelFormatDepth32Float;
    if (desc->SampleCount > 1 || ((desc->MiscFlags & PS_D3D_MISC_CUBE) && desc->ArraySize != 6)) return 0;
    BOOL isDepth = (desc->BindFlags & PS_D3D_BIND_DSV) != 0 || isDepthPixelFormat(fmt);
    BOOL isCube = (desc->MiscFlags & PS_D3D_MISC_CUBE) != 0;
    NSUInteger type = isCube ? MTLTextureTypeCube : (desc->ArraySize > 1 ? MTLTextureType2DArray : MTLTextureType2D);
    uint32_t mips = desc->MipLevels ? desc->MipLevels : 1u;
    uint32_t slices = desc->ArraySize ? desc->ArraySize : 1u;
    uint32_t arrayLen = isCube ? (desc->ArraySize / 6u) : slices;
    // Keep all non-CPU-accessible DEFAULT/IMMUTABLE textures in MTLStorageModePrivate
    // so Apple Silicon enables lossless compression and optimal tiled layout.
    BOOL isPrivate = isDepth || !isCpuAccessibleTex(desc->Usage, desc->CPUAccessFlags);
    id<MTLTexture> tex = ps_metal_create_texture(
        self->_device, type, fmt, desc->Width, desc->Height, 1, mips, arrayLen,
        isPrivate ? MTLStorageModePrivate : MTLStorageModeShared,
        d3dTexUsage(desc->BindFlags, desc->Format, isDepth, isCube));
    if (!tex) return 0;
    if (init && init->pSysMem) {
        id<MTLBlitCommandEncoder> enc = isPrivate ? ps_metal_upload_blit_encoder(self) : nil;
        if (!isPrivate || enc) {
            for (uint32_t a = 0; a < slices; ++a) {
                for (uint32_t m = 0; m < mips; ++m) {
                    uint32_t mw = desc->Width >> m; if (!mw) mw = 1;
                    uint32_t mh = desc->Height >> m; if (!mh) mh = 1;
                    const PSD3D11SubresourceData *sd = &init[a * mips + m];
                    if (!sd->pSysMem) continue;
                    MTLRegion r = {{0, 0, 0}, {mw, mh, 1}};
                    int ok = isPrivate
                        ? stageTexToBlit(self, enc, tex, desc->Format, bc, r, m, a, sd->pSysMem, sd->SysMemPitch, 0, 1)
                        : upload2D(tex, bc, r, m, a, sd->pSysMem, sd->SysMemPitch);
                    if (!ok) return 0;
                }
            }
            if (isPrivate && self->_uploadBytes >= PS_STAGE_FLUSH_BYTES) ps_metal_commit_upload_batch(self);
        }
    }
    bindTextureSlot(self, hid, tex, fmt, desc->Format, bc, isPrivate);
    ++self->_work.textures;
    self->_work.creation += CACurrentMediaTime() - start;
    return 1;
}

static int bkCreateTex3D(void *u, PSHandleId hid, const PSD3D11Tex3DDesc *desc, const PSD3D11SubresourceData *init) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    NSUInteger fmt = dxgiToMetalFormat(desc->Format, self->_supportsBC);
    BOOL isPrivate = !isCpuAccessibleTex(desc->Usage, desc->CPUAccessFlags) &&
                     (self->_supportsBC || !ps_is_bc_format(desc->Format));
    uint32_t mips = desc->MipLevels ? desc->MipLevels : 1u;
    id<MTLTexture> tex = ps_metal_create_texture(
        self->_device, MTLTextureType3D, fmt, desc->Width, desc->Height, desc->Depth, mips, 1,
        isPrivate ? MTLStorageModePrivate : MTLStorageModeShared,
        d3dTexUsage(desc->BindFlags, desc->Format, 0, 0));
    if (!tex) return 0;
    if (init && init->pSysMem) {
        id<MTLBlitCommandEncoder> enc = isPrivate ? ps_metal_upload_blit_encoder(self) : nil;
        if (!isPrivate || enc) {
            for (unsigned m = 0; m < mips; ++m) {
                unsigned w = desc->Width >> m, h = desc->Height >> m, d = desc->Depth >> m;
                MTLRegion r = {{0, 0, 0}, {w ? w : 1, h ? h : 1, d ? d : 1}};
                if (!init[m].pSysMem) return 0;
                if (isPrivate) {
                    if (!stageTexToBlit(self, enc, tex, desc->Format, 0, r, m, 0, init[m].pSysMem,
                                        init[m].SysMemPitch, init[m].SysMemSlicePitch, 1))
                        return 0;
                } else {
                    [(id<MTLTexture>)tex replaceRegion:r mipmapLevel:m slice:0
                        withBytes:init[m].pSysMem bytesPerRow:init[m].SysMemPitch bytesPerImage:init[m].SysMemSlicePitch];
                }
            }
            if (isPrivate && self->_uploadBytes >= PS_STAGE_FLUSH_BYTES) ps_metal_commit_upload_batch(self);
        }
    }
    bindTextureSlot(self, hid, tex, fmt, desc->Format, 0, isPrivate);
    return 1;
}

static int bkCreateView(void *u, PSHandleId hid, PSObjKind kind, PSHandleId res_id, const PSD3D11ViewDesc *desc) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    PSMetalD3D11Slot *rs = slotOf(self, res_id);
    if (!rs || !rs->texture) return 0;
    id<MTLTexture> tex = (id)rs->texture;
    NSUInteger fmt = desc->Format ? dxgiToMetalFormat(desc->Format, self->_supportsBC) : rs->pixelFormat;
    if (isDepthPixelFormat(rs->pixelFormat)) fmt = rs->pixelFormat;
    NSUInteger type = tex.textureType, slices = type == MTLTextureTypeCube ? 6 : tex.arrayLength;
    NSUInteger level = desc->FirstMip, levels = (kind == PS_OBJ_SRV) ? desc->MipCount : 1;
    if (level >= tex.mipmapLevelCount) return 0;
    if (!levels || levels == 0xffffffffu) levels = tex.mipmapLevelCount - level;
    NSUInteger first = 0, count = slices;
    if (desc->ViewDimension == 5 || desc->ViewDimension == 3) {
        first = desc->FirstSlice;
        count = desc->SliceCount;
        if (!count || count == 0xffffffffu) count = slices - first;
        if (type == MTLTextureTypeCube) type = MTLTextureType2DArray;
    }
    if (first >= slices || count > slices - first || levels > tex.mipmapLevelCount - level) return 0;
    id<MTLTexture> view = tex;
    if (fmt != rs->pixelFormat || level || levels != tex.mipmapLevelCount || count != slices || type != tex.textureType)
        view = [tex newTextureViewWithPixelFormat:fmt textureType:type levels:(NSRange){level, levels} slices:(NSRange){first, count}];
    if (!view) return 0;
    PSMetalD3D11Slot *s = ps_metal_alloc_slot(self, hid);
    s->texture = view;
    s->pixelFormat = fmt;
    s->isPrivate = rs->isPrivate;
    s->parentRes = res_id;
    return 1;
}

static int bkCreateInputLayout(void *u, PSHandleId hid, const PSD3D11InputLayoutDesc *desc) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    uint32_t cid = PSLayoutIntern(&self->_canonLayouts, desc);
    if (!cid) return 0;
    PSMetalD3D11Slot *s = ps_metal_alloc_slot(self, hid);
    s->canonId = cid;
    return 1;
}

static int bkCreateBlendState(void *u, PSHandleId hid, const PSD3D11BlendDesc *desc) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    PSMetalD3D11Slot *s = ps_metal_alloc_slot(self, hid);
    s->canonId = PSBlendIntern(&self->_canonBlends, desc);
    return 1;
}

static int bkCreateDSState(void *u, PSHandleId hid, const PSD3D11DepthStencilDesc *desc) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    id<MTLDepthStencilState> st = ps_metal_make_depth_state(self, *desc, 0);
    if (!st) return 0;
    PSMetalD3D11Slot *s = ps_metal_alloc_slot(self, hid);
    s->dsState[0] = st;
    return 1;
}

static int bkCreateRSState(void *u, PSHandleId hid, const PSD3D11RasterizerDesc *desc) {
    (void)desc;
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    ps_metal_alloc_slot(self, hid);
    return 1;
}

static int bkCreateSampler(void *u, PSHandleId hid, const PSD3D11SamplerDesc *desc) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
    BOOL linearMin = (desc->Filter & 0x10u) != 0;
    BOOL linearMag = (desc->Filter & 0x04u) != 0;
    BOOL linearMip = (desc->Filter & 0x01u) != 0;
    sd.minFilter = linearMin ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
    sd.magFilter = linearMag ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
    sd.mipFilter = linearMip ? MTLSamplerMipFilterLinear : MTLSamplerMipFilterNearest;
    unsigned anisotropy = (desc->Filter & 0x40u) ? desc->MaxAnisotropy : 1;
    // Cap anisotropic filtering at 4x to cut mobile texture-unit bandwidth and power.
    sd.maxAnisotropy = anisotropy > 4 ? 4 : anisotropy ? anisotropy : 1;
    sd.sAddressMode = d3dAddressToMetal(desc->AddressU);
    sd.tAddressMode = d3dAddressToMetal(desc->AddressV);
    sd.rAddressMode = d3dAddressToMetal(desc->AddressW);
    sd.lodMinClamp = desc->MinLOD > 0 ? desc->MinLOD : 0;
    sd.lodMaxClamp = desc->MaxLOD > sd.lodMinClamp ? desc->MaxLOD : sd.lodMinClamp;
    if ((desc->Filter & 0x180u) == 0x80u) {
        sd.compareFunction = d3dCompareToMetal(desc->ComparisonFunc);
    }
    id<MTLSamplerState> samp = [(id<MTLDevice>)self->_device newSamplerStateWithDescriptor:sd];
    if (!samp) return 0;
    PSMetalD3D11Slot *s = ps_metal_alloc_slot(self, hid);
    s->sampler = samp;
    return 1;
}

static void bkDestroyObject(void *u, PSHandleId hid, PSObjKind kind) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    if (kind == PS_OBJ_TEX2D) observeColor(self, slotOf(self, hid), PS_USE_RELEASE);
    if (self->_gammaTarget == hid) self->_gammaTarget = 0;
    if (kind == PS_OBJ_QUERY && self->_activeOcclusion == hid) {
        if (self->_render)
            [self->_render setVisibilityResultMode:MTLVisibilityResultModeDisabled offset:0];
        self->_activeOcclusion = 0;
    }
    // View handles can be recycled immediately after the final Release.
    if (kind == PS_OBJ_RTV || kind == PS_OBJ_DSV) {
        if (self->_targets.dsv == hid || PSMetalHasColor(&self->_targets, hid))
            ps_metal_end_pass(self, PS_PASS_RELEASE);
        if (PSMetalClearDepth(&self->_clears, hid) || PSMetalClearColor(&self->_clears, hid)) {
            PSHandleId resource = PSMetalViewResource(&self->_rt, hid);
            ps_metal_drain_resource_clears(self, &resource, 1);
        }
    }
    if (kind == PS_OBJ_BUFFER && hid > 0 && hid < PS_D3D11_MAX_OBJECTS) {
        PSMetalD3D11Slot *s = self->_slots[hid];
        uint32_t bw = s ? s->byteWidth : bufByteWidth(self, hid);
        if (s && s->buffer && !s->constantBytes && bw <= PS_BUF_SINGLE_MAX)
            ps_metal_retire_buffer(self, s->buffer, bw);
    }
    if (hid > 0 && hid < PS_D3D11_MAX_OBJECTS) self->_slots[hid] = nil;
}

// ---- Uploads, Map/Unmap & Copies ----
static int uploadTextureAsync(PSMetalD3D11 *self, PSHandleId res_id, __unsafe_unretained PSMetalD3D11Slot *s,
                              id<MTLTexture> t, MTLRegion region, unsigned mip, unsigned slice,
                              const void *bytes, unsigned row_pitch, unsigned depth_pitch) {
    uint32_t dxgiFmt = resDxgiFormat(self, res_id);
    NSUInteger tt = t.textureType;
    if (tt == MTLTextureType3D && s->bc) return -1;
    ps_metal_drain_resource_clears(self, &res_id, 1);
    // If this texture has not been read or attached yet in the current command buffer,
    // stage onto _uploadBatch (committed strictly before _batch) without breaking _render!
    BOOL canPrepend = (tt != MTLTextureType1D && tt != MTLTextureType1DArray) &&
                      (!self->_batch || s->lastReadBatchSeq != self->_batchSeq) &&
                      !(self->_render && PSMetalTargetsUseResource(&self->_rt, &self->_targets, res_id));
    if (canPrepend) {
        id<MTLBlitCommandEncoder> uenc = ps_metal_upload_blit_encoder(self);
        if (uenc) {
            int ok = stageTexToBlit(self, uenc, t, dxgiFmt, (tt == MTLTextureType3D) ? 0u : s->bc,
                                    region, mip, (tt == MTLTextureType3D) ? 0u : slice,
                                    bytes, row_pitch, depth_pitch, 1);
            if (ok && self->_uploadBytes >= PS_STAGE_FLUSH_BYTES) ps_metal_commit_upload_batch(self);
            return ok;
        }
    }
    id<MTLBlitCommandEncoder> enc = ps_metal_blit_encoder(self);
    if (!enc) return s->isPrivate ? 0 : -1;
    if (tt == MTLTextureType1D || tt == MTLTextureType1DArray) {
        unsigned w = (unsigned)region.size.width;
        if (!w || w > 16384) return 0;
        uint64_t total64 = (uint64_t)w * dxgiBytesPerPixel(dxgiFmt);
        if (!total64 || total64 > (64u << 20)) return s->isPrivate ? 0 : -1;
        uint32_t total = (uint32_t)total64;
        id<MTLBuffer> staging = ps_metal_acquire_buffer(self, total);
        if (!staging) return s->isPrivate ? 0 : -1;
        __builtin_memcpy([staging contents], bytes, total);
        [enc copyFromBuffer:staging sourceOffset:0 sourceBytesPerRow:0 sourceBytesPerImage:0
                 sourceSize:region.size toTexture:t destinationSlice:slice destinationLevel:mip
          destinationOrigin:region.origin];
        ps_metal_retire_buffer(self, staging, total);
        return 1;
    }
    return stageTexToBlit(self, enc, t, dxgiFmt, (tt == MTLTextureType3D) ? 0u : s->bc,
                          region, mip, (tt == MTLTextureType3D) ? 0u : slice,
                          bytes, row_pitch, depth_pitch, 0);
}

static int uploadTextureSubres(PSMetalD3D11 *self, PSHandleId res_id, __unsafe_unretained PSMetalD3D11Slot *s,
                               id<MTLTexture> t, MTLRegion r, unsigned mip, unsigned slice,
                               const void *data, uint32_t row_pitch, uint32_t depth_pitch) {
    int async = uploadTextureAsync(self, res_id, s, t, r, mip, slice, data, row_pitch, depth_pitch);
    if (async >= 0) return async;
    ps_metal_finish_batch(self, 1);
    NSUInteger tt = t.textureType;
    if (tt == MTLTextureType1D || tt == MTLTextureType1DArray) {
        [t replaceRegion:r mipmapLevel:mip slice:slice withBytes:data bytesPerRow:0 bytesPerImage:0];
        return 1;
    }
    if (tt == MTLTextureType3D) {
        [t replaceRegion:r mipmapLevel:mip slice:0 withBytes:data bytesPerRow:row_pitch bytesPerImage:depth_pitch];
        return 1;
    }
    return upload2D(t, s->bc, r, mip, slice, data, row_pitch);
}

// The game session owns the renderer until guest workers exit. Synchronous
// updates and draws borrow it under the D3D lock. Completion blocks keep
// their own strong references to work that outlives the callback.
static int bkUpdateSubresource(void *u, PSHandleId res_id, uint32_t subres, const PSD3D11Box *box,
                               const void *data, uint32_t row_pitch, uint32_t depth_pitch) {
    __unsafe_unretained PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    __unsafe_unretained PSMetalD3D11Slot *s = slotOf(self, res_id);
    if (!s || !data) return 0;
    if (s->constantBytes || s->buffer) {
        uint32_t bw = s->byteWidth ? s->byteWidth : bufByteWidth(self, res_id);
        uint32_t off = box ? box->left : 0;
        uint32_t len = box ? (box->right - box->left) : bw;
        if (off > bw || len > bw - off) return 0;
        if (s->constantBytes) {
            uint8_t *dst = (uint8_t *)s->constantBytes + off;
            if (!ps_update_bytes(dst, data, len)) {
                ++self->_work.unchanged;
                self->_work.unchangedBytes += len;
                return 1;
            }
            s->ringBatchSeq = 0;
            s->bindingStamp = ++self->_bindingSerial;
            ++self->_work.changed;
            return 1;
        }
        // Preserve the bytes already referenced by queued draws using the pooled ring.
        double start = CACurrentMediaTime();
        id<MTLBuffer> old = s->buffer;
        id<MTLBuffer> next = ps_metal_acquire_buffer(self, bw);
        if (!next) return 0;
        uint8_t *dst = (uint8_t *)[next contents];
        if (off > 0 || len < bw) {
            __builtin_memcpy(dst, [old contents], bw);
        }
        __builtin_memcpy(dst + off, data, len);
        ps_metal_retire_buffer(self, old, bw);
        self->_work.buffers += CACurrentMediaTime() - start;
        s->buffer = next;
        s->bindingStamp = ++self->_bindingSerial;
        return 1;
    }
    if (s->texture) {
        if (s->nativeStamp && !ps_metal_restore_guest_color(self, s, 1)) return 0;
        if (self->_gammaTarget == res_id) self->_gammaTarget = 0;
        id<MTLTexture> t = (id)s->texture;
        PSSubresInfo sub;
        if (!decodeSubres(t, subres, &sub)) return 0;
        MTLRegion r = box
            ? (MTLRegion){{box->left, box->top, box->front},
                          {box->right - box->left, box->bottom - box->top, box->back - box->front}}
            : (MTLRegion){{0, 0, 0}, {sub.w, sub.h, sub.d}};
        if (t.textureType == MTLTextureType1D || t.textureType == MTLTextureType1DArray) {
            r.origin.y = 0; r.origin.z = 0;
            r.size.height = 1; r.size.depth = 1;
        }
        int ok = uploadTextureSubres(self, res_id, s, t, r, sub.level, sub.slice, data, row_pitch, depth_pitch);
        if (ok && s->storedColor.pixels)
            observeColor(self, s, PSMetalRegionUse(r.origin.x, r.origin.y, r.origin.z,
                         r.size.width, r.size.height, r.size.depth, sub.w, sub.h, sub.d));
        return ok;
    }
    return 0;
}

static int bkMapResource(void *u, PSHandleId res_id, uint32_t subres, uint32_t map_type,
                         PSD3D11MappedSubresource *out) {
    __unsafe_unretained PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    __unsafe_unretained PSMetalD3D11Slot *s = slotOf(self, res_id);
    if (!s) return 0;
    if (s->nativeStamp && !ps_metal_restore_guest_color(self, s, map_type != PS_D3D_MAP_READ)) return 0;
    if (s->constantBytes) {
        uint32_t bw = s->byteWidth ? s->byteWidth : bufByteWidth(self, res_id);
        if (map_type != PS_D3D_MAP_READ) {
            s->ringBatchSeq = 0;
            s->bindingStamp = ++self->_bindingSerial;
            ++self->_work.writeMaps;
        }
        out->pData = s->constantBytes;
        out->RowPitch = bw;
        out->DepthPitch = bw;
        return 1;
    }
    if (s->buffer) {
        uint32_t bw = s->byteWidth ? s->byteWidth : bufByteWidth(self, res_id);
        if (map_type == PS_D3D_MAP_WRITE_DISCARD) {
            double start = CACurrentMediaTime();
            id<MTLBuffer> next = ps_metal_acquire_buffer(self, bw);
            if (!next) return 0;
            ps_metal_retire_buffer(self, s->buffer, bw);
            s->buffer = next;
            s->bindingStamp = ++self->_bindingSerial;
            self->_work.buffers += CACurrentMediaTime() - start;
        } else if (map_type != PS_D3D_MAP_WRITE_NO_OVERWRITE) {
            ps_metal_finish_batch(self, 1);
        }
        out->pData = [s->buffer contents];
        out->RowPitch = bw;
        out->DepthPitch = bw;
        return 1;
    }
    if (s->texture) {
        @autoreleasepool {
            id<MTLTexture> t = (id)s->texture;
            if (t.textureType == MTLTextureType3D) return 0;
            PSSubresInfo sub;
            if (!decodeSubres(t, subres, &sub)) return 0;
            uint32_t pitch = 0, rows = 0;
            textureRowLayout(resDxgiFormat(self, res_id), 0, sub.w, sub.h, &pitch, &rows);
            uint64_t total64 = (uint64_t)pitch * (uint64_t)rows;
            if (!total64 || total64 > (64u << 20)) return 0;
            uint32_t total = (uint32_t)total64;
            if (!s->mapData || s->mapCap < total) {
                s->mapData = [NSMutableData dataWithLength:total];
                s->mapCap = s->mapData ? total : 0;
                if (!s->mapData) return 0;
            }
            if ((map_type == PS_D3D_MAP_READ || map_type == PS_D3D_MAP_READ_WRITE) && !s->bc && sub.slice == 0) {
                observeColor(self, s, PS_USE_READ);
                MTLRegion r = {{0, 0, 0}, {sub.w, sub.h, 1}};
                if (s->isPrivate) {
                    ps_metal_drain_resource_clears(self, &res_id, 1);
                    BOOL pooled = (total <= PS_BUF_SINGLE_MAX);
                    id<MTLBuffer> tmp = pooled
                        ? ps_metal_acquire_buffer(self, total)
                        : [self->_device newBufferWithLength:total options:MTLResourceStorageModeShared];
                    id<MTLBlitCommandEncoder> enc = tmp ? ps_metal_blit_encoder(self) : nil;
                    if (!enc) {
                        if (pooled && tmp) ps_metal_retire_buffer(self, tmp, total);
                        return 0;
                    }
                    [enc copyFromTexture:t sourceSlice:0 sourceLevel:sub.level
                            sourceOrigin:r.origin sourceSize:r.size
                                toBuffer:tmp destinationOffset:0
                  destinationBytesPerRow:pitch destinationBytesPerImage:total];
                    // Single GPU drain: scene/previous draws + readback blit finish together.
                    ps_metal_finish_batch(self, 1);
                    __builtin_memcpy(s->mapData.mutableBytes, [tmp contents], total);
                    if (pooled) ps_metal_retire_buffer(self, tmp, total);
                } else {
                    ps_metal_finish_batch(self, 1);
                    [t getBytes:s->mapData.mutableBytes bytesPerRow:pitch fromRegion:r mipmapLevel:sub.level];
                }
            }
            s->mapSub = subres;
            s->mapPitch = pitch;
            s->mapType = map_type;
            out->pData = s->mapData.mutableBytes;
            out->RowPitch = pitch;
            out->DepthPitch = total;
            return 1;
        }
    }
    return 0;
}

static void bkUnmapResource(void *u, PSHandleId res_id, uint32_t subres) {
    __unsafe_unretained PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    __unsafe_unretained PSMetalD3D11Slot *s = slotOf(self, res_id);
    if (!s) return;
    if (!s->texture || !s->mapData || !s->mapType) return;
    if (s->mapType != PS_D3D_MAP_READ) {
        @autoreleasepool {
            id<MTLTexture> t = (id)s->texture;
            PSSubresInfo sub;
            if (decodeSubres(t, subres ? subres : s->mapSub, &sub)) {
                BOOL is1D = (t.textureType == MTLTextureType1D || t.textureType == MTLTextureType1DArray);
                MTLRegion r = {{0, 0, 0}, {sub.w, is1D ? 1u : sub.h, 1}};
                if (uploadTextureSubres(self, res_id, s, t, r, sub.level, sub.slice,
                                        s->mapData.mutableBytes, s->mapPitch, 0))
                    observeColor(self, s, PS_USE_REPLACE);
            }
        }
    }
    s->mapType = 0;
    if (s->mapCap > 65536u) {
        s->mapData = nil;
        s->mapCap = 0;
    }
}

// A blit can read or change the shared backing store asynchronously.
// From the first GPU copy onward both handles use the normal buffer ring.
static void useGPUBuffer(PSMetalD3D11 *self, PSMetalD3D11Slot *s) {
    if (s->constantBytes) {
        if (!s->buffer) {
            uint32_t bw = s->byteWidth ? s->byteWidth : 16u;
            s->buffer = [self->_device newBufferWithBytes:s->constantBytes length:bw options:MTLResourceStorageModeShared];
        }
        s->constantBytes = NULL;
        s->cbData = nil;
        s->ringBatchSeq = 0;
        s->bindingStamp = ++self->_bindingSerial;
    }
}

static void bkCopyResource(void *u, PSHandleId dst_id, PSHandleId src_id) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    ps_metal_drain_resource_clears(self, (PSHandleId[]){dst_id, src_id}, 2);
    __unsafe_unretained PSMetalD3D11Slot *d = slotOf(self, dst_id);
    __unsafe_unretained PSMetalD3D11Slot *s = slotOf(self, src_id);
    if (!d || !s) return;
    if (s->nativeStamp && !ps_metal_restore_guest_color(self, s, 0)) return;
    id<MTLBlitCommandEncoder> enc = ps_metal_blit_encoder(self);
    if (!enc) return;
    if (d->texture && s->texture) {
        d->nativeStamp = 0;
        if (self->_gammaTarget == dst_id) self->_gammaTarget = 0;
        markTextureUse(self, s, PS_USE_READ);
        markTextureUse(self, d, PS_USE_REPLACE);
        [enc copyFromTexture:s->texture toTexture:d->texture];
    } else if ((d->buffer || d->constantBytes) && (s->buffer || s->constantBytes)) {
        useGPUBuffer(self, s);
        useGPUBuffer(self, d);
        if (!d->buffer || !s->buffer) return;
        uint32_t dbw = bufByteWidth(self, dst_id), sbw = bufByteWidth(self, src_id);
        uint32_t n = dbw < sbw ? dbw : sbw;
        [enc copyFromBuffer:s->buffer sourceOffset:0 toBuffer:d->buffer destinationOffset:0 size:n];
    }
}

static void bkCopySubresource(void *u, PSHandleId dst_id, uint32_t dst_sub,
                              uint32_t dx, uint32_t dy, uint32_t dz,
                              PSHandleId src_id, uint32_t src_sub, const PSD3D11Box *src_box) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    ps_metal_drain_resource_clears(self, (PSHandleId[]){dst_id, src_id}, 2);
    __unsafe_unretained PSMetalD3D11Slot *d = slotOf(self, dst_id);
    __unsafe_unretained PSMetalD3D11Slot *s = slotOf(self, src_id);
    if (!d || !s) return;
    if (s->nativeStamp && !ps_metal_restore_guest_color(self, s, 0)) return;
    if (d->nativeStamp && !ps_metal_restore_guest_color(self, d, 1)) return;
    id<MTLBlitCommandEncoder> enc = ps_metal_blit_encoder(self);
    if (!enc) return;
    if (d->texture && s->texture) {
        PSSubresInfo si, di;
        if (decodeSubres((id)s->texture, src_sub, &si) && decodeSubres((id)d->texture, dst_sub, &di)) {
            MTLOrigin so = src_box ? (MTLOrigin){src_box->left, src_box->top, src_box->front} : (MTLOrigin){0, 0, 0};
            MTLSize sz = src_box
                ? (MTLSize){src_box->right - src_box->left, src_box->bottom - src_box->top, src_box->back - src_box->front}
                : (MTLSize){si.w, si.h, si.d};
            if (sz.width && sz.height && sz.depth &&
                so.x + sz.width <= si.w && so.y + sz.height <= si.h && so.z + sz.depth <= si.d) {
                if (self->_gammaTarget == dst_id) self->_gammaTarget = 0;
                markTextureUse(self, s, PS_USE_READ);
                markTextureUse(self, d, PSMetalRegionUse(dx, dy, dz, sz.width, sz.height, sz.depth,
                                                         di.w, di.h, di.d));
                [enc copyFromTexture:s->texture sourceSlice:si.slice sourceLevel:si.level
                        sourceOrigin:so sourceSize:sz
                           toTexture:d->texture destinationSlice:di.slice destinationLevel:di.level
                   destinationOrigin:(MTLOrigin){dx, dy, dz}];
            }
        }
    } else if ((d->buffer || d->constantBytes) && (s->buffer || s->constantBytes)) {
        uint32_t sbw = bufByteWidth(self, src_id), dbw = bufByteWidth(self, dst_id);
        uint32_t so = src_box ? src_box->left : 0;
        uint32_t sz = src_box ? (src_box->right - src_box->left) : sbw;
        if (sz && so <= sbw && sz <= sbw - so && dx <= dbw && sz <= dbw - dx) {
            useGPUBuffer(self, s);
            useGPUBuffer(self, d);
            if (!d->buffer || !s->buffer) return;
            [enc copyFromBuffer:s->buffer sourceOffset:so toBuffer:d->buffer destinationOffset:dx size:sz];
        }
    }
}

// ---- Render Pass Management & Clear Folding ----
// Standalone clears have no draw. Only attach the stencil plane when it
// participates in the pass, including a folded stencil clear.
static void beginPass(PSMetalD3D11 *self, const PSMetalTargets *targets,
                      const PSMetalClears *clear, BOOL wantStencil, const PSMetalDrawTemporal *draw) {
    ps_metal_end_blit(self);
    @autoreleasepool {
        __unsafe_unretained PSMetalD3D11Slot *native = draw && draw->nativeDraw ? draw->color : nil;
        BOOL captureMotion = draw && draw->motionPS != nil;
        BOOL restore = draw && draw->restorePSO != nil;
        BOOL scaleBackground = 0;
        MTLRenderPassDescriptor *rp = self->_passDesc;
        unsigned prevColors = self->_passColorMask;
        unsigned nextColors = 0;
        NSUInteger width = 0, height = 0;
        PSMetalGuestColors guest = {0};
        PSMetalColorUse colorUse[PS_D3D11_MAX_RTV];
        __unsafe_unretained PSMetalD3D11Slot *rtvSlots[PS_D3D11_MAX_RTV] = {0};
        for (unsigned i = 0; i < PS_D3D11_MAX_RTV; i++) {
            if (!targets->rtv[i]) {
                if (prevColors & (1u << i)) rp.colorAttachments[i].texture = nil;
                continue;
            }
            __unsafe_unretained PSMetalD3D11Slot *rv = slotOf(self, targets->rtv[i]);
            if (!rv || !rv->texture) {
                if (prevColors & (1u << i)) rp.colorAttachments[i].texture = nil;
                continue;
            }
            rtvSlots[i] = rv;
            __unsafe_unretained id<MTLTexture> color = native && !i ? native->nativeColor : rv->texture;
            NSUInteger w = color.width, h = color.height;
            if (!width) { width = w; height = h; }
            nextColors |= (1u << i);
            const float *rgba = PSMetalClearColor(clear, targets->rtv[i]);
            // Native composition has one RGBA8 target and no depth attachment.
            if (native && !i)
                scaleBackground = PSMetalNeedsNativeBackground(native->nativeStamp != 0,
                                                               draw->overrideSrv0 != nil, rgba != NULL);
            MTLRenderPassColorAttachmentDescriptor *ca = rp.colorAttachments[i];
            ca.texture = color;
            NSUInteger load = rgba ? MTLLoadActionClear :
                              (scaleBackground || restore) ? MTLLoadActionDontCare : MTLLoadActionLoad;
            ca.loadAction = load;
            colorUse[i] = rgba ? PS_USE_CLEAR : scaleBackground ? PS_USE_READ :
                          native ? PS_USE_UNTRACKED : restore ? PS_USE_REPLACE : PS_USE_LOAD;
            if (draw && !native) PSMetalGuestAttachment(&guest, i, w, h, load == MTLLoadActionLoad);
            ca.storeAction = MTLStoreActionUnknown;
            if (rgba) ca.clearColor = (MTLClearColor){rgba[0], rgba[1], rgba[2], rgba[3]};
        }
        if (captureMotion) {
            MTLRenderPassColorAttachmentDescriptor *ca = rp.colorAttachments[1];
            ca.texture = self->_objectMotion;
            ca.loadAction = self->_objectsWritten ? MTLLoadActionLoad : MTLLoadActionClear;
            PSMetalGuestAttachment(&guest, 1, self->_objectMotion.width, self->_objectMotion.height,
                                   self->_objectsWritten);
            ca.clearColor = (MTLClearColor){0, 0, 0, 0};
            ca.storeAction = MTLStoreActionUnknown;
            nextColors |= 2u;
        }
        self->_passColorMask = nextColors;
        self->_passColorDiscardMask = 0;
        __unsafe_unretained PSMetalD3D11Slot *dv = slotOf(self, targets->dsv);
        BOOL nextDepth = (dv && dv->texture != nil);
        BOOL nextStencil = nextDepth && wantStencil &&
                           (dv->pixelFormat == MTLPixelFormatDepth32Float_Stencil8);
        if (nextDepth) {
            if (!width) { width = dv->texture.width; height = dv->texture.height; }
            const PSMetalDepthClear *dc = PSMetalClearDepth(clear, targets->dsv);
            unsigned flags = dc ? dc->flags : 0u;
            MTLRenderPassDepthAttachmentDescriptor *da = rp.depthAttachment;
            da.texture = dv->texture;
            da.loadAction = (flags & PS_D3D_CLEAR_DEPTH) ? MTLLoadActionClear : MTLLoadActionLoad;
            da.storeAction = MTLStoreActionUnknown;
            if (flags & PS_D3D_CLEAR_DEPTH) da.clearDepth = dc->depth;
            if (nextStencil) {
                MTLRenderPassStencilAttachmentDescriptor *sa = rp.stencilAttachment;
                sa.texture = dv->texture;
                sa.loadAction = (flags & PS_D3D_CLEAR_STENCIL) ? MTLLoadActionClear : MTLLoadActionLoad;
                sa.storeAction = MTLStoreActionUnknown;
                if (flags & PS_D3D_CLEAR_STENCIL) sa.clearStencil = dc->stencil;
            } else if (self->_passHasStencil) {
                rp.stencilAttachment.texture = nil;
            }
        } else {
            if (self->_passHasDepth) rp.depthAttachment.texture = nil;
            if (self->_passHasStencil) rp.stencilAttachment.texture = nil;
        }
        self->_passHasDepth = nextDepth;
        self->_passHasStencil = nextStencil;
        self->_passDepthDiscard = 0;
        self->_passStencilDiscard = 0;
        // Attach visibilityResultBuffer on depth passes so occlusion queries never
        // force mid-pass TBDR store+reload splits, while depthless post-process/UI
        // passes still omit it.
        BOOL nextVis = (nextDepth || self->_activeOcclusion != 0);
        if (nextVis != self->_passHasVis) {
            rp.visibilityResultBuffer = nextVis ? self->_visBuf : nil;
            self->_passHasVis = nextVis;
        }
        if (!width) return;
        id<MTLCommandBuffer> cb = ps_metal_batch(self);
        if (!cb) return;
        self->_render = (id<MTLRenderCommandEncoder>)[cb renderCommandEncoderWithDescriptor:rp];
        if (!self->_render) return;
        for (unsigned i = 0; i < PS_D3D11_MAX_RTV; ++i)
            if (rtvSlots[i]) markTextureUse(self, rtvSlots[i], colorUse[i]);
        if (nextDepth) markTextureUse(self, dv, PS_USE_LOAD);
        // Fill every pixel before enabling guest queries or applying guest
        // viewport/scissor state. The first draw binds its own pipeline and t0.
        if (restore) {
            ps_metal_encode_scale_color(draw->restorePSO, self->_render, draw->color->nativeColor);
            draw->color->nativeStamp = 0;
            ++self->_work.passes.mergedRestores;
        } else if (scaleBackground) {
            ps_metal_encode_scale_color(self->_scaleColor[PS_SCALE_PSO_COLOR], self->_render, native->texture);
        }
        if (self->_activeOcclusion) {
            __unsafe_unretained PSMetalD3D11Slot *qs = slotOf(self, self->_activeOcclusion);
            if (qs) [self->_render setVisibilityResultMode:MTLVisibilityResultModeCounting
                                                    offset:(NSUInteger)qs->visSlot * 8u];
        }
        self->_targets = *targets;
        self->_nativePass = native != nil;
        self->_motionPass = captureMotion;
        self->_passWidth = width;
        self->_passHeight = height;
        self->_guestColors = guest;
        self->_bindings = (PSEncoderBindings){0};
        ++self->_renderPasses;
        PSRenderPassCounts *passes = &self->_work.passes;
        if (!draw) ++passes->clearOnly;
        else if (native) {
            ++passes->native;
            if (scaleBackground) ++passes->backgrounds;
            if (draw->overrideSrv0 && clear->count) ++passes->toneClears;
        } else if (nextColors) ++passes->color;
        else ++passes->depthOnly;
    }
}

static void drainClearsSubset(PSMetalD3D11 *self, PSMetalClears *clear) {
    if (!PSMetalHasPendingClears(clear)) return;
    ps_metal_end_pass(self, PS_PASS_DRAIN);
    // Batch standalone clears that share dimensions into a single render pass.
    uint8_t done[PS_METAL_MAX_RTV_CLEARS] = {0};
    uint8_t dsvDone[PS_METAL_MAX_DSV_CLEARS] = {0};
    for (unsigned d = 0; d < clear->depthCount; ++d) {
        __unsafe_unretained PSMetalD3D11Slot *dv = slotOf(self, clear->depths[d].dsv);
        if (!dv || !dv->texture) dsvDone[d] = 1;
    }
    for (unsigned i = 0; i < clear->count; ++i) {
        if (done[i]) continue;
        __unsafe_unretained PSMetalD3D11Slot *rv = slotOf(self, clear->colors[i].view);
        if (!rv || !rv->texture) { done[i] = 1; continue; }
        NSUInteger w = rv->texture.width, h = rv->texture.height;
        PSMetalTargets targets = {0};
        PSMetalClears batchClear;
        PSMetalResetClears(&batchClear);
        PSHandleId usedRes[PS_D3D11_MAX_RTV] = {0};
        unsigned n = 0;
        for (unsigned j = i; j < clear->count && n < PS_D3D11_MAX_RTV; ++j) {
            if (done[j]) continue;
            __unsafe_unretained PSMetalD3D11Slot *cj = slotOf(self, clear->colors[j].view);
            if (!cj || !cj->texture) { done[j] = 1; continue; }
            if (cj->texture.width != w || cj->texture.height != h) continue;
            PSHandleId res = PSMetalViewResource(&self->_rt, clear->colors[j].view);
            BOOL dup = 0;
            for (unsigned k = 0; k < n; ++k) if (usedRes[k] == res) { dup = 1; break; }
            if (dup) continue;
            usedRes[n] = res;
            targets.rtv[n] = clear->colors[j].view;
            batchClear.colors[n] = clear->colors[j];
            ++n;
            done[j] = 1;
        }
        batchClear.count = n;
        for (unsigned d = 0; d < clear->depthCount; ++d) {
            if (dsvDone[d]) continue;
            __unsafe_unretained PSMetalD3D11Slot *dv = slotOf(self, clear->depths[d].dsv);
            if (dv && dv->texture && dv->texture.width == w && dv->texture.height == h) {
                targets.dsv = clear->depths[d].dsv;
                batchClear.depths[0] = clear->depths[d];
                batchClear.depthCount = 1;
                dsvDone[d] = 1;
                break;
            }
        }
        if (n || targets.dsv) {
            BOOL wantStencil = (batchClear.depthCount &&
                                (batchClear.depths[0].flags & PS_D3D_CLEAR_STENCIL) != 0);
            beginPass(self, &targets, &batchClear, wantStencil, NULL);
            ps_metal_end_pass(self, PS_PASS_DRAIN);
        }
    }
    for (unsigned d = 0; d < clear->depthCount; ++d) {
        if (dsvDone[d]) continue;
        PSMetalTargets targets = {.dsv = clear->depths[d].dsv};
        PSMetalClears depthOnly;
        PSMetalResetClears(&depthOnly);
        depthOnly.depths[0] = clear->depths[d];
        depthOnly.depthCount = 1;
        BOOL wantStencil = (depthOnly.depths[0].flags & PS_D3D_CLEAR_STENCIL) != 0;
        beginPass(self, &targets, &depthOnly, wantStencil, NULL);
        ps_metal_end_pass(self, PS_PASS_DRAIN);
    }
}

void ps_metal_drain_clears(PSMetalD3D11 *self) {
    if (!PSMetalHasPendingClears(&self->_clears)) return;
    PSMetalClears all = self->_clears;
    PSMetalResetClears(&self->_clears);
    drainClearsSubset(self, &all);
}

void ps_metal_drain_present_colors(PSMetalD3D11 *self) {
    if (!self->_clears.count) return;
    PSMetalClears colors;
    PSMetalExtractPresentColors(&self->_clears, &colors);
    drainClearsSubset(self, &colors);
}

static void bkClearRTV(void *u, PSHandleId rtv_id, const float rgba[4]) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    if (!rtv_id || !rgba) return;
    PSHandleId color = PSMetalViewResource(&self->_rt, rtv_id);
    __unsafe_unretained PSMetalD3D11Slot *res = slotOf(self, color);
    observeColor(self, res, PS_USE_CLEAR);
    if (res) res->nativeStamp = 0;
    if (self->_gammaTarget == color) self->_gammaTarget = 0;
    if (self->_render && PSMetalTargetsUseResource(&self->_rt, &self->_targets, color)) {
        // Immediate full-view clear overwrites this attachment before any read: skip TBDR store.
        for (unsigned i = 0; i < PS_D3D11_MAX_RTV; ++i) {
            if (self->_targets.rtv[i] == rtv_id) self->_passColorDiscardMask |= (uint8_t)(1u << i);
        }
        ps_metal_end_pass(self, PS_PASS_CLEAR);
    }
    if (!PSMetalQueueColor(&self->_clears, rtv_id, rgba)) {
        ps_metal_drain_clears(self);
        PSMetalQueueColor(&self->_clears, rtv_id, rgba);
    }
}

static void bkClearDSV(void *u, PSHandleId dsv_id, uint32_t flags, float depth, uint8_t stencil) {
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    PSMetalD3D11Slot *s = slotOf(self, dsv_id);
    if (!s || !s->texture) return;
    if (s->pixelFormat != MTLPixelFormatDepth32Float_Stencil8) flags &= PS_D3D_CLEAR_DEPTH;
    if (!flags) return;
    PSHandleId resource = s->parentRes;
    if (self->_render && PSMetalTargetsUseResource(&self->_rt, &self->_targets, resource)) {
        if (self->_targets.dsv == dsv_id) {
            if (flags & PS_D3D_CLEAR_DEPTH) self->_passDepthDiscard = 1;
            if (flags & PS_D3D_CLEAR_STENCIL) self->_passStencilDiscard = 1;
        }
        ps_metal_end_pass(self, PS_PASS_CLEAR);
    }
    if (PSMetalHasDepthAlias(&self->_rt, &self->_clears, dsv_id, resource))
        ps_metal_drain_resource_clears(self, &resource, 1);
    PSMetalDepthQueueResult result = PSMetalQueueDepth(&self->_clears, dsv_id, flags, depth, stencil);
    if (result == PS_METAL_QUEUE_FULL) {
        ps_metal_drain_clears(self);
        PSMetalQueueDepth(&self->_clears, dsv_id, flags, depth, stencil);
    } else if (result == PS_METAL_DEPTH_REPLACED) ++self->_work.passes.replacedDepthClears;
}

// ---- Occlusion Queries ----
static void bkBeginQuery(void *u, PSHandleId hid, uint32_t query_type) {
    if (query_type != 1u) return;
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    if (!self->_visBuf || !self->_visBytes) return;
    if (self->_activeOcclusion && self->_activeOcclusion != hid && self->_render && self->_passHasVis) {
        [self->_render setVisibilityResultMode:MTLVisibilityResultModeDisabled offset:0];
    }
    __unsafe_unretained PSMetalD3D11Slot *s = slotOf(self, hid);
    if (!s) s = ps_metal_alloc_slot(self, hid);
    if (!s) return;
    uint32_t slot = (self->_visCursor++) & (PS_VIS_SLOTS - 1u);
    self->_visBytes[slot] = 0;
    s->visSlot = slot;
    s->visBatchSeq = 0;
    s->visResult = 0;
    s->visState = 1;
    s->visDrew = 0;
    s->visPolls = 0;
    self->_activeOcclusion = hid;
    if (self->_render && self->_passHasVis) {
        [self->_render setVisibilityResultMode:MTLVisibilityResultModeCounting
                                        offset:(NSUInteger)slot * 8u];
    }
}

static void bkEndQuery(void *u, PSHandleId hid, uint32_t query_type) {
    if (query_type != 1u) return;
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    if (self->_activeOcclusion == hid) {
        if (self->_render && self->_passHasVis)
            [self->_render setVisibilityResultMode:MTLVisibilityResultModeDisabled offset:0];
        self->_activeOcclusion = 0;
    }
    __unsafe_unretained PSMetalD3D11Slot *s = slotOf(self, hid);
    if (!s) return;
    if (!s->visDrew) {
        s->visResult = 0;
        s->visState = 3;
    } else {
        s->visState = 2;
    }
}

static int bkGetQueryData(void *u, PSHandleId hid, uint32_t query_type, uint32_t flags, uint64_t *out_value) {
    (void)flags;
    if (query_type != 1u) return 0;
    PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    __unsafe_unretained PSMetalD3D11Slot *s = slotOf(self, hid);
    if (!s || s->visState <= 1) return 0;
    if (s->visState == 3) {
        if (out_value) *out_value = s->visResult;
        return 1;
    }
    uint64_t done = __atomic_load_n(&self->_completedBatchSeq, __ATOMIC_ACQUIRE);
    if (done >= s->visBatchSeq) {
        uint64_t samples = self->_visBytes ? self->_visBytes[s->visSlot] : PS_D3D11_VISIBLE_SAMPLES;
        s->visResult = samples;
        s->visState = 3;
        if (samples <= 10u) ++self->_occCulled;
        else ++self->_occVisible;
        if (out_value) *out_value = samples;
        return 1;
    }
    if (++s->visPolls >= 8) {
        // Avoid deadlocking or stalling if the guest spin-waits on an in-flight GPU batch.
        s->visResult = PS_D3D11_VISIBLE_SAMPLES;
        s->visState = 3;
        ++self->_occVisible;
        if (out_value) *out_value = s->visResult;
        return 1;
    }
    return 0;
}

// ---- Draw Encoding & Stage Binding ----
static void rejectedDraw(PSMetalD3D11 *self, const PSD3D11PipelineState *st) {
    PSD3D11RecordError(&self->_rt);
    @autoreleasepool {
        @synchronized(self) {
            if (!self->_firstRejected) {
                self->_firstRejected = [NSString stringWithFormat:
                    @"First rejected draw at frame %u • VS %u PS %u layout %u topology %u RTV0 %u DSV %u",
                    self->_scheduled, st->vs, st->ps, st->input_layout, st->topology, st->rtv[0], st->dsv];
            }
        }
    }
}

static void bindStageCb(__unsafe_unretained PSMetalD3D11 *self, __unsafe_unretained id<MTLRenderCommandEncoder> enc,
                        PSEncoderBindings *bindings, unsigned stage, unsigned i,
                        __unsafe_unretained PSMetalD3D11Slot *cbSlot) {
    uint64_t stamp = cbSlot ? cbSlot->bindingStamp : 1;
    if (!PSCbNeedsBind(bindings, stage, i, stamp)) return;
    // The slot, renderer and current batch own these buffers throughout
    // encoding. Only consult a borrowed ring pointer in its original batch.
    __unsafe_unretained id<MTLBuffer> buf = nil;
    uint32_t off = 0;
    if (cbSlot && cbSlot->constantBytes) {
        if (cbSlot->ringBatchSeq == self->_batchSeq) {
            buf = cbSlot->ringBuf;
            off = cbSlot->ringOffset;
        } else {
            uint8_t *dst = ps_metal_reserve_stage(self, &self->_curStage, cbSlot->byteWidth, &off);
            if (dst) {
                __builtin_memcpy(dst, cbSlot->constantBytes, cbSlot->byteWidth);
                self->_work.stagedBytes += cbSlot->byteWidth;
                buf = self->_curStage.slab;
                cbSlot->ringBuf = buf;
                cbSlot->ringOffset = off;
                cbSlot->ringBatchSeq = self->_batchSeq;
            }
        }
    } else if (cbSlot) {
        buf = cbSlot->buffer;
    }
    if (!buf) {
        // A failed allocation must leave the real stamp eligible for retry.
        stamp = 1;
        buf = self->_zeroConstants;
    }
    int diff = PSCbRecordBind(bindings, stage, i, stamp, (uintptr_t)(__bridge void *)buf);
    if (diff == PS_BIND_BUFFER) {
        if (stage == 0) [enc setVertexBuffer:buf offset:off atIndex:i];
        else [enc setFragmentBuffer:buf offset:off atIndex:i];
    } else if (diff == PS_BIND_OFFSET) {
        if (stage == 0) [enc setVertexBufferOffset:off atIndex:i];
        else [enc setFragmentBufferOffset:off atIndex:i];
    }
}

static void bindStageCbs(__unsafe_unretained PSMetalD3D11 *self,
                         __unsafe_unretained id<MTLRenderCommandEncoder> enc,
                         PSEncoderBindings *bindings, unsigned stage,
                         const PSDxbcShaderInfo *info, const PSHandleId *cbs) {
    if (!info) return;
    uint32_t mask = info->cb_mask & ((1u << PS_D3D11_MAX_CB) - 1u);
    while (mask) {
        unsigned i = (unsigned)__builtin_ctz(mask);
        mask &= mask - 1u;
        bindStageCb(self, enc, bindings, stage, i, slotOf(self, cbs[i]));
    }
}

static void bindStageSrvs(__unsafe_unretained PSMetalD3D11 *self,
                          __unsafe_unretained id<MTLRenderCommandEncoder> enc,
                          PSEncoderBindings *bindings, unsigned stage,
                          const PSDxbcShaderInfo *info, const PSHandleId *srvs,
                          __unsafe_unretained id<MTLTexture> override0) {
    if (!info) return;
    uint32_t mask = info->srv_mask & ((1u << PS_D3D11_MAX_SRV) - 1u);
    while (mask) {
        unsigned i = (unsigned)__builtin_ctz(mask);
        mask &= mask - 1u;
        __unsafe_unretained PSMetalD3D11Slot *t = slotOf(self, srvs[i]);
        uint64_t stamp;
        __unsafe_unretained id<MTLTexture> tex = nil;
        BOOL useOverride = (i == 0 && override0 != nil);
        if (useOverride) {
            tex = override0;
            stamp = 0xffffffffffffffffull;
        } else if (t && t->texture) {
            __unsafe_unretained PSMetalD3D11Slot *native = nativeResource(self, t);
            stamp = native ? native->nativeStamp : t->bindingStamp;
            tex = native ? native->nativeColor : t->texture;
        } else {
            tex = dummyForSrv(self, info, i, &stamp);
        }
        if (PSBindChanged(bindings, &bindings->textures[stage][i], stamp)) {
            if (!useOverride && t && t->texture) markTextureUse(self, t, PS_USE_SHADER);
            if (stage == 0) [enc setVertexTexture:tex atIndex:i];
            else [enc setFragmentTexture:tex atIndex:i];
        }
    }
}

static void bindStageSamplers(__unsafe_unretained PSMetalD3D11 *self,
                              __unsafe_unretained id<MTLRenderCommandEncoder> enc,
                              PSEncoderBindings *bindings, unsigned stage,
                              const PSDxbcShaderInfo *info, const PSHandleId *samplers) {
    if (!info) return;
    uint32_t mask = info->sampler_mask & ((1u << PS_D3D11_MAX_SAMPLER) - 1u);
    while (mask) {
        unsigned i = (unsigned)__builtin_ctz(mask);
        mask &= mask - 1u;
        __unsafe_unretained PSMetalD3D11Slot *smp = slotOf(self, samplers[i]);
        if (PSBindChanged(bindings, &bindings->samplers[stage][i], smp ? smp->bindingStamp : 1)) {
            __unsafe_unretained id<MTLSamplerState> s = smp ? smp->sampler : self->_defaultSampler;
            if (stage == 0) [enc setVertexSamplerState:s atIndex:i];
            else [enc setFragmentSamplerState:s atIndex:i];
        }
    }
}

static void bkDraw(void *u, const PSD3D11PipelineState *st, const PSD3D11DrawArgs *args) {
    __unsafe_unretained PSMetalD3D11 *self = (__bridge PSMetalD3D11 *)u;
    if (__atomic_load_n(&self->_suspended, __ATOMIC_ACQUIRE)) return;
    ++self->_work.draws;
    if (st->topology < 1 || st->topology > 5) {
        ++self->_drawFailures.topology;
        rejectedDraw(self, st);
        return;
    }
    __unsafe_unretained PSMetalD3D11Slot *vsSlot = slotOf(self, st->vs);
    __unsafe_unretained PSMetalD3D11Slot *psSlot = st->ps ? slotOf(self, st->ps) : nil;
    const PSDxbcShaderInfo *vs = slotReflection(vsSlot);
    const PSDxbcShaderInfo *ps = psSlot ? slotReflection(psSlot) : NULL;
    if (!vs) { ++self->_drawFailures.vertex; rejectedDraw(self, st); return; }
    if (st->ps && !ps) { ++self->_drawFailures.fragment; rejectedDraw(self, st); return; }
    if (!psSlot && !st->dsv) { ++self->_drawFailures.noOutput; rejectedDraw(self, st); return; }

    const PSD3D11DepthStencilDesc *dsDesc = st->ds_state ? PSD3D11GetDSDesc(&self->_rt, st->ds_state) : NULL;
    PSMetalTargets targets = PSMetalDrawTargets(st);
    __unsafe_unretained PSMetalD3D11Slot *rtv0Slot = slotOf(self, targets.rtv[0]);
    __unsafe_unretained PSMetalD3D11Slot *dsvSlot = slotOf(self, targets.dsv);

    PSMetalDrawTemporal td = {0};
    if (!ps_metal_prepare_temporal_draw(self, st, dsDesc, vsSlot, psSlot, vs, ps, rtv0Slot, dsvSlot, &td))
        return;
    __unsafe_unretained id<MTLFunction> motionVS = td.motionVS;
    __unsafe_unretained id<MTLFunction> motionPS = td.motionPS;
    __unsafe_unretained id<MTLTexture> overrideSrv0 = td.overrideSrv0;
    __unsafe_unretained PSMetalD3D11Slot *color = td.color;
    BOOL nativeDraw = td.nativeDraw;
    BOOL samplesWorld = td.samplesWorld;
    if (nativeDraw) targets.dsv = 0;
    BOOL dsvHasStencilFmt = targets.dsv && dsvSlot && dsvSlot->pixelFormat == MTLPixelFormatDepth32Float_Stencil8;
    BOOL drawUsesStencil = dsvHasStencilFmt && dsDesc && dsDesc->StencilEnable;
    PSMetalPassEnd reason = PS_PASS_KEEP;
    if (self->_render)
        reason = PSMetalDrawTransition(&self->_targets, &targets, self->_nativePass != nativeDraw,
                                       self->_motionPass != (motionPS != nil),
                                       drawUsesStencil && !self->_passHasStencil,
                                       self->_activeOcclusion && !self->_passHasVis);
    BOOL inspectInputs = reason == PS_PASS_COLOR_CHANGE && self->_guestColors.mask;
    BOOL pending = PSMetalHasPendingClears(&self->_clears);
    PSHandleId srvRes[PS_D3D11_MAX_SRV * 2];
    unsigned srvN = 0;
    if (pending || inspectInputs) {
        srvN = PSMetalDrawInputs(&self->_rt, st, vs->srv_mask, ps ? ps->srv_mask : 0, srvRes);
        if (inspectInputs && PSMetalUsesPriorColor(&self->_rt, &self->_targets, srvRes, srvN))
            reason = PS_PASS_COLOR_INPUT;
    }
    if (reason != PS_PASS_KEEP) ps_metal_end_pass(self, reason);
    BOOL keepPass = self->_render != nil;
    if (pending) {
        PSMetalClearConflicts ctx = {&self->_rt, keepPass ? NULL : &targets, srvRes, srvN};
        PSMetalClears conflicts;
        if (PSMetalPartitionClears(&self->_clears, PSMetalMatchConflict, &ctx, &conflicts)) {
            drainClearsSubset(self, &conflicts);
            keepPass = 0;
        }
    }
    PSMetalClears passClears;
    unsigned folded = 0;
    BOOL wantStencil = self->_passHasStencil;
    if (!keepPass) {
        folded = PSMetalExtractClears(&self->_clears, &targets, &passClears);
        const PSMetalDepthClear *dc = PSMetalClearDepth(&passClears, targets.dsv);
        wantStencil = dsvHasStencilFmt &&
                      (drawUsesStencil || (dc && (dc->flags & PS_D3D_CLEAR_STENCIL) != 0));
    }

    unsigned vertexStreams;
    __unsafe_unretained id<MTLRenderPipelineState> pso = nil;
    if (!ps_metal_get_or_build_pso(self, st, targets.dsv, wantStencil, motionVS, motionPS, vsSlot, psSlot, vs, &pso, &vertexStreams) || !pso) {
        if (folded) drainClearsSubset(self, &passClears);
        if (!__atomic_load_n(&self->_suspended, __ATOMIC_ACQUIRE)) rejectedDraw(self, st);
        return;
    }

    if (keepPass) {
        ++self->_mergedDraws;
    } else {
        if (!nativeDraw && color && color->nativeStamp &&
            !ps_metal_prepare_guest_restore(self, st, dsvSlot, wantStencil, &td)) {
            if (folded) drainClearsSubset(self, &passClears);
            ++self->_drawFailures.encoder;
            rejectedDraw(self, st);
            return;
        }
        beginPass(self, &targets, &passClears, wantStencil, &td);
        if (!self->_render) {
            if (folded) drainClearsSubset(self, &passClears);
            ++self->_drawFailures.encoder;
            rejectedDraw(self, st);
            return;
        }
        self->_foldedClears += folded;
    }
    NSUInteger primitive = st->topology - 1;
    __unsafe_unretained id<MTLRenderCommandEncoder> enc = self->_render;
    PSEncoderBindings *bindings = &self->_bindings;
    uintptr_t psoPtr = (uintptr_t)(__bridge void *)pso;
    if (bindings->pso != psoPtr) {
        bindings->pso = psoPtr;
        [enc setRenderPipelineState:pso];
    } else {
        ++bindings->skipped;
    }

    // Every draw must also restore defaults when a D3D state becomes NULL.
    __unsafe_unretained PSMetalD3D11Slot *ds = slotOf(self, st->ds_state);
    if (targets.dsv) {
        unsigned flags = PSD3D11GetDSVFlags(&self->_rt, targets.dsv);
        if (ds && !ds->dsState[flags]) {
            if (dsDesc) ds->dsState[flags] = ps_metal_make_depth_state(self, *dsDesc, flags);
        }
        __unsafe_unretained id<MTLDepthStencilState> depth = ds ? ds->dsState[flags] : self->_defaultDepth[flags & 1u];
        if (!depth) { ++self->_drawFailures.depth; rejectedDraw(self, st); return; }
        uintptr_t depthPtr = (uintptr_t)(__bridge void *)depth;
        if (bindings->depth != depthPtr) {
            bindings->depth = depthPtr;
            [enc setDepthStencilState:depth];
        } else {
            ++bindings->skipped;
        }
    }
    if (!bindings->hasStencil || bindings->stencilRef != st->stencil_ref) {
        bindings->hasStencil = 1;
        bindings->stencilRef = st->stencil_ref;
        [enc setStencilReferenceValue:st->stencil_ref];
    } else {
        ++bindings->skipped;
    }
    if (PSBindBytesChanged(bindings, &bindings->hasBlend, bindings->blendFactor,
                           st->blend_factor, sizeof bindings->blendFactor)) {
        [enc setBlendColorRed:st->blend_factor[0] green:st->blend_factor[1]
                         blue:st->blend_factor[2] alpha:st->blend_factor[3]];
    }
    __unsafe_unretained PSMetalD3D11Slot *rs = slotOf(self, st->rs_state);
    uint64_t rsStamp = rs ? rs->bindingStamp : 1u;
    const PSD3D11Object *rsObj = PSD3D11GetObject(&self->_rt, st->rs_state);
    BOOL scissorEnable = (rsObj && rsObj->kind == PS_OBJ_RS_STATE) ? (rsObj->u.rs.ScissorEnable != 0) : 0;
    if (bindings->rsStamp != rsStamp) {
        PSD3D11RasterizerDesc raster = (rsObj && rsObj->kind == PS_OBJ_RS_STATE) ? rsObj->u.rs :
            (PSD3D11RasterizerDesc){.FillMode=3, .CullMode=3, .DepthClipEnable=1};
        bindings->rsStamp = rsStamp;
        [enc setCullMode:raster.CullMode == 2 ? MTLCullModeFront :
                         raster.CullMode == 3 ? MTLCullModeBack : MTLCullModeNone];
        [enc setFrontFacingWinding:raster.FrontCounterClockwise ? MTLWindingCounterClockwise : MTLWindingClockwise];
        [enc setTriangleFillMode:raster.FillMode == 2 ? MTLTriangleFillModeLines : MTLTriangleFillModeFill];
        [enc setDepthBias:(float)raster.DepthBias slopeScale:raster.SlopeScaledDepthBias clamp:raster.DepthBiasClamp];
        [enc setDepthClipMode:raster.DepthClipEnable ? MTLDepthClipModeClip : MTLDepthClipModeClamp];
    } else {
        bindings->skipped += 5;
    }

    MTLViewport vp = {0, 0, self->_passWidth, self->_passHeight, 0, 1};
    if (st->vp_count) {
        if (nativeDraw) {
            double ox, oy, ow, oh;
            PSMetalScaleViewport(st->vp[0].TopLeftX, st->vp[0].TopLeftY,
                                 st->vp[0].Width, st->vp[0].Height,
                                 self->_rt.display_width, self->_rt.display_height,
                                 self->_outputWidth, self->_outputHeight,
                                 &ox, &oy, &ow, &oh);
            vp = (MTLViewport){ox, oy, ow, oh, st->vp[0].MinDepth, st->vp[0].MaxDepth};
        } else {
            vp = (MTLViewport){st->vp[0].TopLeftX, st->vp[0].TopLeftY, st->vp[0].Width, st->vp[0].Height,
                               st->vp[0].MinDepth, st->vp[0].MaxDepth};
        }
    }
    // Scholar has already applied the layer's anchor to its transform
    // and clip. Preserve the resulting viewport and scissor together.
    double vpArr[6] = {vp.originX, vp.originY, vp.width, vp.height, vp.znear, vp.zfar};
    if (PSBindBytesChanged(bindings, &bindings->hasVp, bindings->vp, vpArr, sizeof vpArr)) {
        [enc setViewport:vp];
    }
    MTLScissorRect scissor = {0, 0, self->_passWidth, self->_passHeight};
    if (scissorEnable) {
        if (!st->scissor_count) return;
        uint32_t sx, sy, sw, sh;
        uint32_t inW = nativeDraw ? self->_rt.display_width : (uint32_t)self->_passWidth;
        uint32_t inH = nativeDraw ? self->_rt.display_height : (uint32_t)self->_passHeight;
        uint32_t outW = nativeDraw ? self->_outputWidth : (uint32_t)self->_passWidth;
        uint32_t outH = nativeDraw ? self->_outputHeight : (uint32_t)self->_passHeight;
        if (!PSMetalScaleScissor(st->scissor[0].left, st->scissor[0].top,
                                 st->scissor[0].right, st->scissor[0].bottom,
                                 inW, inH, outW, outH, &sx, &sy, &sw, &sh)) return;
        scissor = (MTLScissorRect){sx, sy, sw, sh};
    }
    uint64_t scArr[4] = {scissor.x, scissor.y, scissor.width, scissor.height};
    if (PSBindBytesChanged(bindings, &bindings->hasScissor, bindings->scissor, scArr, sizeof scArr)) {
        [enc setScissorRect:scissor];
    }

    // Stage inline CBs once per command buffer into _curStage and reuse by offset
    // across all passes and VS/PS stages.
    bindStageCbs(self, enc, bindings, 0u, vs, st->vs_cb);
    bindStageCbs(self, enc, bindings, 1u, ps, st->ps_cb);
    if (motionPS && bindings->meshSign != vsSlot->meshSign) {
        float sign = vsSlot->meshSign;
        [enc setFragmentBytes:&sign length:sizeof(sign) atIndex:14];
        bindings->meshSign = vsSlot->meshSign;
    }
    if (ps && ps->has_mip_bias) {
        BOOL isWorldPass = !nativeDraw && dsvSlot && dsvSlot->texture &&
                           (uint32_t)dsvSlot->texture.width >= self->_rt.display_width;
        float bias = (self->_temporal.enabled && self->_temporal.scalerReady && isWorldPass)
            ? self->_temporal.mipBias : 0.0f;
        if (!bindings->hasMipBias || bindings->mipBias != bias) {
            bindings->hasMipBias = 1;
            bindings->mipBias = bias;
            [enc setFragmentBytes:&bias length:sizeof(bias) atIndex:15];
        } else {
            ++bindings->skipped;
        }
    }
    uint32_t mask = vertexStreams;
    while (mask) {
        unsigned i = (unsigned)__builtin_ctz(mask);
        mask &= mask - 1u;
        __unsafe_unretained PSMetalD3D11Slot *vb = slotOf(self, st->vb[i]);
        if (vb && vb->buffer) {
            int diff = PSVertexBindChanged(bindings, i, vb->bindingStamp, st->vb_offset[i]);
            if (diff == PS_BIND_BUFFER)
                [enc setVertexBuffer:vb->buffer offset:st->vb_offset[i] atIndex:16u + i];
            else if (diff == PS_BIND_OFFSET)
                [enc setVertexBufferOffset:st->vb_offset[i] atIndex:16u + i];
        } else if (bindings->vb[i]) {
            bindings->vb[i] = 0;
            [enc setVertexBuffer:nil offset:0 atIndex:16u + i];
        }
    }
    // Each encoder starts with empty bindings. Its first bind already marks
    // the parent resource as read for the entire command buffer.
    bindStageSrvs(self, enc, bindings, 0u, vs, st->vs_srv, nil);
    bindStageSrvs(self, enc, bindings, 1u, ps, st->ps_srv, overrideSrv0);
    bindStageSamplers(self, enc, bindings, 0u, vs, st->vs_sampler);
    bindStageSamplers(self, enc, bindings, 1u, ps, st->ps_sampler);

    __unsafe_unretained PSMetalD3D11Slot *ib = args->indexed ? slotOf(self, st->ib) : nil;
    if (args->indexed && (!ib || !ib->buffer)) return;
    if (self->_activeOcclusion) {
        __unsafe_unretained PSMetalD3D11Slot *qs = slotOf(self, self->_activeOcclusion);
        if (qs) {
            qs->visDrew = 1;
            qs->visBatchSeq = self->_batchSeq;
        }
    }
    if (args->indexed) {
        NSUInteger idxType = (st->ib_format == PS_FMT_R32_UINT) ? MTLIndexTypeUInt32 : MTLIndexTypeUInt16;
        NSUInteger elemSz = (idxType == MTLIndexTypeUInt32) ? 4u : 2u;
        [enc drawIndexedPrimitives:primitive indexCount:args->count indexType:idxType
                       indexBuffer:ib->buffer indexBufferOffset:st->ib_offset + (NSUInteger)args->start * elemSz
                     instanceCount:args->instance_count baseVertex:args->base_vertex baseInstance:args->start_instance];
    } else {
        [enc drawPrimitives:primitive vertexStart:args->start vertexCount:args->count
              instanceCount:args->instance_count baseInstance:args->start_instance];
    }
    if (motionPS && args->count && args->instance_count) {
        self->_objectsWritten = 1;
        if (vsSlot->meshSign < 0) ++self->_temporal.stats.skinnedDraws;
        else ++self->_temporal.stats.rigidDraws;
    }
    if (nativeDraw && args->count && args->instance_count) {
        if (!color->nativeStamp) {
            color->nativeStamp = ++self->_bindingSerial;
            color->nativeWorldFrame = 0;
        }
        if (overrideSrv0) {
            self->_temporal.resolvedThisFrame = 1u;
            ++self->_temporal.stats.temporalResolves;
        }
        if (overrideSrv0 || samplesWorld) color->nativeWorldFrame = self->_temporal.frameIndex;
        if (ps->shader_role == PS_DXBC_ROLE_UI_PS) ++self->_temporal.stats.nativeUIDraws;
    }
}

void ps_metal_backend_bind(PSD3D11Backend *bk) {
    bk->create_buffer       = bkCreateBuffer;
    bk->create_tex1d        = bkCreateTex1D;
    bk->create_tex2d        = bkCreateTex2D;
    bk->create_tex3d        = bkCreateTex3D;
    bk->create_view         = bkCreateView;
    bk->create_input_layout = bkCreateInputLayout;
    bk->create_blend_state  = bkCreateBlendState;
    bk->create_ds_state     = bkCreateDSState;
    bk->create_rs_state     = bkCreateRSState;
    bk->create_sampler      = bkCreateSampler;
    bk->destroy_object      = bkDestroyObject;
    bk->update_subresource  = bkUpdateSubresource;
    bk->map_resource        = bkMapResource;
    bk->unmap_resource      = bkUnmapResource;
    bk->copy_resource       = bkCopyResource;
    bk->copy_subresource    = bkCopySubresource;
    bk->clear_rtv           = bkClearRTV;
    bk->clear_dsv           = bkClearDSV;
    bk->begin_query         = bkBeginQuery;
    bk->end_query           = bkEndQuery;
    bk->get_query_data      = bkGetQueryData;
    bk->draw                = bkDraw;
}
