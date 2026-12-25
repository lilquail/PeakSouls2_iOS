// Exercise the real Win64 ABI in a temporary directory, without a game or Steam session.
#include "../src/recomp/recomp_win32.c"
#include "../src/recomp/recomp_files.c"
#include "../src/recomp/recomp_input.c"
#include "../src/recomp/recomp_steam.c"
#include "../src/recomp/recomp_d3d_bridge.c"
#include "../src/recomp/recomp_fmod.c"
#include "../src/graphics/texture_bc.h"
#include "../src/graphics/metal_blend.h"
#include "../src/graphics/frame_timing.h"
#include "../src/graphics/metal_cache.h"
#include "../src/graphics/metal_pass.h"
#include "../src/graphics/render_size.h"
#include <assert.h>

// Synthetic branch targets let us test dispatch without a mapped game image.
static void count_jump(CPU *c) { ++c->rax; }
const GFunc gfuncs[]={{0x140000100ULL,count_jump},{0x140000125ULL,count_jump}};
const GSection gsections[1]={0};
const GImport gimports[1]={0};
const int ngfuncs=2, ngsections=0, ngimports=0;
const uint64_t gimage_base=0x140000000ULL, gimage_size=0x1000, gentry=0;
const uint64_t gtls_start=0,gtls_end=0,gtls_index=0;
#define PTR(x) ((uint64_t)(uintptr_t)(x))
#define ROAM L"C:\\Users\\Player\\AppData\\Roaming\\"
#define PROFILE ROAM L"DarkSoulsII\\00000001"
#define K(f) I_kernel32_dll_##f(&c)
#define W(f) I_ws2_32_dll_##f(&c)

void call_ind_tail(CPU *c);
void rt_arxan_ret_tail(CPU *c);
void rt_arxan_ret(CPU *c,uint64_t target);

static void test_shared_return(void) {
    uint64_t stack[4]={0};
    CPU c={0};
    c.resume_at=c.ret_target=gfuncs[1].addr;
    c.resume_rsp=c.rsp=PTR(stack+1);
    // At the original depth the caller resumes the continuation itself.
    call_ind_tail(&c);
    call_ind_slow(&c,c.ret_target);
    rt_arxan_ret_tail(&c);
    rt_arxan_ret(&c,c.ret_target);
    assert(!c.rax && c.rsp==PTR(stack+1));
    // A branch to that address from a nested frame must still execute.
    c.rsp-=8;
    call_ind_tail(&c);
    call_ind_slow(&c,c.ret_target);
    rt_arxan_ret_tail(&c);
    rt_arxan_ret(&c,c.ret_target);
    assert(c.rax==4 && c.rsp==PTR(stack));
    c.rsp=c.resume_rsp;
    c.ret_target=gfuncs[0].addr;
    call_ind_tail(&c);
    assert(c.rax==5 && c.resume_at==gfuncs[1].addr);

    // Per-thread L1 return-site cache in rt_arxan_ret_tail caches verified call-return VAs (0xdead0001 sentinel).
    static PSRecompThreadState ts;
    memset(&ts, 0, sizeof ts);
    c.thread = &ts;
    c.resume_at = 0;
    c.ret_target = 0xdead0001ULL;
    rt_arxan_ret_tail(&c);
    uint32_t rslot = ((uint32_t)(0xdead0001ULL >> 1) ^ (uint32_t)(0xdead0001ULL >> 12)) & (PS_RET_CACHE_SIZE - 1u);
    assert(ts.ret_ok_cache[rslot] == 0xdead0001ULL && c.rax == 5);
    rt_arxan_ret_tail(&c);
    assert(c.rax == 5);
}

typedef struct { uint64_t hs[2]; unsigned count,all; } WaitArgs;
static DWORD WINAPI run_wait(void *p) {
    WaitArgs *args=p;
    return wait_handles_impl(args->count,args->hs,args->all,3000,NULL,GetCurrentThreadId(),0);
}

static void await_waiters(unsigned expected) {
    DWORD start=GetTickCount();
    for (;;) {
        unsigned count=0;
        ps_mutex_lock(&g_sync_lock);
        for (PendingWait *w=pending_waits; w; w=w->next)
            if (w->result==0x102u) ++count;
        ps_mutex_unlock(&g_sync_lock);
        if (count==expected) return;
        assert(GetTickCount()-start<2000);
        Sleep(1);
    }
}

static void test_pulse(int manual) {
    CPU c={0};
    c.rdx=manual; K(CreateEventW); uint64_t ev=c.rax;
    c.rcx=ev; K(PulseEvent); assert(c.rax);
    assert(wait_handles_impl(1,&ev,0,0,NULL,1,0)==WAIT_TIMEOUT);
    c.rdx=1; K(CreateEventW); uint64_t other=c.rax;
    WaitArgs args={{other,ev},2,0};
    HANDLE threads[2];
    for (int i=0;i<2;++i) {
        threads[i]=CreateThread(NULL,0,run_wait,&args,0,NULL);
        assert(threads[i]);
    }
    await_waiters(2);
    c.rcx=ev; K(PulseEvent); assert(c.rax);
    await_waiters(manual ? 0 : 1);
    if (!manual) K(PulseEvent);
    assert(WaitForMultipleObjects(2,threads,TRUE,3000)==WAIT_OBJECT_0);
    for (int i=0;i<2;++i) {
        DWORD code;
        assert(GetExitCodeThread(threads[i],&code) && code==1);
        CloseHandle(threads[i]);
    }
    args.all=1;
    HANDLE all=CreateThread(NULL,0,run_wait,&args,0,NULL);
    await_waiters(1);
    c.rcx=ev; K(PulseEvent);
    c.rcx=other; K(SetEvent);
    c.rcx=ev; K(PulseEvent);
    DWORD code;
    assert(WaitForSingleObject(all,3000)==WAIT_OBJECT_0 && GetExitCodeThread(all,&code) && code==0);
    CloseHandle(all);
    assert(wait_handles_impl(1,&ev,0,0,NULL,1,0)==WAIT_TIMEOUT);
    c.rcx=ev; K(CloseHandle);
    c.rcx=other; K(CloseHandle);
}

static void test_targeted_waits(void) {
    CPU c={0};
    c.rdx=0; c.r8=3; K(CreateSemaphoreW); uint64_t sem=c.rax;
    c.rdx=1; c.r8=0; K(CreateEventW); uint64_t gate=c.rax;
    c.rdx=0; K(CreateEventW); uint64_t unrelated=c.rax;
    WaitArgs args[5]={{{sem,gate},2,1},{{sem},1,0},{{sem},1,0},{{sem},1,0},{{unrelated},1,0}};
    HANDLE threads[5];
    for (unsigned i=0;i<5;i++) {
        threads[i]=CreateThread(NULL,0,run_wait,&args[i],0,NULL);
        assert(threads[i]);
        await_waiters(i+1);
    }

    // A blocked wait-all must not take permits from ready waiters.
    c.rcx=sem; c.rdx=2; c.r8=0; K(ReleaseSemaphore);
    assert(WaitForMultipleObjects(2,threads+1,TRUE,2000)==WAIT_OBJECT_0);
    await_waiters(3);
    assert(wait_handles_impl(1,&sem,0,1,NULL,1,0)==WAIT_TIMEOUT);
    c.rcx=gate; K(SetEvent);
    c.rcx=sem; K(ReleaseSemaphore);
    assert(WaitForSingleObject(threads[0],2000)==WAIT_OBJECT_0);
    assert(WaitForSingleObject(threads[3],2000)==WAIT_OBJECT_0);
    await_waiters(1);
    c.rcx=unrelated; K(SetEvent); K(ResetEvent);
    assert(WaitForMultipleObjects(5,threads,TRUE,2000)==WAIT_OBJECT_0);
    for (unsigned i=0;i<5;i++) {
        DWORD code;
        assert(GetExitCodeThread(threads[i],&code) && code==0);
        CloseHandle(threads[i]);
    }
    assert(!pending_waits && wait_tail==&pending_waits);
    c.rcx=sem; K(CloseHandle);
    c.rcx=gate; K(CloseHandle);
    c.rcx=unrelated; K(CloseHandle);
}

static void test_metal_cache(void) {
    static PSPsoCache c;
    PSPsoKey k = {.vs=1, .blend=3, .rtv_fmt={80}};
    uint32_t strides[15] = {32, 64, 16};
    PSPsoSetInputs(&k, 2, 5, strides);
    for (unsigned i=1; i<=512; ++i) {
        k.ps = 10+i;
        assert(!PSPsoFind(&c, &k));
        assert(PSPsoInsert(&c, &k) == i);
    }
    strides[1] = 128; // stream 1 is left over from an unrelated layout
    PSPsoSetInputs(&k, 2, 5, strides);
    for (unsigned pass=0; pass<10; ++pass) {
        for (unsigned i=1; i<=512; ++i) {
            k.ps = 10+i;
            assert(PSPsoFind(&c, &k) == i);
        }
    }
    assert(c.builds==512 && !c.evictions && c.hits==5120);
    PSPsoKey diffStride = k;
    diffStride.strides[2] = 48;
    assert(PSPsoBucket(&diffStride)!=PSPsoBucket(&k) && !PSPsoFind(&c, &diffStride));
    // Construct a distinct key that collides in the same bucket to exercise chaining & removal.
    PSPsoKey other = k;
    other.ps = 50000;
    while (PSPsoBucket(&other) != PSPsoBucket(&k)) ++other.ps;
    assert(PSPsoBucket(&other)==PSPsoBucket(&k) && !PSPsoFind(&c, &other));
    unsigned collision = PSPsoInsert(&c, &other);
    assert(PSPsoFind(&c, &k)==512 && PSPsoFind(&c, &other)==collision);
    PSPsoRemove(&c, 512);
    assert(!PSPsoFind(&c, &k) && PSPsoFind(&c, &other)==collision);
    assert(PSPsoInsert(&c, &k)==512);
    for (unsigned i=c.count+1; i<=PS_PSO_CACHE_MAX; ++i) {
        k.ps = 10+i;
        assert(PSPsoInsert(&c, &k)==i);
    }
    k.ps = 11;
    assert(PSPsoFind(&c, &k)==1);
    k.ps = 12345;
    assert(PSPsoInsert(&c, &k)==2 && c.evictions==1);
    k.ps = 12;
    assert(!PSPsoFind(&c, &k));
    k.ps = 11;
    assert(PSPsoFind(&c, &k)==1 && c.count==PS_PSO_CACHE_MAX);
    for (unsigned i=1; i<=c.used; ++i) PSPsoRemove(&c, i);
    assert(!c.count && !c.newest && !c.oldest && !PSPsoFind(&c, &k));

    // Canonical content deduplication for input layouts, blend states, active VS streams & stencil attachment
    static PSLayoutCache lc;
    static PSBlendCache bc;
    PSD3D11InputLayoutDesc il1 = {.Count = 2, .Elements = {
        {.SemanticName = "POSITION", .SemanticIndex = 0, .Format = 2, .InputSlot = 0},
        {.SemanticName = "TEXCOORD", .SemanticIndex = 0, .Format = 16, .InputSlot = 2},
    }};
    PSD3D11InputLayoutDesc il1_dup = il1;
    PSD3D11InputLayoutDesc il2 = il1;
    il2.Elements[1].InputSlot = 1;
    uint32_t lid1 = PSLayoutIntern(&lc, &il1);
    assert(lid1 == 1 && PSLayoutIntern(&lc, &il1_dup) == lid1);
    assert(PSLayoutIntern(&lc, &il2) == 2 && lc.count == 2);

    PSDxbcShaderInfo depthOnlyVs = {.vs_input_count = 1, .vs_inputs = {{.name = "position", .semantic_index = 0}}};
    PSDxbcShaderInfo texturedVs = {.vs_input_count = 2, .vs_inputs = {{.name = "Position"}, {.name = "texcoord"}}};
    PSVertexStreams depthStreams = {0}, texturedStreams = {0};
    assert(PSPsoActiveInputMask(&depthStreams, &lc, lid1, &depthOnlyVs) == 1u);
    assert(PSPsoActiveInputMask(&texturedStreams, &lc, lid1, &texturedVs) == 5u);
    assert(PSPsoActiveInputMask(&depthStreams, &lc, lid1, &depthOnlyVs) == 1u);
    // Keep shader matches across stride changes, then switch the same VS to a different layout.
    PSPsoKey vertexKey = {0};
    strides[2] = 48;
    PSPsoSetInputs(&vertexKey, lid1, PSPsoActiveInputMask(&texturedStreams, &lc, lid1, &texturedVs), strides);
    assert(vertexKey.strides[0] == 32 && !vertexKey.strides[1] && vertexKey.strides[2] == 48);
    PSPsoSetInputs(&vertexKey, 2, PSPsoActiveInputMask(&texturedStreams, &lc, 2, &texturedVs), strides);
    assert(vertexKey.strides[1] == 128 && !vertexKey.strides[2]);
    assert(!PSPsoActiveInputMask(&texturedStreams, &lc, 0, &texturedVs));
    assert(!PSPsoActiveInputMask(&texturedStreams, &lc, lc.count + 1, &texturedVs));
    assert(PSPsoActiveInputMask(&texturedStreams, &lc, lid1, &texturedVs) == 5u);

    PSD3D11BlendDesc bd1 = {.IndependentBlendEnable = 0, .RenderTarget = {{.BlendEnable = 1, .RenderTargetWriteMask = 15}}};
    PSD3D11BlendDesc bd1_noise = bd1;
    bd1_noise.RenderTarget[3].BlendEnable = 1; // ignored when IndependentBlendEnable == 0
    uint32_t bid1 = PSBlendIntern(&bc, &bd1);
    assert(bid1 == 1 && PSBlendIntern(&bc, &bd1_noise) == bid1 && bc.count == 1);

    PSPsoKey depthOnlyKey = {.vs = 1, .ps = 2, .dsv_fmt = 260, .stencil_fmt = 0};
    PSPsoKey stencilKey = depthOnlyKey;
    stencilKey.stencil_fmt = 260;
    assert(PSPsoBucket(&depthOnlyKey) != PSPsoBucket(&stencilKey));

    // Odd-sized uploads must leave the next constant snapshot aligned.
    // A failed allocation leaves both the cursor and the last offset intact.
    uint32_t used=0, offset=123;
    assert(PSStageReserve(&used, 17, &offset) && !offset && used==32);
    assert(PSStageReserve(&used, 64, &offset) && offset==32 && used==96);
    assert(!PSStageReserve(&used, PS_STAGE_SLAB_BYTES-95, &offset) && used==96 && offset==32);
    assert(PSStageReserve(&used, PS_STAGE_SLAB_BYTES-96, &offset) && offset==96);
    assert(used==PS_STAGE_SLAB_BYTES && !PSStageReserve(&used, 1, &offset));
    used=0;
    assert(!PSStageReserve(&used, UINT32_MAX, &offset) && !PSStageReserve(&used, 0, &offset));
    assert(PSStageReserve(&used, 16, &offset) && !offset && used==16);

    PSBufferPool p={0};
    assert(!PSBufferReturn(&p,0) && !PSBufferReturn(&p,PS_BUF_SINGLE_MAX+1));
    for (unsigned i=1; i<=PS_BUF_POOL_MAX; ++i) assert(PSBufferReturn(&p, ((i & 63u) + 1u) * 16u)==i);
    assert(!PSBufferReturn(&p, 16) && !PSBufferTake(&p, 15));
    for (unsigned i=1; i<=PS_BUF_POOL_MAX; ++i) assert(PSBufferTake(&p, ((i & 63u) + 1u) * 16u)!=0);
    assert(!p.bytes && !PSBufferTake(&p, 16));
    for (unsigned i=0; i<PS_BUF_POOL_BYTES/PS_BUF_SINGLE_MAX; ++i)
        assert(PSBufferReturn(&p, PS_BUF_SINGLE_MAX));
    assert(!PSBufferReturn(&p, 16) && PSBufferTake(&p, PS_BUF_SINGLE_MAX));
    assert(PSBufferReturn(&p, 16));

    PSEncoderBindings b={0};
    assert(PSBindChanged(&b,&b.cb[0][1],2) && !PSBindChanged(&b,&b.cb[0][1],2));
    assert(PSBindChanged(&b,&b.cb[1][1],2)); // other shader stage
    assert(PSBindChanged(&b,&b.cb[0][1],3)); // renamed storage
    assert(PSBindChanged(&b,&b.cb[0][1],1)); // restore default
    assert(PSCbBindChanged(&b,0,2,10,0x1000u,64)==PS_BIND_BUFFER);
    assert(PSCbBindChanged(&b,0,2,10,0x1000u,64)==PS_BIND_UNCHANGED);
    assert(PSCbBindChanged(&b,0,2,11,0x1000u,128)==PS_BIND_OFFSET);
    assert(PSCbBindChanged(&b,0,2,12,0x2000u,0)==PS_BIND_BUFFER);
    assert(PSVertexBindChanged(&b,0,9,16)==PS_BIND_BUFFER);
    assert(PSVertexBindChanged(&b,0,9,16)==PS_BIND_UNCHANGED);
    assert(PSVertexBindChanged(&b,0,9,32)==PS_BIND_OFFSET && b.skipped==3);
    assert(PSVertexBindChanged(&b,0,10,64)==PS_BIND_BUFFER); // renamed on discard
    b.vb[0]=0; // unbound
    assert(PSVertexBindChanged(&b,0,10,128)==PS_BIND_BUFFER);

    // Inline Wide UI layout resolution & stats
    g_ps_ui_wide = 0;
    assert(PSUIResolveInline(0) == 0 && PSRecompUILayoutStats().centered == 0);
    g_ps_ui_wide = 1;
    assert(PSUIResolveInline(0) == PS_UI_CENTER);
    assert(PSUIResolveInline(PS_UI_LEFT) == PS_UI_LEFT);
    assert(PSUIResolveInline(PS_UI_BLEED) == 0);
    assert(PSRecompUILayoutStats().centered == 1 && PSRecompUILayoutStats().left == 1 && PSRecompUILayoutStats().bleed == 1);
    g_ps_ui_wide = 0;
}

static void test_frame_timing(void) {
    PSTimingSeries t={0};
    assert(!PSTimingSummarize(&t).mean);
    PSTimingTick(&t,10.0);
    PSTimingTick(&t,9.0);
    PSTimingTick(&t,10.0);
    PSTimingTick(&t,10.050);
    assert(t.count==1 && PSTimingSummarize(&t).over25==1);
    for (unsigned i=0;i<PS_TIMING_WINDOW;i++)
        PSTimingAdd(&t,i<12 ? 0.033 : 0.016);
    PSTimingSummary s=PSTimingSummarize(&t);
    assert(t.count==240 && s.over25==12 && s.p95==16 && s.max==33);
    assert(s.mean>16.84 && s.mean<16.86);

    PSFrameTiming frames={0};
    PSTimingSubmit(&frames, 1, (PSFrameCost){.draws=1});
    PSTimingThermal(&frames, 0);
    PSTimingSubmit(&frames, 1.5, (PSFrameCost){.draws=800});
    PSTimingSubmit(&frames, 1.5, (PSFrameCost){.draws=5});
    assert(frames.submitted.count==1 && PSTimingWorst(&frames).draws==800);
    frames.submitted.previous=0;
    PSTimingSubmit(&frames, 30, (PSFrameCost){.draws=999});
    PSTimingThermal(&frames, 2);
    assert(frames.activeSeconds == 0.5 && frames.firstSerious == 0.5);
    assert(frames.submitted.count==1 && PSTimingWorst(&frames).draws==800);
    for (unsigned i=1; i<=PS_TIMING_WINDOW; ++i)
        PSTimingSubmit(&frames, 30+i*0.016+(i>=20 ? 0.1 : 0), (PSFrameCost){.draws=i});
    assert(PSTimingWorst(&frames).draws==20);
    assert(frames.bursts==2 && frames.hitches[1].peak.draws==800);
    PSTimingThermal(&frames, 3);
    PSTimingThermal(&frames, 4);
    assert(frames.thermalSamples[0]==1 && !frames.thermalSamples[1]);
    assert(frames.thermalSamples[2]==1 && frames.thermalSamples[3]==1 && frames.firstSerious==0.5);
    PSFrameTiming hotStart={0};
    PSTimingThermal(&hotStart, 3);
    hotStart.activeSeconds=10;
    PSTimingThermal(&hotStart, 2);
    assert(hotStart.firstSerious==0);

    // Let a streaming burst straddle the ring wrap. Its longest frame has
    // no reads itself, but follows archive traffic and texture creation.
    PSFrameTiming travel={0};
    double now=1;
    PSTimingSubmit(&travel,now,(PSFrameCost){0});
    for (unsigned i=1;i<=240;++i)
        PSTimingSubmit(&travel,now+=0.016,(PSFrameCost){
            .archiveBytes=i==120 ? 999 : i==240 ? 65536 : 0,.textures=i==239 ? 3u : 0u});
    PSTimingSubmit(&travel,now+=0.04,(PSFrameCost){.scene=1,.archiveBytes=32});
    PSTimingSubmit(&travel,now+=0.08,(PSFrameCost){.scene=1,.draws=123,.newBuffers=7});
    PSTimingSubmit(&travel,now+=0.05,(PSFrameCost){.scene=1,.draws=345});
    assert(travel.bursts==1 && travel.hitches[0].slowFrames==3);
    assert(travel.scenePeak.frame==243 && travel.scenePeak.peak.draws==123);
    assert(travel.scenePeak.priorBytes==65568 && travel.scenePeak.priorTextures==3);
    assert(!travel.scenePeak.peak.archiveBytes && travel.hitches[0].peak.newBuffers==7);
    for (unsigned i=0;i<5;++i) {
        for (unsigned j=0;j<70;++j) PSTimingSubmit(&travel,now+=0.016,(PSFrameCost){0});
        PSTimingSubmit(&travel,now+=0.10,(PSFrameCost){.scene=1,.draws=500+i});
    }
    assert(travel.bursts==6 && travel.hitches[0].peak.draws==504);
    assert(travel.hitches[3].peak.draws==501 && travel.scenePeak.frame==243);
    PSTimingSubmit(&travel,now+=0.016,(PSFrameCost){.archiveBytes=1024});
    travel.submitted.previous=0;
    PSTimingSubmit(&travel,now+=120,(PSFrameCost){.archiveBytes=4096});
    PSTimingSubmit(&travel,now+=0.12,(PSFrameCost){.scene=1});
    assert(travel.bursts==7 && !travel.hitches[0].priorBytes && travel.scenePeak.frame==243);
}

static void test_cursor(void) {
    CPU c={0};
    PSRecompThreadState state={0};
    int32_t point[2]={0};
    c.thread=&state;
    c.rcx=PTR(point);
    I_user32_dll_GetCursorPos(&c);
    assert(c.rax && point[0]==640 && point[1]==360);
    point[0]=-9; point[1]=900;
    c.rcx=MAIN_HWND; c.rdx=PTR(point);
    I_user32_dll_ClientToScreen(&c);
    assert(c.rax && point[0]==-9 && point[1]==900);
    I_user32_dll_ScreenToClient(&c);
    assert(c.rax && point[0]==-9 && point[1]==900);
    c.rcx=(uint32_t)point[0]; c.rdx=point[1];
    I_user32_dll_SetCursorPos(&c);
    assert(c.rax);
    c.rcx=PTR(point);
    I_user32_dll_GetCursorPos(&c);
    assert(c.rax && point[0]==0 && point[1]==719);
    c.rcx=101; c.rdx=67;
    I_user32_dll_SetCursorPos(&c);
    c.rcx=PTR(point);
    I_user32_dll_GetCursorPos(&c);
    assert(c.rax && point[0]==101 && point[1]==67);
    c.rcx=0; c.rdx=PTR(point);
    I_user32_dll_ClientToScreen(&c);
    assert(!c.rax && state.last_error==1400);
    c.rcx=MAIN_HWND; c.rdx=0;
    I_user32_dll_ClientToScreen(&c);
    assert(!c.rax && state.last_error==87);
    c.rcx=640; c.rdx=360;
    I_user32_dll_SetCursorPos(&c);
}

static void reject_window_resize(CPU *callback) {
    assert(callback->rcx == MAIN_HWND && callback->rdx == 5 && callback->r8 == 0);
    assert(callback->r9 == (1495u | (687u << 16)));
    uint32_t rect[4];
    callback->rdx = PTR(rect);
    I_user32_dll_GetClientRect(callback);
    assert(rect[2] == 1495 && rect[3] == 687);
    // The old frame remains valid until Scholar recreates the swapchain.
    assert(g_d3d_rt_ptr->display_width == 2622 && g_d3d_rt_ptr->display_height == 1206);
}

static void test_render_size(void) {
    PSRenderSize fit = PSNativeRenderSize(1206,2622,1,PS_FIT);
    PSRenderSize wide = PSNativeRenderSize(2622,1206,1,PS_WIDE);
    PSRenderSize half = PSChooseRenderSize(wide,PS_HALF,0);
    PSRenderSize fill = PSNativeRenderSize(1206,2622,1,PS_FILL);
    PSRenderSize portraitNative = PSNativeRenderSize(2622,1206,0,PS_WIDE);
    PSRenderSize portrait = PSChooseRenderSize(portraitNative,PS_HALF,0);
    assert(fit.width == 2144 && fit.height == 1206);
    assert(wide.width == 2622 && wide.height == 1206);
    assert(half.width == 1311 && half.height == 603);
    // Wide at 50% must retain odd physical pixel sizes after a view resize.
    assert(!PSMetalDrawableMatches(half.width, half.height, 2850, 1311));
    assert(!PSMetalDrawableMatches(half.width, half.height, 1312, 603));
    assert(!PSMetalDrawableMatches(half.width, half.height, 1311, 604));
    assert(PSMetalDrawableMatches(half.width, half.height, 1311, 603));
    assert(fill.width == 2622 && fill.height == 1475);
    assert(portrait.mode == PS_FIT && portrait.width == 800 && portrait.height == 450);
    assert(PSChooseRenderSize(fit,PS_TWO_THIRDS,0).height == 804);
    assert(PSChooseRenderSize(wide,PS_THREE_QUARTERS,0).width == 1967);
    assert(PSNativeRenderSize(0,0,1,PS_WIDE).height == 720);
    assert(PSChooseRenderSize(fit,99,0).width == 1280);
    assert(PSNativeRenderSize(2048,1536,1,PS_WIDE).mode == PS_FIT);
    assert(PSMinimumRenderPercent(wide) == 38 && PSMinimumRenderPercent(portraitNative) == 67);
    assert(PSRenderPercent(wide, 2) == 38 && PSRenderPercent(wide, 105) == 100);
    assert(PSSameRenderSize(PSChooseRenderSize(wide,PS_CUSTOM,100),wide));
    assert(PSSameRenderSize(PSChooseRenderSize(wide,PS_CUSTOM,50),half));
    PSRenderSize custom = PSChooseRenderSize(wide,PS_CUSTOM,57);
    assert(custom.width == 1495 && custom.height == 687 && custom.mode == PS_WIDE);
    for (unsigned percent = 1; percent <= 100; ++percent) {
        PSRenderSize ps = PSChooseRenderSize(portraitNative, PS_CUSTOM, percent);
        assert(ps.width >= 800 && ps.height >= 450 && ps.mode == PS_FIT);
        assert(!PSUIWide(ps.width, ps.height));
        ps = PSChooseRenderSize(fit, PS_CUSTOM, percent);
        assert(!PSUIWide(ps.width, ps.height));
        ps = PSChooseRenderSize(wide, PS_CUSTOM, percent);
        assert(PSUIWide(ps.width, ps.height));
    }

    CPU c={0};
    uint32_t rect[4]={0}, point[2]={0};
    uint8_t windowed=0;
    g_d3d_rt_ptr->display_width = wide.width;
    g_d3d_rt_ptr->display_height = wide.height;
    ps_recomp_init_window();
    c.rcx=PTR(point);
    I_user32_dll_GetCursorPos(&c);
    assert(point[0]==1311 && point[1]==603);
    c.rcx=MAIN_HWND; c.rdx=PTR(rect);
    I_user32_dll_GetClientRect(&c);
    assert(rect[2]==2622 && rect[3]==1206);
    c.rcx=0; I_user32_dll_GetSystemMetrics(&c); assert(c.rax==2622);
    c.rcx=1; I_user32_dll_GetSystemMetrics(&c); assert(c.rax==1206);
    c.rdx=PTR(point); c.r8=PTR(point+1); c.r9=PTR(&windowed);
    scholar_window_size(&c);
    assert(c.rax && windowed && point[0]==2622 && point[1]==1206);
    // Only the window thread may deliver WM_SIZE. A rejected change must
    // restore the previous client area and leave the queue usable.
    uint64_t stack[64] = {0};
    PSRecompThreadState state = {.tid=5};
    c.thread = &state;
    c.rsp = PTR(stack+64);
    g_window_tid = 6;
    g_window_proc = PSRecompHostFn(reject_window_resize,"test WM_SIZE");
    g_d3d_rt_ptr->fixed_display = 1;
    assert(!PSD3D11RequestDisplaySize(g_d3d_rt_ptr, 799, 450));
    assert(PSD3D11RequestDisplaySize(g_d3d_rt_ptr, custom.width, custom.height));
    assert(!PSD3D11RequestDisplaySize(g_d3d_rt_ptr, 1280, 720));
    I_user32_dll_PeekMessageW(&c);
    assert(g_d3d_rt_ptr->display_request);
    state.tid = 6;
    I_user32_dll_PeekMessageW(&c);
    assert(!g_d3d_rt_ptr->display_request && c.rsp == PTR(stack+64));
    c.rdx=PTR(rect);
    I_user32_dll_GetClientRect(&c);
    assert(rect[2]==2622 && rect[3]==1206);
    g_d3d_rt_ptr->fixed_display = 0;
    g_d3d_rt_ptr->display_width = 1280;
    g_d3d_rt_ptr->display_height = 720;
    ps_recomp_init_window();
}

static unsigned locale_calls;
static void check_locale(CPU *c) {
    assert(!wcscmp((WCHAR *)(uintptr_t)c->rcx,L"00000409"));
    ++locale_calls;
    c->rax=0;
}

static void test_file_offsets(void) {
    CPU c={0};
    PSRecompThreadState state={0};
    uint64_t stack[8]={0};
    c.thread=&state; c.rsp=PTR(stack);
    WCHAR name[260],second[260];
    c.rcx=PTR(L"C:\\Temp\\"); c.rdx=PTR(L"abcdef"); c.r9=PTR(name);
    K(GetTempFileNameW);
    assert(c.rax && !wcsncmp(name,L"C:\\Temp\\abc",11));
    c.r9=PTR(second); K(GetTempFileNameW);
    assert(c.rax && wcscmp(name,second));
    c.rcx=PTR(second); K(DeleteFileW); assert(c.rax);
    c.rcx=PTR(L"C:\\Temp"); c.rdx=PTR(L"abc"); c.r8=0x9abc;
    K(GetTempFileNameW); assert(c.rax==0x9abc && !wcscmp(second,L"C:\\Temp\\abc9ABC.tmp"));
    c.rcx=PTR(second); K(GetFileAttributesW); assert(c.rax==0xffffffffu);
    c.rcx=PTR(L"C:\\Game"); c.r8=0; K(GetTempFileNameW); assert(!c.rax);
    c.rcx=0; c.rdx=0; c.r8=0; c.r9=0;
    K(CreateEventW); uint64_t ev=c.rax;
    stack[5]=OPEN_EXISTING; stack[6]=FILE_FLAG_OVERLAPPED;
    c.rcx=PTR(name); c.rdx=GENERIC_READ|GENERIC_WRITE; K(CreateFileW);
    uint64_t file=c.rax; assert(file!=~0ULL);
    OVERLAPPED ov={0}; ov.hEvent=(HANDLE)(uintptr_t)ev;
    uint32_t n=0;
    stack[5]=PTR(&ov);
    c.rcx=file; c.rdx=PTR("CD"); c.r8=2; c.r9=PTR(&n);
    ov.Offset=2; K(WriteFile); assert(c.rax && n==2 && !ov.Internal && ov.InternalHigh==2);
    assert(wait_handles_impl(1,&ev,0,0,NULL,1,0)==0);
    ov.Offset=0; c.rdx=PTR("AB"); K(WriteFile); assert(c.rax);
    ov.Offset=ov.OffsetHigh=0xffffffffu; c.rdx=PTR("EF"); K(WriteFile); assert(c.rax);
    c.rdx=PTR(&ov); c.r8=PTR(&n); c.r9=0; n=0;
    K(GetOverlappedResult); assert(c.rax && n==2);
    c.rdx=0; c.r8=0; c.r9=FILE_CURRENT; K(SetFilePointer); assert(!c.rax);
    char data[6]={0};
    ov.Offset=ov.OffsetHigh=0; c.rdx=PTR(data); c.r8=sizeof data; c.r9=PTR(&n);
    K(ReadFile); assert(c.rax && n==6 && !memcmp(data,"ABCDEF",6));
    K(CloseHandle); c.rcx=ev; K(CloseHandle);
    c.rcx=PTR(name); K(DeleteFileW); assert(c.rax);
}

static void test_archive_reads(void) {
    enum { chunk=65536 };
    uint64_t offset=0;
    GuestHandle plan={.archive=1,.size=8*chunk+64};
    assert(!ps_archive_hint(&plan,chunk,&offset));
    assert(ps_archive_hint(&plan,chunk,&offset)==4*chunk && offset==2*chunk);
    assert(!ps_archive_hint(&plan,chunk,&offset));
    assert(!ps_archive_hint(&plan,chunk,&offset));
    assert(ps_archive_hint(&plan,chunk,&offset)==2*chunk+64 && offset==6*chunk);
    assert(ps_seek_guest_file(&plan,42,SEEK_SET)==42);
    assert(!ps_archive_hint(&plan,chunk,&offset) && !plan.advised_end);
    plan.advice_disabled=1;
    assert(!ps_archive_hint(&plan,chunk,&offset));
    assert(ps_seek_guest_file(&plan,INT64_MAX,SEEK_SET)==INT64_MAX);
    assert(ps_seek_guest_file(&plan,1,SEEK_CUR)==-1 && plan.cursor==INT64_MAX);
    assert(ps_seek_guest_file(&plan,INT64_MIN,SEEK_CUR)==-1 && plan.cursor==INT64_MAX);

    FILE *fixture=fopen("Game/test.BDT","wb");
    assert(fixture);
    for (unsigned i=0;i<2*chunk+5;++i) fputc((int)(i%251),fixture);
    assert(!fclose(fixture));
    CPU c={0};
    PSRecompThreadState state={0};
    uint64_t stack[8]={0};
    c.thread=&state; c.rsp=PTR(stack);
    stack[5]=OPEN_EXISTING;
    c.rcx=PTR(L"C:\\Game\\test.BDT"); c.rdx=GENERIC_READ;
    K(CreateFileW);
    c.rcx=c.rax;
    assert(c.rcx!=~0ULL && ps_get_handle_locked(c.rcx)->archive);
    PSRecompPerfStats before,after;
    PSRecompGetPerfStats(&before);
    static unsigned char data[chunk];
    uint32_t n=0;
    stack[5]=0; c.rdx=PTR(data); c.r8=chunk; c.r9=PTR(&n);
    for (unsigned i=0;i<2;++i) {
        K(ReadFile); assert(c.rax && n==chunk);
        for (unsigned j=0;j<n;++j) assert(data[j]==(i*chunk+j)%251);
    }
    OVERLAPPED ov={0}; ov.Offset=5;
    stack[5]=PTR(&ov); c.r8=11;
    K(ReadFile); assert(c.rax && n==11 && !ov.Internal && ov.InternalHigh==11 && data[0]==5);
    stack[5]=0;
    K(ReadFile); assert(c.rax && n==5 && data[0]==(2*chunk)%251);
    K(ReadFile); assert(c.rax && n==0);
    uint64_t pos=0;
    c.rdx=(uint64_t)-4; c.r8=PTR(&pos); c.r9=FILE_END;
    K(SetFilePointerEx); assert(c.rax && pos==2*chunk+1);
    c.rdx=(uint32_t)-2; c.r8=0; c.r9=FILE_CURRENT;
    K(SetFilePointer); assert(c.rax==2*chunk-1);
    c.rdx=PTR(data); c.r8=12; c.r9=PTR(&n);
    K(ReadFile); assert(c.rax && n==6 && data[0]==(2*chunk-1)%251);
    uint32_t hi=1;
    c.rdx=7; c.r8=PTR(&hi); c.r9=FILE_BEGIN;
    K(SetFilePointer); assert(c.rax==7 && hi==1);
    c.rdx=0; c.r8=PTR(&pos); c.r9=FILE_CURRENT;
    K(SetFilePointerEx); assert(c.rax && pos==0x100000007ULL);
    PSRecompGetPerfStats(&after);
    assert(after.archive_bytes-before.archive_bytes==2*chunk+22);
    assert(after.read_bytes-before.read_bytes==2*chunk+22);
    assert(after.io_reads-before.io_reads==6);
    K(CloseHandle); assert(c.rax);
    assert(!remove("Game/test.BDT"));
}

static unsigned finished;
static uint64_t expected_voice;
static void check_finished(CPU *callback) {
    assert(callback->rcx == expected_voice && callback->rdx == 4);
    assert(!callback->r8 && !callback->r9 && arg5(callback) == 0x123456789ULL);
    // Re-enter FMOD while finishing, using the same guest thread.
    uint32_t flags = 0;
    callback->rdx = PTR(&flags);
    I_fmod_event64_dll__getState_Event_FMOD__QEAA_AW4FMOD_RESULT__PEAI_Z(callback);
    assert(flags == FM_STATE_READY);
    ++finished;
}

static void init_pcm_bank(uint8_t *bytes, unsigned frames) {
    memcpy(bytes, "FSB5", 4);
    wr32(PTR(bytes+4), 1); wr32(PTR(bytes+8), 1); wr32(PTR(bytes+12), 8);
    wr32(PTR(bytes+20), frames * 2); wr32(PTR(bytes+24), FSB5_MODE_PCM16);
    wr64(PTR(bytes+60), ((uint64_t)frames << 34) | 18);
}

static void test_bank_transition(void) {
    // Guest frees its old map buffer after unload. A retained stream can still
    // be finishing on the feeder thread when the new map reuses the address.
    uint8_t bytes[72] = {0};
    init_pcm_bank(bytes, 2);
    uint32_t info[2] = { sizeof info, sizeof bytes };
    uint64_t stack[8] = {0}, sound = 0;
    CPU c = {0};
    c.rsp = PTR(stack);
    for (unsigned i = 1; i <= 32; ++i) {
        wr32(PTR(bytes+68), i);
        c.rdx = PTR(bytes); c.r8 = FMOD_MODE_OPENMEMORY_POINT;
        c.r9 = PTR(info); stack[5] = PTR(&sound);
        fmod_create_sound_impl(&c);
        assert(!c.rax && sound);
        c.rdx = PTR("area.fsb"); c.r8 = 0; c.r9 = sound; stack[5] = 0;
        for (int repeat = 0; repeat < 2; ++repeat)
            I_fmod_event64_dll__preloadFSB_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__PEBDHPEAVSound_2__N_Z(&c);
        Fsb5Bank *stream = find_loaded_bank_by_key_locked("area");
        assert(stream);
        I_fmod_event64_dll__unloadFSB_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__PEBDH_Z(&c);
        c.rcx = sound;
        I_fmodex64_dll__release_Sound_FMOD__QEAA_AW4FMOD_RESULT__XZ(&c);
        wr32(PTR(bytes+68), 0);
        uint32_t data = 0;
        assert(fsb5_read_bytes(stream, 68, &data, sizeof data) == sizeof data && data == i);
        fsb5_release(stream);
    }
}

typedef struct { uint8_t *buf; size_t pos, cap; } BufWr;
static void bw_u16(BufWr *w, uint16_t v) { assert(w->pos+2<=w->cap); memcpy(w->buf+w->pos,&v,2); w->pos+=2; }
static void bw_u32(BufWr *w, uint32_t v) { assert(w->pos+4<=w->cap); memcpy(w->buf+w->pos,&v,4); w->pos+=4; }
static void bw_f32(BufWr *w, float v)    { assert(w->pos+4<=w->cap); memcpy(w->buf+w->pos,&v,4); w->pos+=4; }
static void bw_zero(BufWr *w, size_t n)  { assert(w->pos+n<=w->cap); memset(w->buf+w->pos,0,n); w->pos+=n; }
static void bw_lstr(BufWr *w, const char *s) {
    uint32_t len = (uint32_t)strlen(s) + 1;
    bw_u32(w, len);
    assert(w->pos + len <= w->cap);
    memcpy(w->buf + w->pos, s, len);
    w->pos += len;
}

static void test_silent_events(void) {
    uint64_t stack[128], project = 0, info = 0, voice = 0, other = 0, name = 0;
    CPU c = {0};
    c.rsp = PTR(stack + 128);
    // Minimal synthetic LGCY FEV with one silent 2D event ("m123456789") and no wavebanks.
    uint8_t lgcy[512];
    BufWr lw = {lgcy, 0, sizeof lgcy};
    bw_u32(&lw, 0x00450000); bw_u32(&lw, 0);
    bw_lstr(&lw, "test");
    bw_u32(&lw, 0); bw_u32(&lw, 0); // 0 wavebanks + wb_ver
    bw_lstr(&lw, "master"); bw_f32(&lw, 1.0f); bw_f32(&lw, 0.0f); bw_u32(&lw, 0); bw_u32(&lw, 0); bw_u32(&lw, 0);
    bw_u32(&lw, 1); // 1 top group -> 0 subgroups, 1 event ("m123456789")
    bw_u32(&lw, 0); bw_u32(&lw, 0); bw_u32(&lw, 0); bw_u32(&lw, 1);
    bw_u32(&lw, 8); bw_u32(&lw, 1); // ev_type=8, name_idx=1 ("m123456789")
    size_t hdr_pos = lw.pos;
    bw_zero(&lw, 160);
    uint32_t mode2d = 0x08;
    memcpy(lgcy + hdr_pos + 44, &mode2d, 4);
    bw_u32(&lw, 0); bw_u32(&lw, 0); bw_u32(&lw, 0); // 0 layers, 0 params, 0 uprops
    bw_u32(&lw, 1); bw_lstr(&lw, "master");         // 1 category
    bw_u32(&lw, 0); bw_u32(&lw, 0);                 // 0 sdef_props, 0 sdefs
    bw_u32(&lw, 0); bw_u32(&lw, 8); memcpy(lgcy + lw.pos, "comp", 4); lw.pos += 4;

    uint8_t data[1024] = {0};
    BufWr f = {data, 0, sizeof data};
    memcpy(data + f.pos, "RIFF", 4); f.pos += 4;
    size_t riff_sz_pos = f.pos; bw_u32(&f, 0);
    memcpy(data + f.pos, "FEV LIST", 8); f.pos += 8;
    size_t list_sz_pos = f.pos; bw_u32(&f, 0);
    memcpy(data + f.pos, "PROJPROP", 8); f.pos += 8;
    bw_u32(&f, 9); bw_lstr(&f, "test");
    if (f.pos & 1) data[f.pos++] = 0;
    memcpy(data + f.pos, "STRR", 4); f.pos += 4;
    const char strs[] = "group\0m123456789\0/filter";
    bw_u32(&f, 4 + 12 + (uint32_t)sizeof strs);
    bw_u32(&f, 3); bw_u32(&f, 0); bw_u32(&f, 6); bw_u32(&f, 17);
    memcpy(data + f.pos, strs, sizeof strs); f.pos += sizeof strs;
    if (f.pos & 1) data[f.pos++] = 0;
    memcpy(data + f.pos, "LGCY", 4); f.pos += 4;
    bw_u32(&f, (uint32_t)lw.pos);
    memcpy(data + f.pos, lgcy, lw.pos); f.pos += lw.pos;
    if (f.pos & 1) data[f.pos++] = 0;
    wr32(PTR(data + riff_sz_pos), (uint32_t)(f.pos - 8));
    wr32(PTR(data + list_sz_pos), (uint32_t)(f.pos - list_sz_pos - 4));

    PSFev parsed;
    assert(!fev_parse(&parsed, data, f.pos - 1));
    assert(fev_parse(&parsed, data, f.pos));
    assert(fev_strr(&parsed, 1) && !strcmp(fev_strr(&parsed, 1), "m123456789"));
    assert(!fev_strr(&parsed, 99));
    uint32_t load[8] = {32,0,0,0,0,(uint32_t)f.pos};
    c.rdx=PTR(data); c.r8=PTR(load); c.r9=PTR(&project);
    I_fmod_event64_dll__load_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__PEBDPEAUFMOD_EVENT_LOADINFO__PEAPEAVEventProject_2__Z(&c);
    assert(!c.rax && project);
    memset(data,0,sizeof data);
    uint32_t n=0;
    CPU nested=c;
    uint64_t args[]={project,PTR(&n)};
    assert(!PSRecompGuestCall(&nested,rd64(rd64(project)+7*8),2,args) && n==1);
    uint64_t lookup[]={project,0,FM_INFOONLY,PTR(&info)};
    assert(!PSRecompGuestCall(&nested,rd64(rd64(project)+6*8),4,lookup) && info);
    uint32_t fields[16]={0};
    fields[5]=32;
    c.rcx=info; c.rdx=0; c.r8=PTR(&name); c.r9=PTR(fields);
    I_fmod_event64_dll__getInfo_Event_FMOD__QEAA_AW4FMOD_RESULT__PEAHPEAPEADPEAUFMOD_EVENT_INFO___Z(&c);
    assert(!c.rax && !strcmp((char *)(uintptr_t)name,"m123456789") && fields[5]==0);
    c.rdx=PTR(&n);
    I_fmod_event64_dll__getState_Event_FMOD__QEAA_AW4FMOD_RESULT__PEAI_Z(&c);
    assert(n & FM_STATE_INFOONLY);
    c.rcx=fmod_obj(FMOD_OBJ_GROUP); c.rdx=name; c.r8=9; c.r9=PTR(&voice);
    event_by_name(&c);
    assert(voice && voice!=info);
    c.r9=PTR(&other); event_by_name(&c);
    assert(other && other!=voice);
    c.rcx=voice; c.rdx=PSRecompHostFn(check_finished,"finished"); c.r8=0x123456789ULL;
    I_fmod_event64_dll__setCallback_Event_FMOD__QEAA_AW4FMOD_RESULT__P6A_AW43_PEAUFMOD_EVENT__W4FMOD_EVENT_CALLBACKTYPE__PEAX22_Z2_Z(&c);
    expected_voice=voice;
    I_fmod_event64_dll__start_Event_FMOD__QEAA_AW4FMOD_RESULT__XZ(&c);
    c.rdx=PTR(&n);
    for (int i=0;i<20;i++) {
        I_fmod_event64_dll__getState_Event_FMOD__QEAA_AW4FMOD_RESULT__PEAI_Z(&c);
        assert(n & FM_STATE_PLAYING);
    }
    c.rcx=other;
    I_fmod_event64_dll__getState_Event_FMOD__QEAA_AW4FMOD_RESULT__PEAI_Z(&c);
    assert(n==FM_STATE_READY);
    c.rcx=voice; c.rdx=1;
    I_fmod_event64_dll__setPaused_Event_FMOD__QEAA_AW4FMOD_RESULT___N_Z(&c);
    for (int i=0;i<20;i++) I_fmod_event64_dll__update_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__XZ(&c);
    assert(!finished);
    c.rdx=0;
    I_fmod_event64_dll__setPaused_Event_FMOD__QEAA_AW4FMOD_RESULT___N_Z(&c);
    for (int i=0;i<20;i++) I_fmod_event64_dll__update_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__XZ(&c);
    assert(finished==1 && c.rsp==PTR(stack+128) && c.rcx==voice);
    I_fmod_event64_dll__start_Event_FMOD__QEAA_AW4FMOD_RESULT__XZ(&c);
    I_fmod_event64_dll__stop_Event_FMOD__QEAA_AW4FMOD_RESULT___N_Z(&c);
    I_fmod_event64_dll__stop_Event_FMOD__QEAA_AW4FMOD_RESULT___N_Z(&c);
    assert(finished==2);
}

static void test_fev_lgcy(void) {
    // Build a synthetic FEV1 LGCY container matching DS2 SotFS's binary layout.
    uint8_t lgcy[1024];
    BufWr w = {lgcy, 0, sizeof lgcy};
    bw_u32(&w, 0x00450000); bw_u32(&w, 0);
    bw_lstr(&w, "testproj");
    bw_u32(&w, 1); bw_u32(&w, 0);                 // 1 wavebank + wb_ver
    bw_u32(&w, 0x200); bw_zero(&w, 16);           // load-into-memory wavebank
    bw_lstr(&w, "Bank0.FSB");
    // Category tree: master -> SE
    bw_lstr(&w, "master"); bw_f32(&w, 1.0f); bw_f32(&w, 0.0f); bw_u32(&w, 0); bw_u32(&w, 0); bw_u32(&w, 1);
    bw_lstr(&w, "SE");     bw_f32(&w, 1.0f); bw_f32(&w, 0.0f); bw_u32(&w, 0); bw_u32(&w, 0); bw_u32(&w, 0);
    // 1 top group -> 0 subgroups, 1 complex 3D event ("f000000001")
    bw_u32(&w, 1);
    bw_u32(&w, 0); bw_u32(&w, 0); bw_u32(&w, 0); bw_u32(&w, 1);
    bw_u32(&w, 8); bw_u32(&w, 1);                 // ev_type=8 (complex), name_idx=1 ("f000000001")
    size_t hdr_pos = w.pos;
    bw_zero(&w, 160);
    float vol = 0.0f, pitch = -5.0f / 48, mind = 2.0f, maxd = 40.0f;
    float pitch_rand = 2.0f / 48, vol_rand = 0.25f;
    uint32_t prio = 5, maxpb = 4;
    uint32_t mode3d = 0x04000010, behavior = 2, fade_in = 150, fade_out = 750;
    memcpy(lgcy + hdr_pos + 16, &vol, 4);
    memcpy(lgcy + hdr_pos + 20, &pitch, 4);
    memcpy(lgcy + hdr_pos + 24, &pitch_rand, 4);
    memcpy(lgcy + hdr_pos + 28, &vol_rand, 4);
    memcpy(lgcy + hdr_pos + 32, &prio, 4);
    memcpy(lgcy + hdr_pos + 36, &maxpb, 4);
    memcpy(lgcy + hdr_pos + 44, &mode3d, 4);
    memcpy(lgcy + hdr_pos + 48, &mind, 4);
    memcpy(lgcy + hdr_pos + 52, &maxd, 4);
    memcpy(lgcy + hdr_pos + 112, &behavior, 4);
    memcpy(lgcy + hdr_pos + 132, &fade_in, 4);
    memcpy(lgcy + hdr_pos + 136, &fade_out, 4);
    // 1 layer with 1 sounddef instance (sdef_idx=0, loop_mode=1 oneshot)
    bw_u32(&w, 1);
    bw_u16(&w, 2); bw_u16(&w, 65535); bw_u16(&w, 0); bw_u16(&w, 1); bw_u16(&w, 1);
    size_t si_pos = w.pos;
    bw_zero(&w, 58);
    uint16_t sidx = 0; uint32_t lmode = 1;
    memcpy(lgcy + si_pos + 0, &sidx, 2);
    memcpy(lgcy + si_pos + 14, &lmode, 4);
    // Primary volume envelope, referring to EPRP points in reverse storage order.
    bw_u32(&w, ~0u); bw_lstr(&w, "");
    bw_u32(&w, 0); bw_u32(&w, 12); bw_u32(&w, 0);
    bw_u32(&w, 2); bw_u32(&w, 1); bw_u32(&w, 0);
    bw_u32(&w, 0); bw_u32(&w, 0);
    // The volume curve's distance range is independent of 3D min/max.
    bw_u32(&w, 1);
    bw_u32(&w, 2); bw_u32(&w, 0);
    bw_f32(&w, 0.0f); bw_f32(&w, 20.0f); bw_zero(&w, 16);
    // 3 user properties: playDistance, stopDistance, returnType
    bw_u32(&w, 3);
    bw_lstr(&w, "playDistance"); bw_u32(&w, 1); bw_f32(&w, 25.0f);
    bw_lstr(&w, "stopDistance"); bw_u32(&w, 1); bw_f32(&w, 30.0f);
    bw_lstr(&w, "returnType");   bw_u32(&w, 0); bw_u32(&w, 2);
    // 1 category: "SE"
    bw_u32(&w, 1); bw_lstr(&w, "SE");
    // 1 sdef_prop (74 bytes: vol=0.25, vol_rand=0.5, pitch=-0.05, pitch_rand=0.04) + 1 sdef
    bw_u32(&w, 1);
    size_t sp_pos = w.pos;
    bw_zero(&w, 74);
    float sp_vol = 0.25f, sp_vr = 0.5f, sp_pit = -0.05f, sp_pr = 0.04f;
    memcpy(lgcy + sp_pos + 16, &sp_vol, 4);
    memcpy(lgcy + sp_pos + 32, &sp_vr, 4);
    memcpy(lgcy + sp_pos + 36, &sp_pit, 4);
    memcpy(lgcy + sp_pos + 52, &sp_pr, 4);
    bw_u32(&w, 1);
    bw_u32(&w, 0); bw_u32(&w, 0); bw_u32(&w, 2);
    bw_u32(&w, 0); bw_u32(&w, 100); bw_lstr(&w, "click0.wav"); bw_u32(&w, 0); bw_u32(&w, 7); bw_u32(&w, 500);
    bw_u32(&w, 0); bw_u32(&w, 50);  bw_lstr(&w, "click1.wav"); bw_u32(&w, 0); bw_u32(&w, 8); bw_u32(&w, 600);
    // 12-byte comp trailer
    bw_u32(&w, 0); bw_u32(&w, 8); memcpy(lgcy + w.pos, "comp", 4); w.pos += 4;
    size_t lgcy_len = w.pos;

    // Wrap into RIFF/FEV /LIST/PROJ { PROP, STRR, LGCY }
    uint8_t fev_buf[2048] = {0};
    BufWr f = {fev_buf, 0, sizeof fev_buf};
    memcpy(fev_buf + f.pos, "RIFF", 4); f.pos += 4;
    size_t riff_sz_pos = f.pos; bw_u32(&f, 0);
    memcpy(fev_buf + f.pos, "FEV LIST", 8); f.pos += 8;
    size_t list_sz_pos = f.pos; bw_u32(&f, 0);
    memcpy(fev_buf + f.pos, "PROJPROP", 8); f.pos += 8;
    bw_u32(&f, 4 + 9); bw_lstr(&f, "testproj");
    if (f.pos & 1) fev_buf[f.pos++] = 0;
    // STRR group, event and primary parameter
    memcpy(fev_buf + f.pos, "STRR", 4); f.pos += 4;
    const char strs[] = "grp\0f000000001\0(distance)";
    uint32_t strr_sz = 4 + 12 + (uint32_t)sizeof strs;
    bw_u32(&f, strr_sz);
    bw_u32(&f, 3); bw_u32(&f, 0); bw_u32(&f, 4); bw_u32(&f, 15);
    memcpy(fev_buf + f.pos, strs, sizeof strs); f.pos += sizeof strs;
    if (f.pos & 1) fev_buf[f.pos++] = 0;
    memcpy(fev_buf + f.pos, "EPRP", 4); f.pos += 4;
    bw_u32(&f, 28); bw_u32(&f, 2);
    bw_f32(&f, 1); bw_f32(&f, 0); bw_u32(&f, 2);
    bw_f32(&f, 0); bw_f32(&f, 1); bw_u32(&f, 1);
    // LGCY chunk
    memcpy(fev_buf + f.pos, "LGCY", 4); f.pos += 4;
    bw_u32(&f, (uint32_t)lgcy_len);
    memcpy(fev_buf + f.pos, lgcy, lgcy_len); f.pos += lgcy_len;
    if (f.pos & 1) fev_buf[f.pos++] = 0;
    wr32(PTR(fev_buf + riff_sz_pos), (uint32_t)(f.pos - 8));
    wr32(PTR(fev_buf + list_sz_pos), (uint32_t)(f.pos - list_sz_pos - 4));

    // Direct parser verification
    PSFev parsed;
    assert(fev_parse(&parsed, fev_buf, f.pos) && parsed.lgcy && parsed.lgcy_size == lgcy_len);
    PSFevGraph graph;
    assert(fev_parse_lgcy(&graph, &parsed));
    assert(graph.wb_count == 1 && !strcmp(graph.wavebanks[0], "bank0") && graph.wb_types[0] == 1);
    assert(graph.cat_count == 2 && !strcmp(graph.cats[1].name, "SE"));
    assert(graph.event_count == 1 && !strcmp(graph.events[0].name, "f000000001"));
    assert(graph.events[0].mode == 0x10 && graph.events[0].oneshot == 1);
    assert(graph.curve_count == 1 && graph.events[0].curve_id[0] == 1);
    assert(graph.events[0].curve_min == 0.0f && graph.events[0].curve_max == 20.0f);
    assert(graph.curves[0].count == 2 && graph.curves[0].points[0].gain == 1.0f);
    assert(graph.curves[0].points[1].gain == 0.0f && graph.curves[0].points[1].shape == 2);
    assert(graph.events[0].has_play_dist && graph.events[0].play_dist == 25.0f);
    assert(graph.events[0].has_stop_dist && graph.events[0].stop_dist == 30.0f);
    assert(graph.events[0].has_return_type && graph.events[0].return_type == 2);
    assert(graph.sdef_count == 1 && graph.sdefs[0].entry_count == 2 && graph.entries[0].subsound_idx == 7);
    assert(graph.sdefs[0].volume == 0.25f && graph.sdefs[0].vol_rand == 0.5f);
    assert(graph.sdefs[0].pitch == -0.05f && graph.sdefs[0].pitch_rand == 0.04f);
    fev_graph_free(&graph);

    // Full FMOD EventSystem integration check
    uint64_t stack[128] = {0}, project = 0, voice = 0, grp = 0, gvoice = 0;
    CPU c = {0};
    c.rsp = PTR(stack + 128);
    uint32_t load[8] = {32, 0, 0, 0, 0, (uint32_t)f.pos};
    c.rdx = PTR(fev_buf); c.r8 = PTR(load); c.r9 = PTR(&project);
    I_fmod_event64_dll__load_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__PEBDPEAUFMOD_EVENT_LOADINFO__PEAPEAVEventProject_2__Z(&c);
    assert(!c.rax && project);

    // Strict project/ prefix required on EventSystem::getEvent
    c.rcx = fmod_obj(FMOD_OBJ_EVSYS); c.rdx = PTR("f000000001"); c.r8 = 0; c.r9 = PTR(&voice);
    I_fmod_event64_dll__getEvent_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__PEBDIPEAPEAVEvent_2__Z(&c);
    assert(c.rax == 44 && !voice);

    c.rdx = PTR("testproj/grp/f000000001"); c.r9 = PTR(&voice);
    I_fmod_event64_dll__getEvent_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__PEBDIPEAPEAVEvent_2__Z(&c);
    assert(!c.rax && voice);

    // User properties (case-insensitive) + missing property -> 44
    float fval = 0.0f; int32_t ival = 0;
    c.rcx = voice; c.rdx = PTR("PlayDistance"); c.r8 = PTR(&fval);
    I_fmod_event64_dll__getProperty_Event_FMOD__QEAA_AW4FMOD_RESULT__PEBDPEAX_N_Z(&c);
    assert(!c.rax && fval == 25.0f);
    c.rdx = PTR("StopDistance"); c.r8 = PTR(&fval);
    I_fmod_event64_dll__getProperty_Event_FMOD__QEAA_AW4FMOD_RESULT__PEBDPEAX_N_Z(&c);
    assert(!c.rax && fval == 30.0f);
    c.rdx = PTR("returnType"); c.r8 = PTR(&ival);
    I_fmod_event64_dll__getProperty_Event_FMOD__QEAA_AW4FMOD_RESULT__PEBDPEAX_N_Z(&c);
    assert(!c.rax && ival == 2);
    c.rdx = PTR("NoSuchProp"); c.r8 = PTR(&fval);
    I_fmod_event64_dll__getProperty_Event_FMOD__QEAA_AW4FMOD_RESULT__PEBDPEAX_N_Z(&c);
    assert(c.rax == 44);

    // Built-in properties by index (MODE, ONESHOT, MAX_PLAYBACKS, 3D distances)
    uint32_t uval = 0;
    const float expected[] = {vol, vol_rand, pitch, -5.0f/12, -5, -2.5f, pitch_rand, 2.0f/12, 2, 1};
    for (unsigned i = 0; i < sizeof expected / sizeof *expected; ++i) {
        c.rdx = i + 1; c.r8 = PTR(&fval);
        I_fmod_event64_dll__getPropertyByIndex_Event_FMOD__QEAA_AW4FMOD_RESULT__HPEAX_N_Z(&c);
        assert(!c.rax && fabsf(fval - expected[i]) < 0.00001f);
    }
    const unsigned properties[][2] = {{13, behavior}, {16, 0x04000000}, {36, fade_in}, {37, fade_out}};
    for (unsigned i = 0; i < sizeof properties / sizeof *properties; ++i) {
        c.rdx = properties[i][0]; c.r8 = PTR(&uval);
        I_fmod_event64_dll__getPropertyByIndex_Event_FMOD__QEAA_AW4FMOD_RESULT__HPEAX_N_Z(&c);
        assert(!c.rax && uval == properties[i][1]);
    }
    c.rdx = 14; c.r8 = PTR(&uval);
    I_fmod_event64_dll__getPropertyByIndex_Event_FMOD__QEAA_AW4FMOD_RESULT__HPEAX_N_Z(&c);
    assert(!c.rax && uval == 0x10);
    c.rdx = 35; c.r8 = PTR(&uval);
    I_fmod_event64_dll__getPropertyByIndex_Event_FMOD__QEAA_AW4FMOD_RESULT__HPEAX_N_Z(&c);
    assert(!c.rax && uval == 1);
    c.rdx = 12; c.r8 = PTR(&uval);
    I_fmod_event64_dll__getPropertyByIndex_Event_FMOD__QEAA_AW4FMOD_RESULT__HPEAX_N_Z(&c);
    assert(!c.rax && uval == 4);
    c.rdx = 17; c.r8 = PTR(&fval);
    I_fmod_event64_dll__getPropertyByIndex_Event_FMOD__QEAA_AW4FMOD_RESULT__HPEAX_N_Z(&c);
    assert(!c.rax && fval == 2.0f);
    c.rdx = 18; c.r8 = PTR(&fval);
    I_fmod_event64_dll__getPropertyByIndex_Event_FMOD__QEAA_AW4FMOD_RESULT__HPEAX_N_Z(&c);
    assert(!c.rax && fval == 40.0f);

    // Event::getInfo fills wavebankinfo (stride 288, +0x11c type=1) and lengthms
    uint8_t wbinfo[288] = {0};
    uint8_t evinfo[64] = {0};
    wr32(PTR(evinfo + 20), 1);          // maxwavebanks = 1
    wr64(PTR(evinfo + 24), PTR(wbinfo));
    uint64_t evname = 0;
    c.rcx = voice; c.rdx = 0; c.r8 = PTR(&evname); c.r9 = PTR(evinfo);
    I_fmod_event64_dll__getInfo_Event_FMOD__QEAA_AW4FMOD_RESULT__PEAHPEAPEADPEAUFMOD_EVENT_INFO___Z(&c);
    assert(!c.rax && rd32(PTR(evinfo + 8)) == 500 && rd32(PTR(evinfo + 20)) == 1);
    assert(!strcmp((char *)wbinfo, "bank0") && rd32(PTR(wbinfo + 0x11c)) == 1);

    // Event::getParentGroup -> per-project FMGroup -> EventGroup::getEvent("f000000001")
    c.rcx = voice; c.rdx = PTR(&grp);
    I_fmod_event64_dll__getParentGroup_Event_FMOD__QEAA_AW4FMOD_RESULT__PEAPEAVEventGroup_2__Z(&c);
    assert(!c.rax && grp);
    c.rcx = grp; c.rdx = PTR("f000000001"); c.r8 = 0; c.r9 = PTR(&gvoice);
    event_by_name(&c);
    assert(!c.rax && gvoice && gvoice != voice);

    // Two instances of a limited event before the next update. An evicted
    // voice still owes one callback but must no longer occupy a playback slot.
    FMVoice *first = (FMVoice *)(uintptr_t)voice, *second = (FMVoice *)(uintptr_t)gvoice;
    assert(first->key && first->key == second->key);
    assert(first->base_vol == 0.0f && fabsf(first->base_pitch - 0.7491535f) < 0.00001f);
    assert(fabsf(pitch_units_to_mult(-0.1f, FM_PITCH_RAW) * 44100 - 33421.6f) < 0.1f);
    const float offsets[] = {-0.25f, -1.0f, -12.0f, -6.0f};
    c.rcx = voice;
    for (unsigned units = 0; units < 4; ++units) {
        c.xmm[1].f[0] = offsets[units]; c.r8 = units;
        I_fmod_event64_dll__setPitch_Event_FMOD__QEAA_AW4FMOD_RESULT__MW4FMOD_EVENT_PITCHUNITS___Z(&c);
        assert(!c.rax && first->pitch == 0.5f);
    }
    c.xmm[1].f[0] = 0; c.r8 = FM_PITCH_RAW;
    I_fmod_event64_dll__setPitch_Event_FMOD__QEAA_AW4FMOD_RESULT__MW4FMOD_EVENT_PITCHUNITS___Z(&c);
    assert(!c.rax && first->pitch == 1.0f);
    c.rcx = PTR(&categories[first->category]);
    c.xmm[1].f[0] = -6.0f; c.r8 = FM_PITCH_SEMITONES;
    cat_set_pitch(&c);
    c.rdx = PTR(&fval); c.r8 = FM_PITCH_OCTAVES;
    cat_get_pitch(&c);
    assert(!c.rax && fval == -0.5f);
    c.xmm[1].f[0] = 0;
    cat_set_pitch(&c);
    PSFevEvent *event = &((FMProject *)(uintptr_t)project)->graph.events[first->key->ev_idx];
    event->max_playbacks = 1;
    event->max_behavior = FM_STEAL_OLDEST;
    expected_voice = voice;
    first->callback = PSRecompHostFn(check_finished, "finished");
    first->userdata = 0x123456789ULL;
    unsigned before = finished;
    c.rcx = voice;
    I_fmod_event64_dll__start_Event_FMOD__QEAA_AW4FMOD_RESULT__XZ(&c);
    assert(!c.rax && first->remaining);
    c.rcx = gvoice;
    I_fmod_event64_dll__start_Event_FMOD__QEAA_AW4FMOD_RESULT__XZ(&c);
    assert(!c.rax && second->remaining && finished == before);
    for (unsigned i=0; i<2; ++i)
        I_fmod_event64_dll__update_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__XZ(&c);
    assert(finished == before + 1 && !first->remaining && second->remaining);

    // Reject playback when at the limit, including pre-acquired handles.
    event->max_behavior = FM_REJECT_NEW;
    uint64_t rejected = 1;
    c.rcx = grp; c.rdx = PTR("f000000001"); c.r8 = 0; c.r9 = PTR(&rejected);
    event_by_name(&c);
    assert(c.rax == 83 && !rejected);
    c.r8 = FM_INFOONLY;
    event_by_name(&c);
    assert(!c.rax && rejected == PTR(first->key));
    c.rcx = voice;
    I_fmod_event64_dll__start_Event_FMOD__QEAA_AW4FMOD_RESULT__XZ(&c);
    assert(c.rax == 83 && !first->remaining && !second->stolen);

    // With two live instances, make the older one louder. Choosing the
    // quietest must account for the actual mixer output, including fades.
    event->max_playbacks = 2;
    I_fmod_event64_dll__start_Event_FMOD__QEAA_AW4FMOD_RESULT__XZ(&c);
    assert(!c.rax && first->remaining && first->start_seq > second->start_seq);
    uint8_t pcm[68 + 2048] = {0};
    init_pcm_bank(pcm, 1024);
    Fsb5Bank *bank = fsb5_open_memory(pcm, sizeof pcm, 1);
    PsAudioPlayParams params = { .volume = 1, .pitch = 1, .looping = 1 };
    second->mix_handles[0] = ps_audio_play(bank, 0, &params);
    params.volume = 0.25f;
    first->mix_handles[0] = ps_audio_play(bank, 0, &params);
    assert(first->mix_handles[0] && second->mix_handles[0]);
    first->has_audio = second->has_audio = first->mix_count = second->mix_count = 1;
    event->max_behavior = FM_STEAL_OLDEST;
    assert(limited_instance_locked(first->key, event, NULL) == second);
    event->max_behavior = FM_STEAL_NEWEST;
    assert(limited_instance_locked(first->key, event, NULL) == first);
    event->max_behavior = FM_STEAL_QUIETEST;
    assert(limited_instance_locked(first->key, event, NULL) == first);
    ps_audio_voice_set_mute(second->mix_handles[0], 1);
    assert(limited_instance_locked(first->key, event, NULL) == second);
    ps_audio_voice_set_mute(second->mix_handles[0], 0);

    // A normal stop finishes once after the release. Immediate stop
    // interrupts the release and the next update must not finish it twice.
    float out[960] = {0};
    ps_audio_mix(out, 480);
    event->fade_out_ms = 20;
    c.rcx = gvoice; c.rdx = 0;
    I_fmod_event64_dll__stop_Event_FMOD__QEAA_AW4FMOD_RESULT___N_Z(&c);
    ps_audio_mix(out, 480);
    I_fmod_event64_dll__update_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__XZ(&c);
    assert(second->remaining);
    ps_audio_mix(out, 480);
    I_fmod_event64_dll__update_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__XZ(&c);
    assert(!second->remaining && first->remaining);
    c.rcx = voice; c.rdx = 0;
    I_fmod_event64_dll__stop_Event_FMOD__QEAA_AW4FMOD_RESULT___N_Z(&c);
    assert(first->remaining);
    c.rdx = 1;
    I_fmod_event64_dll__stop_Event_FMOD__QEAA_AW4FMOD_RESULT___N_Z(&c);
    I_fmod_event64_dll__update_EventSystem_FMOD__QEAA_AW4FMOD_RESULT__XZ(&c);
    assert(!first->remaining && finished == before + 2);

    // Position updates can arrive both before and after a menu effect starts.
    // Only spatial events should lose volume as the camera moves away.
    for (unsigned mode = 8; mode <= 16; mode *= 2) {
        event->mode = (uint16_t)mode;
        uint64_t handle = 0;
        c.rcx = grp; c.rdx = PTR("f000000001"); c.r8 = 0; c.r9 = PTR(&handle);
        event_by_name(&c);
        assert(!c.rax && handle);
        FMVoice *effect = (FMVoice *)(uintptr_t)handle;
        float point[3] = {0, 0, 0};
        c.rcx = handle; c.rdx = PTR(point);
        I_fmod_event64_dll__set3DAttributes_Event_FMOD__QEAA_AW4FMOD_RESULT__PEBUFMOD_VECTOR__00_Z(&c);
        assert(!c.rax && effect->is_3d == (mode == 16));
        I_fmod_event64_dll__start_Event_FMOD__QEAA_AW4FMOD_RESULT__XZ(&c);
        assert(!c.rax && effect->remaining);
        params.is_3d = effect->is_3d;
        effect->mix_handles[0] = ps_audio_play(bank, 0, &params);
        effect->mix_count = 1;
        float near_gain = event_gain_squared(effect);
        point[2] = 10.0f;
        I_fmod_event64_dll__set3DAttributes_Event_FMOD__QEAA_AW4FMOD_RESULT__PEBUFMOD_VECTOR__00_Z(&c);
        float far_gain = event_gain_squared(effect);
        assert(!c.rax && near_gain > 0);
        if (mode == 8) assert(far_gain == near_gain);
        else assert(far_gain < near_gain * 0.02f);
        c.rdx = 1;
        I_fmod_event64_dll__stop_Event_FMOD__QEAA_AW4FMOD_RESULT___N_Z(&c);
    }
    char report[640];
    PSRecompFmodReport(report, sizeof report);
    assert(strstr(report, "f000000001/2D* f000000001/3D*"));
    fsb5_release(bank);

    // Clean release
    CPU nested = c;
    uint64_t rel_args[1] = {project};
    assert(!PSRecompGuestCall(&nested, rd64(rd64(project) + 0), 1, rel_args));
}

static unsigned kb_show_calls, kb_cb_calls;
static int kb_last_pw;
static uint32_t kb_last_max;
static char kb_last_desc[64], kb_last_init[64];
static uint8_t kb_last_submitted;
static uint32_t kb_last_len;
static uint64_t kb_expected_cb;

static void test_kb_handler(const char *desc, const char *existing, uint32_t max_chars, int is_password) {
    ++kb_show_calls;
    kb_last_max = max_chars;
    kb_last_pw = is_password;
    snprintf(kb_last_desc, sizeof kb_last_desc, "%s", desc ? desc : "");
    snprintf(kb_last_init, sizeof kb_last_init, "%s", existing ? existing : "");
}

static void check_kb_dismissed(CPU *cb) {
    assert(cb->rcx == kb_expected_cb);
    uint8_t *payload = (uint8_t *)(uintptr_t)cb->rdx;
    assert(payload != NULL);
    kb_last_submitted = payload[0];
    kb_last_len = rd32(PTR(payload + 4));
    ++kb_cb_calls;
}

static void test_steam_keyboard(void) {
    uint64_t stack[128] = {0};
    CPU c = {0};
    c.rsp = PTR(stack + 128);
    I_steam_api64_dll_SteamUtils(&c);
    uint64_t utils = c.rax;
    assert(utils != 0);
    uint64_t vtbl = rd64(utils);

    // Without a native keyboard handler, IsSteamInBigPictureMode (slot 17) reports 0.
    uint64_t a1[1] = {utils};
    assert(!PSRecompGuestCall(&c, rd64(vtbl + 17 * 8), 1, a1));

    // Register native handler -> slot 17 reports 1.
    PSRecompSetKeyboardHandler(test_kb_handler);
    CPU q = c;
    q.rcx = utils;
    call_ind_slow(&q, rd64(vtbl + 17 * 8));
    assert(q.rax == 1);

    // Register synthetic Steam CCallback for ID 714 (GamepadTextInputDismissed_t).
    uint64_t cb_vtbl[2] = {PSRecompHostFn(check_kb_dismissed, "kb_cb"), 0};
    uint8_t cb_obj[32] = {0};
    wr64(PTR(cb_obj), PTR(cb_vtbl));
    kb_expected_cb = PTR(cb_obj);
    c.rcx = PTR(cb_obj); c.rdx = 714;
    I_steam_api64_dll_SteamAPI_RegisterCallback(&c);
    assert((cb_obj[8] & 1) && rd32(PTR(cb_obj + 12)) == 714);

    // ShowGamepadTextInput (slot 20): 6 args (this, mode, line_mode, desc, max_chars, existing)
    uint64_t show_args[6] = {utils, 1, 0, PTR("Character Name"), 14, PTR("Cursed")};
    assert(PSRecompGuestCall(&c, rd64(vtbl + 20 * 8), 6, show_args) == 1);
    assert(kb_show_calls == 1 && kb_last_pw == 1 && kb_last_max == 14);
    assert(!strcmp(kb_last_desc, "Character Name") && !strcmp(kb_last_init, "Cursed"));

    // Confirm with "Bearer" -> SteamAPI_RunCallbacks dispatches callback 714.
    PSRecompSubmitKeyboard(1, "Bearer");
    I_steam_api64_dll_SteamAPI_RunCallbacks(&c);
    assert(kb_cb_calls == 1 && kb_last_submitted == 1 && kb_last_len == 6);

    // GetEnteredGamepadTextLength (slot 21) returns strlen (DS2 adds +1 itself).
    q = c; q.rcx = utils;
    call_ind_slow(&q, rd64(vtbl + 21 * 8));
    assert(q.rax == 6);

    // GetEnteredGamepadTextInput (slot 22) writes NUL-terminated text into strlen+1 buffer.
    char out[16];
    memset(out, 0x55, sizeof out);
    q = c; q.rcx = utils; q.rdx = PTR(out); q.r8 = 7;
    call_ind_slow(&q, rd64(vtbl + 22 * 8));
    assert(q.rax == 1 && !strcmp(out, "Bearer"));

    // Cancel flow delivers m_bSubmitted == 0.
    PSRecompSubmitKeyboard(0, "");
    I_steam_api64_dll_SteamAPI_RunCallbacks(&c);
    assert(kb_cb_calls == 2 && kb_last_submitted == 0 && kb_last_len == 0);

    // Unregister clears registered bit and stops further callbacks.
    c.rcx = PTR(cb_obj);
    I_steam_api64_dll_SteamAPI_UnregisterCallback(&c);
    assert((cb_obj[8] & 1) == 0);
    PSRecompSubmitKeyboard(1, "Ignored");
    I_steam_api64_dll_SteamAPI_RunCallbacks(&c);
    assert(kb_cb_calls == 2);

    PSRecompSetKeyboardHandler(NULL);
    q = c; q.rcx = utils;
    call_ind_slow(&q, rd64(vtbl + 17 * 8));
    assert(q.rax == 0);
}

static uint32_t poll_pad(uint16_t buttons, uint8_t lt, uint8_t rt, int16_t lx) {
    CPU c = {0};
    uint8_t state[16] = {0}, repeat[16] = {0};
    I_user32_dll_PeekMessageW(&c); // Scholar begins its next game loop
    c.rcx = 0; c.rdx = PTR(state);
    I_xinput1_3_dll__2(&c);
    assert(!c.rax && rd16(PTR(state + 4)) == buttons);
    assert(state[6] == lt && state[7] == rt && (int16_t)rd16(PTR(state + 8)) == lx);
    // Device discovery and gameplay can both query player zero this frame.
    c.rdx = PTR(repeat);
    I_xinput1_3_dll__2(&c);
    assert(!c.rax && !memcmp(state, repeat, sizeof state));
    return rd32(PTR(state));
}

static void test_gamepad_sampling(void) {
    enum { RB = 0x0200, LB = 0x0100, B = 0x2000 };
    PSRecompGamepadState pad = { .connected = 1 };
    PSRecompSetGamepad(&pad);
    uint32_t idle = poll_pad(0, 0, 0, 0);
    assert(poll_pad(0, 0, 0, 0) == idle);

    // A genuine chord stays together. The release gets its own packet.
    pad.buttons = B; pad.right_trigger = 255;
    PSRecompSetGamepad(&pad);
    pad.buttons = 0; pad.right_trigger = 0;
    PSRecompSetGamepad(&pad);
    uint32_t tapped = poll_pad(B, 0, 255, 0);
    assert(tapped != idle && poll_pad(0, 0, 0, 0) != tapped);

    // Two R1 taps finish between polls. Neither the second press nor the
    // intervening release can disappear. Analog movement stays live.
    for (unsigned i = 0; i < 2; ++i) {
        pad.buttons = RB; PSRecompSetGamepad(&pad);
        pad.buttons = 0; PSRecompSetGamepad(&pad);
    }
    uint32_t first = poll_pad(RB, 0, 0, 0);
    uint32_t gap = poll_pad(0, 0, 0, 0);
    uint32_t second = poll_pad(RB, 0, 0, 0);
    assert(first != gap && gap != second);
    pad.thumb_lx = 16000; PSRecompSetGamepad(&pad);
    assert(poll_pad(0, 0, 0, 16000) != second);
    pad.thumb_lx = 0;

    // R1 then L2 before one game frame must not become a single chord.
    pad.buttons = RB; PSRecompSetGamepad(&pad);
    pad.buttons = 0; PSRecompSetGamepad(&pad);
    for (unsigned i = 1; i <= 255; ++i) {
        pad.left_trigger = (uint8_t)i; PSRecompSetGamepad(&pad);
    }
    pad.left_trigger = 0; PSRecompSetGamepad(&pad);
    poll_pad(RB, 0, 0, 0);
    poll_pad(0, 255, 0, 0);
    poll_pad(0, 0, 0, 0);

    // Both actions can start and finish before a poll with a brief overlap.
    pad.buttons = RB; PSRecompSetGamepad(&pad);
    pad.left_trigger = 255; PSRecompSetGamepad(&pad);
    pad.buttons = 0; PSRecompSetGamepad(&pad);
    pad.left_trigger = 0; PSRecompSetGamepad(&pad);
    poll_pad(RB, 0, 0, 0);
    poll_pad(0, 255, 0, 0);
    poll_pad(0, 0, 0, 0);

    // A slight overlap followed by an R1 release leaves just L2. A held
    // shoulder must not generate extra edges when a stick or trigger moves.
    pad.buttons = RB; PSRecompSetGamepad(&pad);
    uint32_t held = poll_pad(RB, 0, 0, 0);
    assert(poll_pad(RB, 0, 0, 0) == held);
    pad.left_trigger = 190; PSRecompSetGamepad(&pad);
    pad.buttons = 0; PSRecompSetGamepad(&pad);
    poll_pad(0, 190, 0, 0);
    pad.left_trigger = 128; PSRecompSetGamepad(&pad);
    pad.thumb_lx = -2000; PSRecompSetGamepad(&pad);
    poll_pad(0, 128, 0, -2000);
    pad.left_trigger = 0; PSRecompSetGamepad(&pad);
    pad.left_trigger = 225; PSRecompSetGamepad(&pad);
    poll_pad(0, 0, 0, -2000);
    poll_pad(0, 225, 0, -2000);
    pad.left_trigger = 0; PSRecompSetGamepad(&pad);
    poll_pad(0, 0, 0, -2000);

    // Hold guard through a rapid R1 release/repress, with no manufactured L2.
    pad.buttons = LB | RB; PSRecompSetGamepad(&pad);
    poll_pad(LB | RB, 0, 0, -2000);
    pad.buttons = LB; PSRecompSetGamepad(&pad);
    pad.buttons = LB | RB; PSRecompSetGamepad(&pad);
    poll_pad(LB, 0, 0, -2000);
    poll_pad(LB | RB, 0, 0, -2000);

    // A disconnect cancels pending input immediately, even in the same frame.
    CPU c = {0};
    uint8_t state[16] = {0};
    pad.left_trigger = 255; PSRecompSetGamepad(&pad);
    PSRecompSetGamepad(NULL);
    c.rdx = PTR(state);
    I_xinput1_3_dll__2(&c);
    assert(c.rax == 1167);
    pad = (PSRecompGamepadState){.connected = 1};
    PSRecompSetGamepad(&pad);
    poll_pad(0, 0, 0, 0);

    // If more changes arrive than fit during a stall, synchronize to the
    // fresh input rather than replaying a burst of old attacks.
    for (unsigned i = 0; i < PAD_TRANSITIONS; ++i) {
        pad.buttons ^= RB;
        PSRecompSetGamepad(&pad);
    }
    pad.buttons = LB;
    PSRecompSetGamepad(&pad);
    poll_pad(LB, 0, 0, 0);
    poll_pad(LB, 0, 0, 0);
    PSRecompSetGamepad(NULL);
}

int main(void) {
    CPU c={0};
    PSRecompThreadState state={0};
    uint64_t stack[16]={0};
    c.rsp=PTR(stack);
    c.thread=&state;
    // iOS binds its overlay before running PSRecompInit on the game thread.
    PSRecompSetGamepad(&(PSRecompGamepadState){.connected = 1, .buttons = 0x0200});
    PSRecompInit("Game",NULL);
    poll_pad(0x0200, 0, 0, 0);
    PSRecompSetGamepad(NULL);
    test_shared_return();
    test_cursor();
    test_render_size();
    test_silent_events();
    test_bank_transition();
    test_fev_lgcy();
    test_steam_keyboard();
    test_gamepad_sampling();
    assert(!ps_mkdir("Game"));
    assert(PSRecompSetSaveRoot("Private"));
    assert(!ps_mkdir("Documents"));
    assert(PSRecompSetStorageRoots("Documents/Saves","Private"));
    char tmp_path[1024];
    assert(ps_resolve_guest_path("C:\\Temp\\test.tmp",tmp_path,sizeof tmp_path)==2);
    assert(!strcmp(tmp_path,"Private/Temp/test.tmp"));
    assert(GetFileAttributesA("Documents/Saves/Temp")==INVALID_FILE_ATTRIBUTES);
    test_pulse(0);
    test_pulse(1);
    test_targeted_waits();
    test_frame_timing();
    test_metal_cache();
    test_file_offsets();
    test_archive_reads();
    uint64_t nested_stack[64];
    c.rsp=PTR(nested_stack+64);
    c.rcx=PSRecompHostFn(check_locale,"EnumLocalesProc");
    c.rdx=LCID_INSTALLED; K(EnumSystemLocalesW);
    assert(c.rax && locale_calls==1 && c.rsp==PTR(nested_stack+64));
    c.rdx=LCID_ALTERNATE_SORTS; K(EnumSystemLocalesW); assert(c.rax && locale_calls==1);
    c.rdx=LCID_INSTALLED|LCID_SUPPORTED; K(EnumSystemLocalesW);
    assert(!c.rax && state.last_error==ERROR_INVALID_FLAGS && locale_calls==1);
    c.rsp=PTR(stack);
    assert(PSMetalBlendFactor(7,0)==8 && PSMetalBlendFactor(8,0)==9);
    assert(PSMetalBlendFactor(9,0)==6 && PSMetalBlendFactor(10,0)==7);
    assert(PSMetalBlendFactor(14,0)==11 && PSMetalBlendFactor(14,1)==13);
    c.rcx=PTR(ROAM L"DarkSoulsII"); K(CreateDirectoryW); assert(c.rax);
    c.rcx=PTR(PROFILE); K(CreateDirectoryW); assert(c.rax);
    K(CreateDirectoryW); assert(!c.rax && state.last_error==183);
    c.rcx=PTR(PROFILE L"\\"); c.rdx=0;
    stack[5]=3; stack[6]=0;
    K(CreateFileW); assert(c.rax==~0ULL && state.last_error==5);
    stack[6]=0x02000080;
    K(CreateFileW); assert(c.rax!=~0ULL);
    uint32_t metadata[13]={0};
    c.rcx=c.rax; c.rdx=PTR(metadata);
    K(GetFileInformationByHandle); assert(c.rax && metadata[0]==0x10 && metadata[9]==0);
    K(ReadFile); assert(!c.rax);
    K(CloseHandle); assert(c.rax);
    stack[6]=0;
    stack[5]=2;
    c.rdx=0x40000000;
    c.rcx=PTR(L"C:\\Game\\guard"); K(CreateFileW); assert(c.rax==~0ULL);
    c.rcx=PTR(ROAM L"..\\guard"); K(CreateFileW); assert(c.rax==~0ULL);
    c.rcx=PTR(PROFILE L"\\part.tmp"); K(CreateFileW); assert(c.rax && c.rax!=~0ULL);
    uint32_t n=0;
    stack[5]=0;
    c.rcx=c.rax; c.rdx=PTR("abcd"); c.r8=4; c.r9=PTR(&n);
    K(WriteFile); assert(c.rax && n==4);
    K(FlushFileBuffers); assert(c.rax);
    K(CloseHandle); assert(c.rax);
    c.rcx=PTR(PROFILE L"\\part.tmp"); c.rdx=PTR(PROFILE L"\\slot.sl2");
    K(MoveFileW); assert(c.rax);
    assert(GetFileAttributesA("Documents/Saves/DarkSoulsII/00000001/slot.sl2")!=INVALID_FILE_ATTRIBUTES);
    assert(GetFileAttributesA("Private/DarkSoulsII/00000001/slot.sl2")==INVALID_FILE_ATTRIBUTES);
    WIN32_FIND_DATAW entry;
    c.rcx=PTR(PROFILE L"\\*.sl2"); c.rdx=PTR(&entry);
    K(FindFirstFileW); assert(c.rax!=~0ULL && entry.nFileSizeLow==4 && !wcscmp(entry.cFileName,L"slot.sl2"));
    c.rcx=c.rax; K(FindNextFileW); assert(!c.rax && state.last_error==18);
    K(FindClose); assert(c.rax);
    stack[5]=3;
    c.rcx=PTR(PROFILE L"\\slot.sl2"); c.rdx=0x80000000;
    K(CreateFileW); assert(c.rax!=~0ULL);
    char data[4]={0};
    stack[5]=0;
    c.rcx=c.rax; c.rdx=PTR(data); c.r8=4; c.r9=PTR(&n);
    K(ReadFile); assert(c.rax && n==4 && !memcmp(data,"abcd",4));
    K(WriteFile); assert(!c.rax && state.last_error==5);
    K(CloseHandle); assert(c.rax);
    c.rcx=PTR(PROFILE L"\\slot.sl2");
    c.rdx=1; K(SetFileAttributesW); assert(c.rax);
    K(GetFileAttributesW); assert(c.rax&1);
    c.rdx=128; K(SetFileAttributesW); assert(c.rax);
    K(DeleteFileW); assert(c.rax);
    c.rcx=PTR(PROFILE); K(RemoveDirectoryW); assert(c.rax);

    uint32_t sectors,bytes,available,total;
    c.rcx=0; c.rdx=PTR(&sectors); c.r8=PTR(&bytes); c.r9=PTR(&available); stack[5]=PTR(&total);
    K(GetDiskFreeSpaceW); assert(c.rax && sectors*bytes==4096 && total && available<=total);
    stack[5]=0;
    SYSTEMTIME input={2024,2,4,29,17,5,8,900},output;
    FILETIME timestamp;
    c.rcx=PTR(&input); c.rdx=PTR(&timestamp); K(SystemTimeToFileTime); assert(c.rax);
    c.rcx=PTR(&timestamp); c.rdx=PTR(&output); K(FileTimeToSystemTime);
    assert(c.rax && !memcmp(&input,&output,sizeof input));

    W(_23); assert(c.rax==~0ULL); W(_111); assert(c.rax==10050);
    W(_4); assert(c.rax==~0ULL); W(_111); assert(c.rax==10051);
    uint64_t ptr=42;
    c.r9=PTR(&ptr); W(getaddrinfo); assert(c.rax==11001 && !ptr);
    W(WSACreateEvent); uint64_t event=c.rax;
    c.rcx=1; c.rdx=PTR(&event); c.r8=0; c.r9=0;
    W(WSAWaitForMultipleEvents); assert(c.rax==258);
    c.rcx=event; W(WSASetEvent); assert(c.rax);
    c.rcx=1; W(WSAWaitForMultipleEvents); assert(!c.rax);
    c.rcx=event; W(WSACloseEvent); assert(c.rax);
    ptr=42; stack[5]=PTR(&ptr); I_ole32_dll_CoCreateInstance(&c);
    assert(!ptr && (uint32_t)c.rax==0x80040154);

    unsigned char src[32]={0,248,0,0}, pixels[4*5+1]={0};
    pixels[20]=37;
    src[17]=248;
    assert(PSDecodeBC(1,src,16,1,5,pixels) && pixels[0]==255 && pixels[16]==255 && pixels[20]==37);
    assert(!PSDecodeBC(1,src,7,1,1,pixels));
    src[0]=0; src[1]=0; src[4]=3;
    assert(PSDecodeBC(1,src,8,1,1,pixels) && !pixels[3]);
    src[0]=4; src[9]=248;
    assert(PSDecodeBC(2,src,16,1,1,pixels) && pixels[3]==68);
    src[0]=255; src[1]=0; src[2]=2;
    assert(PSDecodeBC(3,src,16,1,1,pixels) && pixels[3]==218);

    // XInput gamepad state round-trip
    uint8_t xstate[16]={0};
    c.rcx=0; c.rdx=PTR(xstate);
    I_xinput1_3_dll__2(&c); assert(c.rax==1167); // disconnected by default
    PSRecompGamepadState pad={.connected=1,.buttons=0x1010,.left_trigger=200,.right_trigger=255,.thumb_lx=12345,.thumb_ly=-23456};
    PSRecompSetGamepad(&pad);
    c.rcx=0; c.rdx=PTR(xstate);
    I_xinput1_3_dll__2(&c);
    assert(c.rax==0 && rd32(PTR(xstate))>=1 && rd16(PTR(xstate+4))==0x1010 && xstate[6]==200 && xstate[7]==255);
    assert((int16_t)rd16(PTR(xstate+8))==12345 && (int16_t)rd16(PTR(xstate+10))==-23456);
    c.rcx=0; c.rdx=0; I_xinput1_3_dll__3(&c); assert(c.rax==0);
    c.rcx=1; c.rdx=PTR(xstate); I_xinput1_3_dll__2(&c); assert(c.rax==1167); // only player 0
    PSRecompSetGamepad(NULL);
    c.rcx=0; c.rdx=PTR(xstate); I_xinput1_3_dll__2(&c); assert(c.rax==1167);

    // Live CPU count consistency between PSRecompHostCpuCount, GetSystemInfo, and CPUID
    uint32_t ncpu = PSRecompHostCpuCount();
    assert(ncpu >= 2 && ncpu <= 8);
    uint8_t sysinfo[48] = {0};
    c.rcx = PTR(sysinfo);
    K(GetSystemInfo);
    assert(rd32(PTR(sysinfo + 32)) == ncpu);
    assert(rd64(PTR(sysinfo + 24)) == ((1ULL << ncpu) - 1ULL));
    c.rax = 1; c.rcx = 0;
    cpu_cpuid(&c);
    assert(((c.rbx >> 16) & 0xffu) == ncpu);
    // Guard against ID3D11DeviceContext interface ID drift (autorelease pool bypass)
    assert(PS_D3D11_IFACE_CONTEXT == 7u);

    // Held critical section unwind tracking + spin count + cross-thread exclusion
    uint8_t guest_cs[40]={0};
    c.rcx=PTR(guest_cs); c.rdx=512; K(InitializeCriticalSectionAndSpinCount);
    assert(c.rax == 1);
    c.rcx=PTR(guest_cs); K(EnterCriticalSection);
    assert(state.held_cs_count == 1);
    c.rcx=PTR(guest_cs); K(TryEnterCriticalSection);
    assert(c.rax == 1 && state.held_cs_count == 2);
    // Simulate a second thread trying to acquire while held by state.tid
    PSRecompThreadState other_state = {.tid = state.tid + 1};
    CPU other_cpu = {.thread = &other_state};
    other_cpu.rcx = PTR(guest_cs);
    I_kernel32_dll_TryEnterCriticalSection(&other_cpu);
    assert(other_cpu.rax == 0);
    PSRecompReleaseHeldCS(&state);
    assert(state.held_cs_count == 0);
    other_cpu.rcx = PTR(guest_cs);
    I_kernel32_dll_TryEnterCriticalSection(&other_cpu);
    assert(other_cpu.rax == 1 && other_state.held_cs_count == 1);
    other_cpu.rcx = PTR(guest_cs);
    I_kernel32_dll_LeaveCriticalSection(&other_cpu);
    assert(other_state.held_cs_count == 0);
    c.rcx=PTR(guest_cs); K(DeleteCriticalSection);

    // Nested LIFO and out-of-order LeaveCriticalSection fast-path + monotonic clock
    uint8_t cs_a[40]={0}, cs_b[40]={0};
    c.rcx=PTR(cs_a); K(InitializeCriticalSection);
    c.rcx=PTR(cs_b); K(InitializeCriticalSection);
    c.rcx=PTR(cs_a); K(EnterCriticalSection);
    c.rcx=PTR(cs_b); K(EnterCriticalSection);
    assert(state.held_cs_count == 2 && state.held_cs_va[0] == PTR(cs_a) && state.held_cs_va[1] == PTR(cs_b));
    c.rcx=PTR(cs_a); K(LeaveCriticalSection); // out-of-order unlock
    assert(state.held_cs_count == 1 && state.held_cs_va[0] == PTR(cs_b));
    c.rcx=PTR(cs_b); K(LeaveCriticalSection); // LIFO unlock
    assert(state.held_cs_count == 0);
    c.rcx=PTR(cs_a); K(DeleteCriticalSection);
    c.rcx=PTR(cs_b); K(DeleteCriticalSection);
    uint64_t t0 = PSRecompMonotonicNs(), t1 = PSRecompMonotonicNs();
    assert(t0 > 0 && t1 >= t0);

    // Heap realloc preserves contents, zero-fills tail, and keeps list intact
    uint64_t hr = ps_heap_alloc(32, 1);
    assert(hr && heap_size_impl(hr) == 32);
    memset((void *)(uintptr_t)hr, 0xAB, 32);
    hr = heap_realloc_impl(hr, 96, 1);
    assert(hr && heap_size_impl(hr) == 96);
    for (int i = 0; i < 32; ++i) assert(((uint8_t *)(uintptr_t)hr)[i] == 0xAB);
    for (int i = 32; i < 96; ++i) assert(((uint8_t *)(uintptr_t)hr)[i] == 0);
    assert(ps_heap_free(hr) == 1);
    PSRecompThreadCleanup(&state);
    assert(state.wait_cond == NULL);

    // Session reset & memory reclamation (heap tracking + FMOD + Win32 re-init)
    uint64_t h1 = ps_heap_alloc(128, 1), h2 = ps_heap_alloc(256, 1);
    assert(h1 && h2 && heap_size_impl(h1) == 128 && heap_size_impl(h2) == 256);
    assert(ps_heap_free(h1) == 1);
    assert(g_heap_head != NULL);
    assert(PSRecompStopWorkers(100) == 1);
    assert(g_d3d_com_mapped && g_d3d_obj_mem && g_d3d_vtbl_mem);
    PSRecompFmodReset();
    PSRecompWin32Reset();
    assert(g_heap_head == NULL);
    assert(!g_d3d_com_mapped && !g_d3d_obj_mem && !g_d3d_vtbl_mem);
    assert(!g_d3d_bridge.obj_base && !g_d3d_bridge.vtbl_base);
    PSRecompWin32Init();
    assert(g_d3d_com_mapped && g_d3d_obj_mem && g_d3d_vtbl_mem);
    assert(g_d3d_bridge.obj_base == PTR(g_d3d_obj_mem));
    assert(g_d3d_bridge.vtbl_base == PTR(g_d3d_vtbl_mem));
    uint64_t h3 = ps_heap_alloc(64, 1);
    assert(h3 && heap_size_impl(h3) == 64 && ps_heap_free(h3) == 1 && g_heap_head == NULL);
    PSRecompWin32Reset();
    assert(!g_d3d_com_mapped && !g_d3d_obj_mem && !g_d3d_vtbl_mem);

    puts("PASS  Silent FMOD callbacks, profile directories, file isolation, offline sockets, event waits, missing COM, XInput and BC1-3");
}
