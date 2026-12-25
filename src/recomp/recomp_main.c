// Local native runner for statically recompiled DarkSoulsII.exe (Windows/POSIX bring-up).
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mmsystem.h>
#endif

#include "recomp_rt.h"
#include "../audio/audio_mixer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static CPU *g_main_cpu = NULL;

// Resolve a host code pointer to the nearest preceding compiled guest function.
static int resolve_host_fn(uintptr_t hip, uint64_t *out_guest, uintptr_t *out_off) {
    uint64_t best_guest = 0;
    uintptr_t best_host = 0;
    for (int i = 0; i < ngfuncs; i++) {
        uintptr_t fn = (uintptr_t)gfuncs[i].fn;
        if (fn <= hip && fn > best_host) {
            best_host = fn;
            best_guest = gfuncs[i].addr;
        }
    }
    if (!best_host || (hip - best_host) > (1u << 20)) return 0;
    *out_guest = best_guest;
    *out_off = hip - best_host;
    return 1;
}

// Resolve a guest image VA to the nearest preceding entry in gfuncs[] (sorted by addr).
static int resolve_guest_va(uint64_t va, uint64_t *out_base, uint64_t *out_off) {
    if (va < gimage_base || va >= gimage_base + gimage_size || ngfuncs <= 0) return 0;
    int lo = 0, hi = ngfuncs - 1, best = -1;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1;
        if (gfuncs[mid].addr <= va) {
            best = mid;
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    if (best < 0) return 0;
    *out_base = gfuncs[best].addr;
    *out_off = va - gfuncs[best].addr;
    return 1;
}

#ifdef _WIN32
static LONG WINAPI crash_handler(EXCEPTION_POINTERS *ep) {
    EXCEPTION_RECORD *er = ep->ExceptionRecord;
    CPU *c = PSRecompCurrentCPU();
    int is_main = (!c || c == g_main_cpu);
    if (!c) c = g_main_cpu;

    uint32_t tid = (c && c->thread) ? ((PSRecompThreadState *)c->thread)->tid : 0;
    fprintf(stderr, "\n================ [recomp] CRASH ================\n");
    fprintf(stderr, "Exception: 0x%08lx at host_ip=%p (tid=%u%s)",
            (unsigned long)er->ExceptionCode, er->ExceptionAddress,
            tid, is_main ? ", main" : ", worker");
    if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2) {
        const char *op = er->ExceptionInformation[0] == 0 ? "READ" :
                         er->ExceptionInformation[0] == 1 ? "WRITE" : "EXEC";
        fprintf(stderr, " [%s addr=0x%llx]", op, (unsigned long long)er->ExceptionInformation[1]);
    }
    uint64_t gfn_va = 0;
    uintptr_t gfn_off = 0;
    if (resolve_host_fn((uintptr_t)er->ExceptionAddress, &gfn_va, &gfn_off)) {
        fprintf(stderr, " -> F_%llx+0x%llx", (unsigned long long)gfn_va, (unsigned long long)gfn_off);
    }
    fprintf(stderr, "\n");

    // Native stack backtrace mapped back to compiled F_140xxxxxx functions.
    void *bt[16];
    USHORT nframes = RtlCaptureStackBackTrace(0, 16, bt, NULL);
    fprintf(stderr, "Backtrace (%u frames):\n", (unsigned)nframes);
    for (USHORT i = 0; i < nframes; ++i) {
        uint64_t fv = 0;
        uintptr_t fo = 0;
        if (resolve_host_fn((uintptr_t)bt[i], &fv, &fo)) {
            fprintf(stderr, "  #%02u  %p  F_%llx+0x%llx\n",
                    (unsigned)i, bt[i], (unsigned long long)fv, (unsigned long long)fo);
        } else {
            fprintf(stderr, "  #%02u  %p  (host/runtime)\n", (unsigned)i, bt[i]);
        }
    }

    if (c) {
        fprintf(stderr, "Guest CPU (fn=0x%llx resume_at=0x%llx resume_rsp=0x%llx):\n",
                (unsigned long long)c->fn,
                (unsigned long long)c->resume_at,
                (unsigned long long)c->resume_rsp);
        fprintf(stderr, "  rax=%016llx rbx=%016llx rcx=%016llx rdx=%016llx\n",
                (unsigned long long)c->rax, (unsigned long long)c->rbx,
                (unsigned long long)c->rcx, (unsigned long long)c->rdx);
        fprintf(stderr, "  rsi=%016llx rdi=%016llx rbp=%016llx rsp=%016llx\n",
                (unsigned long long)c->rsi, (unsigned long long)c->rdi,
                (unsigned long long)c->rbp, (unsigned long long)c->rsp);
        fprintf(stderr, "  r8 =%016llx r9 =%016llx r10=%016llx r11=%016llx\n",
                (unsigned long long)c->r8, (unsigned long long)c->r9,
                (unsigned long long)c->r10, (unsigned long long)c->r11);
        fprintf(stderr, "  r12=%016llx r13=%016llx r14=%016llx r15=%016llx\n",
                (unsigned long long)c->r12, (unsigned long long)c->r13,
                (unsigned long long)c->r14, (unsigned long long)c->r15);

        if (c->rsp >= c->stack_lo && c->rsp + 64 <= c->stack_hi) {
            fprintf(stderr, "Guest stack [rsp+0x00..0x38]:\n");
            for (int k = 0; k < 8; ++k) {
                uint64_t val = rds64(c->rsp + (uint64_t)k * 8);
                uint64_t base = 0, off = 0;
                if (resolve_guest_va(val, &base, &off)) {
                    fprintf(stderr, "  [rsp+0x%02x] = 0x%016llx  (F_%llx+0x%llx)\n",
                            k * 8, (unsigned long long)val,
                            (unsigned long long)base, (unsigned long long)off);
                } else {
                    fprintf(stderr, "  [rsp+0x%02x] = 0x%016llx\n", k * 8, (unsigned long long)val);
                }
            }
        }
    }
    fprintf(stderr, "================================================\n");
    fflush(stderr);
    return EXCEPTION_EXECUTE_HANDLER;
}

// ---- Optional live Windows waveOut audio backend (dynamically loaded from winmm.dll) ----

typedef MMRESULT (WINAPI *pfn_waveOutOpen)(LPHWAVEOUT, UINT, LPCWAVEFORMATEX, DWORD_PTR, DWORD_PTR, DWORD);
typedef MMRESULT (WINAPI *pfn_waveOutPrepareHeader)(HWAVEOUT, LPWAVEHDR, UINT);
typedef MMRESULT (WINAPI *pfn_waveOutWrite)(HWAVEOUT, LPWAVEHDR, UINT);
typedef MMRESULT (WINAPI *pfn_waveOutUnprepareHeader)(HWAVEOUT, LPWAVEHDR, UINT);
typedef MMRESULT (WINAPI *pfn_waveOutReset)(HWAVEOUT);
typedef MMRESULT (WINAPI *pfn_waveOutClose)(HWAVEOUT);

static volatile LONG g_win_audio_run = 0;
static HANDLE g_win_audio_thread = NULL;

static DWORD WINAPI win_audio_thread(LPVOID arg) {
    (void)arg;
    HMODULE winmm = LoadLibraryA("winmm.dll");
    if (!winmm) return 0;
    pfn_waveOutOpen fn_open = (pfn_waveOutOpen)(void *)GetProcAddress(winmm, "waveOutOpen");
    pfn_waveOutPrepareHeader fn_prep = (pfn_waveOutPrepareHeader)(void *)GetProcAddress(winmm, "waveOutPrepareHeader");
    pfn_waveOutWrite fn_write = (pfn_waveOutWrite)(void *)GetProcAddress(winmm, "waveOutWrite");
    pfn_waveOutUnprepareHeader fn_unprep = (pfn_waveOutUnprepareHeader)(void *)GetProcAddress(winmm, "waveOutUnprepareHeader");
    pfn_waveOutReset fn_reset = (pfn_waveOutReset)(void *)GetProcAddress(winmm, "waveOutReset");
    pfn_waveOutClose fn_close = (pfn_waveOutClose)(void *)GetProcAddress(winmm, "waveOutClose");
    if (!fn_open || !fn_prep || !fn_write || !fn_unprep || !fn_reset || !fn_close) {
        FreeLibrary(winmm);
        return 0;
    }

    HANDLE ev = CreateEventA(NULL, FALSE, FALSE, NULL);
    WAVEFORMATEX wfx = {0};
    wfx.wFormatTag = WAVE_FORMAT_PCM;
    wfx.nChannels = 2;
    wfx.nSamplesPerSec = PS_AUDIO_SAMPLE_RATE;
    wfx.wBitsPerSample = 16;
    wfx.nBlockAlign = 4;
    wfx.nAvgBytesPerSec = PS_AUDIO_SAMPLE_RATE * 4;

    HWAVEOUT hwo = NULL;
    if (fn_open(&hwo, WAVE_MAPPER, &wfx, (DWORD_PTR)ev, 0, CALLBACK_EVENT) != MMSYSERR_NOERROR) {
        CloseHandle(ev);
        FreeLibrary(winmm);
        return 0;
    }

    enum { NBUF = 3, FRAMES = 1024 };
    int16_t pcm[NBUF][FRAMES * 2];
    float mixf[FRAMES * 2];
    WAVEHDR hdrs[NBUF];
    memset(pcm, 0, sizeof pcm);
    memset(hdrs, 0, sizeof hdrs);

    ps_audio_init();
    ps_audio_set_realtime(1);
    for (int i = 0; i < NBUF; ++i) {
        hdrs[i].lpData = (LPSTR)pcm[i];
        hdrs[i].dwBufferLength = FRAMES * 4;
        fn_prep(hwo, &hdrs[i], sizeof(WAVEHDR));
        fn_write(hwo, &hdrs[i], sizeof(WAVEHDR));
    }

    while (InterlockedCompareExchange(&g_win_audio_run, 1, 1) == 1) {
        WaitForSingleObject(ev, 50);
        for (int i = 0; i < NBUF; ++i) {
            if (hdrs[i].dwFlags & WHDR_DONE) {
                ps_audio_mix(mixf, FRAMES);
                for (int k = 0; k < FRAMES * 2; ++k) {
                    float s = mixf[k] * 32767.0f;
                    if (s > 32767.0f) s = 32767.0f;
                    if (s < -32768.0f) s = -32768.0f;
                    pcm[i][k] = (int16_t)s;
                }
                fn_write(hwo, &hdrs[i], sizeof(WAVEHDR));
            }
        }
    }

    fn_reset(hwo);
    for (int i = 0; i < NBUF; ++i) fn_unprep(hwo, &hdrs[i], sizeof(WAVEHDR));
    fn_close(hwo);
    CloseHandle(ev);
    FreeLibrary(winmm);
    ps_audio_shutdown();
    return 0;
}

static volatile LONG g_sampler_stop = 0;

static DWORD WINAPI sampler_thread(LPVOID arg) {
    (void)arg;
    for (int i = 0; i < 6 && !InterlockedCompareExchange(&g_sampler_stop, 0, 0); i++) {
        Sleep(1000);
        if (InterlockedCompareExchange(&g_sampler_stop, 0, 0)) break;
        if (g_main_cpu) {
            uint64_t rsp = g_main_cpu->rsp;
            PSRecompLog("[sample %ds] main fn=0x%llx rsp=0x%llx [rsp]=0x%llx +8=0x%llx +10=0x%llx +18=0x%llx +20=0x%llx\n",
                        i + 1, (unsigned long long)g_main_cpu->fn, (unsigned long long)rsp,
                        (unsigned long long)(rsp ? rds64(rsp) : 0),
                        (unsigned long long)(rsp ? rds64(rsp + 8) : 0),
                        (unsigned long long)(rsp ? rds64(rsp + 16) : 0),
                        (unsigned long long)(rsp ? rds64(rsp + 24) : 0),
                        (unsigned long long)(rsp ? rds64(rsp + 32) : 0));
        }
    }
    return 0;
}
#endif

static void print_usage(void) {
    fprintf(stderr,
        "Usage: scholar_recomp [options] [GameDir]\n"
        "  --game <dir>         Game folder containing DarkSoulsII.exe (or set PEAKSOULS_GAME)\n"
        "  --saves <dir>        Writable save root (default: PeakSoulsSaves)\n"
        "  --frames <N>         Exit cleanly after N presents (sets PEAKSOULS_TEST_FRAMES)\n"
        "  --press <spec>       Timed gamepad script, e.g. 920:A,1040:Down,1080:A[:hold]\n"
        "  --audio              Enable live Windows waveOut audio output\n"
        "  --trace-audio        Log FMOD bank loads and Event::start calls\n"
        "  --sample             Sample main thread PC/stack every 1s for 6s\n");
}

int main(int argc, char **argv) {
#ifdef _WIN32
    SetUnhandledExceptionFilter(crash_handler);
#endif
    const char *env_game = getenv("PEAKSOULS_GAME");
    const char *game_dir = (env_game && *env_game) ? env_game
        : "C:\\Program Files (x86)\\Steam\\steamapps\\common\\Dark Souls II Scholar of the First Sin\\Game";
    const char *save_dir = "PeakSoulsSaves";
    int sample_mode = 0;
    int audio_mode = getenv("PEAKSOULS_AUDIO") != NULL;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_usage();
            return 0;
        } else if (strcmp(argv[i], "--sample") == 0) {
            sample_mode = 1;
        } else if (strcmp(argv[i], "--audio") == 0) {
            audio_mode = 1;
        } else if (strcmp(argv[i], "--trace-audio") == 0) {
#ifdef _WIN32
            _putenv_s("PEAKSOULS_AUDIO_TRACE", "1");
#endif
        } else if (strcmp(argv[i], "--game") == 0 && i + 1 < argc) {
            game_dir = argv[++i];
        } else if (strcmp(argv[i], "--saves") == 0 && i + 1 < argc) {
            save_dir = argv[++i];
        } else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
#ifdef _WIN32
            _putenv_s("PEAKSOULS_TEST_FRAMES", argv[++i]);
#else
            ++i;
#endif
        } else if (strcmp(argv[i], "--press") == 0 && i + 1 < argc) {
#ifdef _WIN32
            _putenv_s("PEAKSOULS_TEST_PRESS", argv[++i]);
#else
            ++i;
#endif
        } else if (argv[i][0] != '-') {
            game_dir = argv[i];
        } else {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            print_usage();
            return 2;
        }
    }

    char exe_path[1024];
    snprintf(exe_path, sizeof exe_path, "%s\\DarkSoulsII.exe", game_dir);

    PSNativeSteamSession steam = {0};
    steam.appId = PS_SCHOLAR_APP_ID;
    steam.steamId = 76561198000000001ULL;

    // Keep test saves out of the installation and the user's desktop profile.
    if (!PSRecompSetSaveRoot(save_dir)) {
        fprintf(stderr, "Failed to initialize save root %s\n", save_dir);
        return 1;
    }
    PSRecompInit(game_dir, &steam);
    if (!PSRecompLoadImage(exe_path)) {
        fprintf(stderr, "Failed to load %s\n", exe_path);
        return 1;
    }

    CPU *c = PSRecompCreateCPU(8u << 20);
    if (!c) return 1;
    g_main_cpu = c;
#ifdef _WIN32
    HANDLE sampler_handle = NULL;
    if (audio_mode) {
        InterlockedExchange(&g_win_audio_run, 1);
        g_win_audio_thread = CreateThread(NULL, 0, win_audio_thread, NULL, 0, NULL);
        PSRecompLog("[audio] Windows live waveOut output enabled (48 kHz stereo)\n");
    }
    if (sample_mode) {
        InterlockedExchange(&g_sampler_stop, 0);
        sampler_handle = CreateThread(NULL, 0, sampler_thread, NULL, 0, NULL);
    }
#else
    (void)sample_mode; (void)audio_mode;
#endif
    PSRecompLog("[boot] Entering statically recompiled mainCRTStartup (0x%llx)...\n",
                (unsigned long long)gentry);
    uint64_t ret = PSRecompGuestCall(c, gentry, 0, NULL);
    PSRecompLog("[boot] mainCRTStartup returned %llu\n", (unsigned long long)ret);
#ifdef _WIN32
    if (sampler_handle) {
        InterlockedExchange(&g_sampler_stop, 1);
        WaitForSingleObject(sampler_handle, 1500);
        CloseHandle(sampler_handle);
    }
    if (g_win_audio_thread) {
        InterlockedExchange(&g_win_audio_run, 0);
        WaitForSingleObject(g_win_audio_thread, 1000);
        CloseHandle(g_win_audio_thread);
    }
#endif
    g_main_cpu = NULL;
    PSRecompDestroyCPU(c);
    return 0;
}
