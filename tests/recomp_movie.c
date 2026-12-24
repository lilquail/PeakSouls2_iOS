// Exercise Scholar's New Game movie controller in a separate Windows process.
// The player is a test double. No video, audio, live session or save is needed.
#include "recomp_rt.h"
#include <assert.h>
#include <stdio.h>
#include <wchar.h>

static const uint64_t ENTER = 0x1400fdcd0ULL, LEAVE = 0x1400feae0ULL, UPDATE = 0x1400ff220ULL;
static unsigned available, playing, done, starts, skips, releases, aborts;
static uintptr_t expected;

static void receiver(CPU *c) {
    assert(c->rcx == expected);
    c->rsp += 8;
}

void movie_start(CPU *c) {
    receiver(c);
    assert(!playing);
    ++starts;
    done = 0;
    c->rax = playing = available;
}
void movie_finished(CPU *c) {
    receiver(c);
    assert(playing);
    c->rax = done;
}
void movie_release(CPU *c) {
    receiver(c);
    assert(playing && done);
    playing = 0;
    ++releases;
}
void movie_skip(CPU *c) {
    receiver(c);
    assert(playing && !done);
    ++skips;
}
void movie_abort(CPU *c) {
    receiver(c);
    assert(playing);
    playing = 0;
    ++aborts;
}

static uint64_t run(CPU *c, uint64_t fn, void *arg) {
    uint64_t sp = c->rsp, args[] = {(uintptr_t)arg};
    uint64_t result = PSRecompGuestCall(c, fn, 1, args);
    c->rsp = sp;
    return result;
}

int main(int argc, char **argv) {
    if (argc != 3) return 2;
    PSRecompInit(argv[1], NULL);
    if (!PSRecompLoadImage(argv[2])) return 3;
    CPU *c = PSRecompCreateCPU(8u << 20);
    assert(c);
    uint8_t movie[0x100] = {0};
    expected = (uintptr_t)movie;
    // The path getter and DirectShow constructor run without any substitutions.
    uint64_t path = run(c, 0x14048ead0ULL, movie);
    assert(!wcscmp((wchar_t *)path, L"title:/movie/prologue.wmv"));
    uint8_t graph[0x90] = {0};
    wr64((uintptr_t)graph + 0x40, 0x1234);
    uint32_t hr = (uint32_t)run(c, 0x140fe7290ULL, graph);
    printf("Movie %ls, DirectShow HRESULT 0x%08x\n", (wchar_t *)path, hr);
    assert(hr == 0x80040154u && !rd64((uintptr_t)graph + 0x40));
    // Exercise the caller as well, including CoInitialize and the real
    // virtual cleanup on failed graph creation. No source filter is opened.
    wr64((uintptr_t)graph, 0x141291178ULL);
    uint64_t config[2] = {expected, 0};
    uint64_t args[2] = {(uintptr_t)graph, (uintptr_t)config};
    uint64_t sp = c->rsp;
    uint64_t ok = PSRecompGuestCall(c, 0x140fe6b30ULL, 2, args);
    c->rsp = sp;
    assert(!(uint8_t)ok && graph[0x74] && !rd64((uintptr_t)graph + 0x48));

    // Supply just the game services touched by the compiled scene controller.
    uint8_t world[0x2300] = {0}, director[0x180] = {0}, state[0x38] = {0};
    uint8_t user[0x100] = {0}, profile[0x1400] = {0}, scene[0x600] = {0};
    uint8_t hub[0x100] = {0}, ui[0x60] = {0}, display[0x200] = {0};
    uint8_t input[0x900] = {0}, reader[0x20] = {0};
    wr64(0x1416148f0ULL, (uintptr_t)world);
    wr64((uintptr_t)world + 0x22e0, (uintptr_t)director);
    wr64((uintptr_t)director + 0x140, expected);
    wr64((uintptr_t)world + 0xa8, (uintptr_t)user);
    wr64((uintptr_t)user + 0xd8, (uintptr_t)profile);
    wr64(0x14160de10ULL, (uintptr_t)scene);
    wr64(0x1416751f8ULL, (uintptr_t)hub);
    wr64((uintptr_t)hub + 0x50, (uintptr_t)ui);
    wr64((uintptr_t)ui + 0x10, (uintptr_t)display);
    wr64((uintptr_t)hub + 0x60, (uintptr_t)reader);
    wr64((uintptr_t)reader, (uintptr_t)input);
    wr32((uintptr_t)input + 0x2ac, 1);
    const uintptr_t phase = (uintptr_t)state + 0x10;

    profile[0x1d9] = 4;
    run(c, ENTER, state);
    assert(rd32(phase) == 3 && !starts);
    run(c, LEAVE, state);
    profile[0x1d9] = 0;
    run(c, ENTER, state);
    assert(rd32(phase) == 3 && starts == 1 && !playing);
    run(c, LEAVE, state);

    available = 1;
    run(c, ENTER, state);
    assert(rd32(phase) == 1 && playing);
    // 6,030 frames at 24 fps with 60 game updates per second.
    for (unsigned i = 0; i < 15075; ++i) {
        run(c, UPDATE, state);
        assert(rd32(phase) == 1);
    }
    done = 1;
    run(c, UPDATE, state);
    assert(rd32(phase) == 3 && releases == 1);
    run(c, LEAVE, state);

    run(c, ENTER, state);
    input[0x30] = 0x10;
    for (unsigned i = 0; i < 40; ++i) {
        run(c, UPDATE, state);
        assert(rd32(phase) == 2 && skips == 1);
    }
    done = 1;
    run(c, UPDATE, state);
    assert(rd32(phase) == 3 && releases == 2 && skips == 1);
    run(c, LEAVE, state);

    for (unsigned skip = 0; skip < 2; ++skip) {
        input[0x30] = skip ? 0x10 : 0;
        run(c, ENTER, state);
        run(c, UPDATE, state);
        assert(rd32(phase) == 1 + skip);
        run(c, LEAVE, state);
        assert(!rd32(phase) && aborts == 1 + skip && !playing);
    }
    PSRecompDestroyCPU(c);
    puts("PASS  New Game movie eligibility, missing media, completion, skip and cancellation");
    return 0;
}
