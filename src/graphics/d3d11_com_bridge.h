// Freestanding C11 Win64 x64 Guest COM Vtable Bridge for D3D11.0 / DXGI 1.0.
// Maps synthetic guest COM object pointers, vtables, method thunks, and Map()
// windows onto PSD3D11Runtime without exposing raw host pointers to the guest.
#ifndef PEAKSOULS_D3D11_COM_BRIDGE_H
#define PEAKSOULS_D3D11_COM_BRIDGE_H

#include <stddef.h>
#include <stdint.h>
#include "d3d11_runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

// Dedicated synthetic guest virtual address ranges (disjoint from PE/stack/heap/imports):
//   Objects: 0x6200_0000_0000 + handle_id * 16  (first 8 bytes = vtable guest VA)
//   Vtables: 0x6201_0000_0000 + iface * 0x1000  (slot * 8 = thunk guest VA)
//   Thunks:  0x6202_0000_0000 + iface * 0x1000 + slot * 8
//   Map win: 0x6210_0000_0000 + (handle_id << 24)  (up to 16 MiB per mapped resource)
#define PS_D3D11_OBJ_BASE    0x620000000000ULL
#define PS_D3D11_OBJ_END     (PS_D3D11_OBJ_BASE + PS_D3D11_MAX_OBJECTS * 16ULL)
#define PS_D3D11_VTBL_BASE   0x620100000000ULL
#define PS_D3D11_VTBL_END    0x620100020000ULL
#define PS_D3D11_THUNK_BASE  0x620200000000ULL
#define PS_D3D11_THUNK_END   0x620200020000ULL
#define PS_D3D11_MAP_BASE    0x621000000000ULL
#define PS_D3D11_MAP_END     (PS_D3D11_MAP_BASE + ((uint64_t)PS_D3D11_MAX_OBJECTS << 24))

// Interface ID for ID3D11DeviceContext in thunk/vtable addresses (shared with recomp_win32.c).
#define PS_D3D11_IFACE_CONTEXT 7u

// Register indices matching x86-64 architectural order (RAX=0 .. R15=15)
enum {
    PS_X64_RAX = 0, PS_X64_RCX = 1, PS_X64_RDX = 2, PS_X64_RBX = 3,
    PS_X64_RSP = 4, PS_X64_RBP = 5, PS_X64_RSI = 6, PS_X64_RDI = 7,
    PS_X64_R8  = 8, PS_X64_R9  = 9
};

typedef struct PSGuestMemOps {
    void *user;
    int (*read_mem)(void *u, uint64_t guest_va, void *dst, size_t size);
    int (*write_mem)(void *u, uint64_t guest_va, const void *src, size_t size);
} PSGuestMemOps;

#define PS_D3D11_MAX_MAPPED 64

typedef struct PSD3D11MappedEntry {
    PSHandleId id;
    uint32_t   size;
    void      *host_ptr;
} PSD3D11MappedEntry;

typedef struct PSD3D11ComBridge {
    PSD3D11Runtime     *rt;
    PSGuestMemOps       mem;
    PSD3D11MappedEntry  mapped[PS_D3D11_MAX_MAPPED];
    uint64_t            (*clock_ns)(void);
    uint64_t            last_timestamp;
    uint32_t            dispatch_count;
    uint32_t            unhandled_count;
    uint32_t            last_unhandled_iface;
    uint32_t            last_unhandled_slot;
    uint64_t            obj_base;  // defaults to PS_D3D11_OBJ_BASE; overridable for host heap COM tables
    uint64_t            vtbl_base; // defaults to PS_D3D11_VTBL_BASE; overridable for host heap COM tables
    uint8_t             direct_host_mem; // 1 = guest VAs are native host pointers (static recomp)
    uint8_t             scratch[65536]; // temp copy buffer for guest->host uploads/DXBC
} PSD3D11ComBridge;

void PSD3D11ComInit(PSD3D11ComBridge *b, PSD3D11Runtime *rt, const PSGuestMemOps *mem);

// Guest pointer <-> handle conversion
uint64_t   PSD3D11ComHandleToGuest(PSHandleId id);
PSHandleId PSD3D11ComGuestToHandle(uint64_t guest_va);
uint64_t   PSD3D11ComHandleToGuestEx(const PSD3D11ComBridge *b, PSHandleId id);
PSHandleId PSD3D11ComGuestToHandleEx(const PSD3D11ComBridge *b, uint64_t guest_va);

// Returns 1 if guest_va falls inside synthetic COM object/vtable/Map ranges and was serviced.
int PSD3D11ComTryRead(PSD3D11ComBridge *b, uint64_t guest_va, void *dst, size_t size);
int PSD3D11ComTryWrite(PSD3D11ComBridge *b, uint64_t guest_va, const void *src, size_t size);

// Returns 1 if ip is inside [PS_D3D11_THUNK_BASE, PS_D3D11_THUNK_END).
int PSD3D11ComIsThunk(uint64_t ip);

// Direct Win64 import handlers (callee expects Win64 ABI: RCX/RDX/R8/R9 + [RSP+0x28..];
// does NOT pop the return address—the caller's import dispatch pops [RSP] as usual).
int PSD3D11ComCreateDXGIFactory(PSD3D11ComBridge *b, uint64_t regs[16]);
int PSD3D11ComD3D11CreateDevice(PSD3D11ComBridge *b, uint64_t regs[16]);

// Indirect COM method thunk dispatcher (ip in [PS_D3D11_THUNK_BASE, PS_D3D11_THUNK_END)).
// Sets regs[PS_X64_RAX]. Does NOT pop [RSP]; returns 1 if handled, 0 if unhandled slot.
int PSD3D11ComDispatch(PSD3D11ComBridge *b, uint64_t regs[16], uint64_t ip);
int PSD3D11ComDispatchXmm(PSD3D11ComBridge *b, uint64_t regs[16], uint32_t xmm3_f32_bits, uint64_t ip);

#ifdef __cplusplus
}
#endif

#endif
