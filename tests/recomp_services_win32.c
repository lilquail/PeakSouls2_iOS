// Win32 kernel32, sync, waits, heap, sockets, COM, CPUID, and session reset tests.
#include "../src/recomp/recomp_win32.c"
#include "../src/recomp/recomp_sync.c"
#include "recomp_test_common.h"

// Synthetic branch targets let us test dispatch without a mapped game image.
static void count_jump(CPU *c) { ++c->rax; }
const GFunc gfuncs[] = {{0x140000100ULL, count_jump}, {0x140000125ULL, count_jump}};
const GSection gsections[1] = {0};
const GImport gimports[1] = {0};
const int ngfuncs = 2, ngsections = 0, ngimports = 0;
const uint64_t gimage_base = 0x140000000ULL, gimage_size = 0x1000, gentry = 0;
const uint64_t gtls_start = 0, gtls_end = 0, gtls_index = 0;

static void test_shared_return(void) {
    uint64_t stack[4] = {0};
    CPU c = {0};
    c.resume_at = c.ret_target = gfuncs[1].addr;
    c.resume_rsp = c.rsp = PTR(stack + 1);
    // At the original depth the caller resumes the continuation itself.
    call_ind_tail(&c);
    call_ind_slow(&c, c.ret_target);
    rt_arxan_ret_tail(&c);
    rt_arxan_ret(&c, c.ret_target);
    assert(!c.rax && c.rsp == PTR(stack + 1));
    // A branch to that address from a nested frame must still execute.
    c.rsp -= 8;
    call_ind_tail(&c);
    call_ind_slow(&c, c.ret_target);
    rt_arxan_ret_tail(&c);
    rt_arxan_ret(&c, c.ret_target);
    assert(c.rax == 4 && c.rsp == PTR(stack));
    c.rsp = c.resume_rsp;
    c.ret_target = gfuncs[0].addr;
    call_ind_tail(&c);
    assert(c.rax == 5 && c.resume_at == gfuncs[1].addr);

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

typedef struct { uint64_t hs[2]; unsigned count, all; } WaitArgs;
static DWORD WINAPI run_wait(void *p) {
    WaitArgs *args = p;
    return wait_handles_impl(args->count, args->hs, args->all, 3000, NULL, GetCurrentThreadId(), 0, 0);
}

static void await_waiters(unsigned expected) {
    DWORD start = GetTickCount();
    for (;;) {
        unsigned count = 0;
        ps_mutex_lock(&g_sync_lock);
        for (unsigned i = 1; i < MAX_HANDLES; ++i) {
            WaitLink *prev = NULL;
            for (WaitLink *p = wait_queues[i].head; p; p = p->next) {
                assert(p->prev == prev);
                prev = p;
                if (p->wait->result == WAIT_TIMEOUT && handle_index(p->wait->handles[0]) == i) ++count;
            }
            assert(prev == wait_queues[i].tail);
        }
        ps_mutex_unlock(&g_sync_lock);
        if (count == expected) return;
        assert(GetTickCount() - start < 2000);
        Sleep(1);
    }
}

static void test_pulse(int manual) {
    CPU c = {0};
    c.rdx = manual; K(CreateEventW); uint64_t ev = c.rax;
    c.rcx = ev; K(PulseEvent); assert(c.rax);
    assert(wait_handles_impl(1, &ev, 0, 0, NULL, 1, 0, 0) == WAIT_TIMEOUT);
    c.rdx = 1; K(CreateEventW); uint64_t other = c.rax;
    WaitArgs args = {{other, ev}, 2, 0};
    HANDLE threads[2];
    for (int i = 0; i < 2; ++i) {
        threads[i] = CreateThread(NULL, 0, run_wait, &args, 0, NULL);
        assert(threads[i]);
    }
    await_waiters(2);
    c.rcx = ev; K(PulseEvent); assert(c.rax);
    await_waiters(manual ? 0 : 1);
    if (!manual) K(PulseEvent);
    assert(WaitForMultipleObjects(2, threads, TRUE, 3000) == WAIT_OBJECT_0);
    for (int i = 0; i < 2; ++i) {
        DWORD code;
        assert(GetExitCodeThread(threads[i], &code) && code == 1);
        CloseHandle(threads[i]);
    }
    args.all = 1;
    HANDLE all = CreateThread(NULL, 0, run_wait, &args, 0, NULL);
    await_waiters(1);
    c.rcx = ev; K(PulseEvent);
    c.rcx = other; K(SetEvent);
    c.rcx = ev; K(PulseEvent);
    DWORD code;
    assert(WaitForSingleObject(all, 3000) == WAIT_OBJECT_0 && GetExitCodeThread(all, &code) && code == 0);
    CloseHandle(all);
    assert(wait_handles_impl(1, &ev, 0, 0, NULL, 1, 0, 0) == WAIT_TIMEOUT);
    c.rcx = ev; K(CloseHandle);
    c.rcx = other; K(CloseHandle);
}

static void test_targeted_waits(void) {
    CPU c = {0};
    c.rdx = 0; c.r8 = 3; K(CreateSemaphoreW); uint64_t sem = c.rax;
    c.rdx = 1; c.r8 = 0; K(CreateEventW); uint64_t gate = c.rax;
    c.rdx = 0; K(CreateEventW); uint64_t unrelated = c.rax;
    WaitArgs args[5] = {{{sem, gate}, 2, 1}, {{sem}, 1, 0}, {{sem}, 1, 0}, {{sem}, 1, 0}, {{unrelated}, 1, 0}};
    HANDLE threads[5];
    for (unsigned i = 0; i < 5; i++) {
        threads[i] = CreateThread(NULL, 0, run_wait, &args[i], 0, NULL);
        assert(threads[i]);
        await_waiters(i + 1);
    }

    // A blocked wait-all must not take permits from ready waiters.
    c.rcx = sem; c.rdx = 2; c.r8 = 0; K(ReleaseSemaphore);
    assert(WaitForMultipleObjects(2, threads + 1, TRUE, 2000) == WAIT_OBJECT_0);
    await_waiters(3);
    assert(wait_handles_impl(1, &sem, 0, 1, NULL, 1, 0, 0) == WAIT_TIMEOUT);
    c.rcx = gate; K(SetEvent);
    c.rcx = sem; K(ReleaseSemaphore);
    assert(WaitForSingleObject(threads[0], 2000) == WAIT_OBJECT_0);
    assert(WaitForSingleObject(threads[3], 2000) == WAIT_OBJECT_0);
    await_waiters(1);
    c.rcx = unrelated; K(SetEvent); K(ResetEvent);
    assert(WaitForMultipleObjects(5, threads, TRUE, 2000) == WAIT_OBJECT_0);
    for (unsigned i = 0; i < 5; i++) {
        DWORD code;
        assert(GetExitCodeThread(threads[i], &code) && code == 0);
        CloseHandle(threads[i]);
    }
    await_waiters(0);
    c.rcx = sem; K(CloseHandle);
    c.rcx = gate; K(CloseHandle);
    c.rcx = unrelated; K(CloseHandle);
}

static void test_wait_queue_unlink(void) {
    CPU c = {0};
    uint64_t hs[64];
    for (unsigned i = 0; i < 64; ++i) {
        K(CreateEventW);
        hs[i] = c.rax;
        assert(handle_index(hs[i]));
    }
    // Timeouts must unlink even the last slot of a maximum-size wait.
    assert(wait_handles_impl(64, hs, 0, 1, NULL, 1, 0, 0) == WAIT_TIMEOUT);
    for (unsigned i = 0; i < 64; ++i) {
        WaitQueue *q = &wait_queues[handle_index(hs[i])];
        assert(!q->head && !q->tail);
    }
    // Complete the middle waiter through its second handle. The first
    // handle still has two waiters and must release them in FIFO order.
    WaitArgs args[3] = {{{hs[0]}, 1, 0}, {{hs[0], hs[1]}, 2, 0}, {{hs[0]}, 1, 0}};
    HANDLE threads[3];
    for (unsigned i = 0; i < 3; ++i) {
        threads[i] = CreateThread(NULL, 0, run_wait, &args[i], 0, NULL);
        assert(threads[i]);
        await_waiters(i + 1);
    }
    c.rcx = hs[1]; K(SetEvent);
    DWORD code;
    assert(WaitForSingleObject(threads[1], 2000) == WAIT_OBJECT_0);
    assert(GetExitCodeThread(threads[1], &code) && code == 1);
    await_waiters(2);
    c.rcx = hs[0]; K(SetEvent);
    assert(WaitForSingleObject(threads[0], 2000) == WAIT_OBJECT_0);
    assert(WaitForSingleObject(threads[2], 0) == WAIT_TIMEOUT);
    K(SetEvent);
    assert(WaitForSingleObject(threads[2], 2000) == WAIT_OBJECT_0);
    for (unsigned i = 0; i < 3; ++i) CloseHandle(threads[i]);
    await_waiters(0);
    for (unsigned i = 0; i < 64; ++i) {
        c.rcx = hs[i]; K(CloseHandle);
    }
}

static unsigned locale_calls;
static void check_locale(CPU *c) {
    assert(!wcscmp((WCHAR *)(uintptr_t)c->rcx, L"00000409"));
    ++locale_calls;
    c->rax = 0;
}

void test_recomp_win32(void) {
    test_shared_return();
    test_pulse(0);
    test_pulse(1);
    test_targeted_waits();
    test_wait_queue_unlink();

    CPU c = {0};
    PSRecompThreadState state = {0};
    uint64_t stack[16] = {0};
    c.rsp = PTR(stack);
    c.thread = &state;

    // Locale enumeration callback
    uint64_t nested_stack[64];
    c.rsp = PTR(nested_stack + 64);
    c.rcx = PSRecompHostFn(check_locale, "EnumLocalesProc");
    c.rdx = LCID_INSTALLED; K(EnumSystemLocalesW);
    assert(c.rax && locale_calls == 1 && c.rsp == PTR(nested_stack + 64));
    c.rdx = LCID_ALTERNATE_SORTS; K(EnumSystemLocalesW); assert(c.rax && locale_calls == 1);
    c.rdx = LCID_INSTALLED | LCID_SUPPORTED; K(EnumSystemLocalesW);
    assert(!c.rax && state.last_error == ERROR_INVALID_FLAGS && locale_calls == 1);
    c.rsp = PTR(stack);

    // SystemTime <-> FileTime round-trip
    SYSTEMTIME input = {2024, 2, 4, 29, 17, 5, 8, 900}, output;
    FILETIME timestamp;
    c.rcx = PTR(&input); c.rdx = PTR(&timestamp); K(SystemTimeToFileTime); assert(c.rax);
    c.rcx = PTR(&timestamp); c.rdx = PTR(&output); K(FileTimeToSystemTime);
    assert(c.rax && !memcmp(&input, &output, sizeof input));

    // Offline sockets & missing COM class
    W(_23); assert(c.rax == ~0ULL); W(_111); assert(c.rax == 10050);
    W(_4); assert(c.rax == ~0ULL); W(_111); assert(c.rax == 10051);
    uint64_t ptr = 42;
    c.r9 = PTR(&ptr); W(getaddrinfo); assert(c.rax == 11001 && !ptr);
    W(WSACreateEvent); uint64_t event = c.rax;
    c.rcx = 1; c.rdx = PTR(&event); c.r8 = 0; c.r9 = 0;
    W(WSAWaitForMultipleEvents); assert(c.rax == 258);
    c.rcx = event; W(WSASetEvent); assert(c.rax);
    c.rcx = 1; W(WSAWaitForMultipleEvents); assert(!c.rax);
    // WSAEnumNetworkEvents must reset the passed manual-reset event handle
    c.rcx = 0; c.rdx = event; c.r8 = 0; W(WSAEnumNetworkEvents); assert(c.rax == ~0ULL);
    c.rcx = 1; c.rdx = PTR(&event); c.r8 = 0; c.r9 = 0;
    W(WSAWaitForMultipleEvents); assert(c.rax == 258);
    c.rcx = event; W(WSACloseEvent); assert(c.rax);
    ptr = 42; stack[5] = PTR(&ptr); I_ole32_dll_CoCreateInstance(&c);
    assert(!ptr && (uint32_t)c.rax == 0x80040154);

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
    uint8_t guest_cs[40] = {0};
    c.rcx = PTR(guest_cs); c.rdx = 512; K(InitializeCriticalSectionAndSpinCount);
    assert(c.rax == 1);
    c.rcx = PTR(guest_cs); K(EnterCriticalSection);
    assert(state.held_cs_count == 1);
    c.rcx = PTR(guest_cs); K(TryEnterCriticalSection);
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
    c.rcx = PTR(guest_cs); K(DeleteCriticalSection);

    // Nested LIFO and out-of-order LeaveCriticalSection fast-path + monotonic clock
    uint8_t cs_a[40] = {0}, cs_b[40] = {0};
    c.rcx = PTR(cs_a); K(InitializeCriticalSection);
    c.rcx = PTR(cs_b); K(InitializeCriticalSection);
    c.rcx = PTR(cs_a); K(EnterCriticalSection);
    c.rcx = PTR(cs_b); K(EnterCriticalSection);
    assert(state.held_cs_count == 2 && state.held_cs_va[0] == PTR(cs_a) && state.held_cs_va[1] == PTR(cs_b));
    c.rcx = PTR(cs_a); K(LeaveCriticalSection); // out-of-order unlock
    assert(state.held_cs_count == 1 && state.held_cs_va[0] == PTR(cs_b));
    c.rcx = PTR(cs_b); K(LeaveCriticalSection); // LIFO unlock
    assert(state.held_cs_count == 0);
    c.rcx = PTR(cs_a); K(DeleteCriticalSection);
    c.rcx = PTR(cs_b); K(DeleteCriticalSection);
    uint64_t t0 = PSRecompMonotonicNs(), t1 = PSRecompMonotonicNs();
    assert(t0 > 0 && t1 >= t0);
    uint64_t qf = 0, q0 = 0, q1 = 0;
    c.rcx = PTR(&qf); K(QueryPerformanceFrequency); assert(c.rax == 1 && qf == PSRecompQpcFreq() && qf > 0);
    c.rcx = PTR(&q0); K(QueryPerformanceCounter); assert(c.rax == 1);
    c.rcx = PTR(&q1); K(QueryPerformanceCounter); assert(c.rax == 1 && q1 >= q0);

    // Lock-free single-event fast-path: auto-reset consumes once, manual-reset stays set,
    // closed/invalid handles return WAIT_FAILED with ERROR_INVALID_HANDLE.
    c.rcx = 0; c.rdx = 0; c.r8 = 1; c.r9 = 0; K(CreateEventW);
    uint64_t ev_auto = c.rax; assert(ev_auto >= HANDLE_BASE);
    c.rcx = ev_auto; c.rdx = 0; K(WaitForSingleObject); assert(c.rax == 0);
    c.rcx = ev_auto; c.rdx = 0; K(WaitForSingleObject); assert(c.rax == 0x102u);
    c.rcx = ev_auto; K(SetEvent); assert(c.rax == 1);
    c.rcx = ev_auto; c.rdx = 0; K(WaitForSingleObject); assert(c.rax == 0);
    c.rcx = ev_auto; K(CloseHandle); assert(c.rax == 1);
    state.last_error = 0;
    c.rcx = ev_auto; c.rdx = 0; K(WaitForSingleObject);
    assert(c.rax == 0xffffffffu && state.last_error == 6u);

    // Win32Event::Wait native override (0x140889960): leaves normal manual-reset
    // callers signaled, but resets RPCSystemImpl::run's fallback event (0x1406c4cc6).
    c.rcx = 0; c.rdx = 1; c.r8 = 1; c.r9 = 0; K(CreateEventW);
    uint64_t ev_man = c.rax; assert(ev_man);
    uint64_t ev_wrap[2] = {0, ev_man};
    uint64_t ret_slot = 0x140100000ull;
    c.rsp = PTR(&ret_slot);
    c.rcx = PTR(ev_wrap); c.rdx = 100000u; ps_native_win32_event_wait(&c); assert(c.rax == 0);
    c.rcx = ev_man; c.rdx = 0; K(WaitForSingleObject); assert(c.rax == 0);
    ret_slot = 0x1406c4cc6ull;
    c.rcx = PTR(ev_wrap); c.rdx = 100000u; ps_native_win32_event_wait(&c); assert(c.rax == 0);
    c.rcx = PTR(ev_wrap); c.rdx = 0u; ps_native_win32_event_wait(&c); assert(c.rax == 0xfffffffdu);
    ev_wrap[1] = 0;
    c.rcx = PTR(ev_wrap); c.rdx = 0u; ps_native_win32_event_wait(&c); assert(c.rax == 0xfffffffcu);
    c.rsp = PTR(stack);
    c.rcx = ev_man; K(CloseHandle); assert(c.rax == 1);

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
}

int main(void) {
    // iOS binds its overlay before running PSRecompInit on the game thread.
    PSRecompSetGamepad(&(PSRecompGamepadState){.connected = 1, .buttons = 0x0200});
    PSRecompInit("Game", NULL);
    test_recomp_misc_init_pad();
    PSRecompSetGamepad(NULL);

    test_recomp_fmod();
    test_recomp_misc();
    test_recomp_files();
    test_recomp_win32();

    puts("PASS  Silent FMOD callbacks, profile directories, file isolation, offline sockets, event waits, missing COM, XInput and BC1-3");
    return 0;
}
