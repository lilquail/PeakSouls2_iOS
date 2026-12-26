// Thread entry for the compiled game. The UI owns both the renderer and cancel flag.
#include "recomp_ios.h"
#include "scholar_input.h"
#include "recomp_rt.h"
#include "../audio/audio_mixer.h"
#include "../graphics/ps_lock.h"
#include "../ios/Prologue.h"
#include <fcntl.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/ucontext.h>
#include <time.h>
#include <unistd.h>

static atomic_flag launched=ATOMIC_FLAG_INIT;
static const unsigned *cancelFlag;
static _Atomic unsigned exiting, status, reusable;
static _Atomic uint64_t g_kuser_traps;

// ---------------- Crash-proof persistent session log ----------------

enum { PS_LOG_RING_SIZE = 16384 };
static _Atomic int g_log_fd = -1;
static PSFastLock g_log_lock = PS_FAST_LOCK_INIT;
static char g_log_ring[PS_LOG_RING_SIZE];
static unsigned g_log_pos, g_log_len;
static uint64_t g_log_t0_ns;
static uint64_t g_process_start;
static PSGuestCPUTotals g_guest_cpu;
static char g_last_crash[512];
static _Atomic unsigned g_fault_count;
static _Atomic unsigned g_fault_ready;

static void log_ring_append_locked(const char *buf, unsigned len) {
    for (unsigned i = 0; i < len; ++i) {
        g_log_ring[g_log_pos] = buf[i];
        g_log_pos = (g_log_pos + 1u) % PS_LOG_RING_SIZE;
        if (g_log_len < PS_LOG_RING_SIZE) g_log_len++;
    }
}

static void raw_write_all(int fd, const char *buf, unsigned len) {
    unsigned off = 0;
    while (off < len) {
        ssize_t n = write(fd, buf + off, len - off);
        if (n <= 0) break;
        off += (unsigned)n;
    }
}

void PSAOTLogBegin(const char *path) {
    PSAOTInstallFaultHandler();
    int old_fd = atomic_exchange_explicit(&g_log_fd, -1, memory_order_acq_rel);
    if (old_fd >= 0) close(old_fd);

    ps_fast_lock(&g_log_lock);
    g_log_pos = 0;
    g_log_len = 0;
    g_log_t0_ns = PSRecompMonotonicNs();
    g_process_start = PSCPUTimeNS(CLOCK_PROCESS_CPUTIME_ID);
    g_guest_cpu = (PSGuestCPUTotals){0};
    g_last_crash[0] = '\0';
    atomic_store_explicit(&g_fault_ready, 0u, memory_order_relaxed);
    atomic_store_explicit(&g_fault_count, 0u, memory_order_relaxed);
    ps_fast_unlock(&g_log_lock);

    if (path && path[0]) {
        int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) atomic_store_explicit(&g_log_fd, fd, memory_order_release);
    }
    PSAOTLogLine("log", "session begin");
}

void PSAOTLogLine(const char *tag, const char *msg) {
    if (!tag) tag = "log";
    if (!msg) msg = "";
    uint64_t now = PSRecompMonotonicNs();
    uint64_t elapsed_ms = (g_log_t0_ns && now >= g_log_t0_ns) ? ((now - g_log_t0_ns) / 1000000ULL) : 0ULL;
    char line[512];
    int n = snprintf(line, sizeof line, "[+%llu.%02llus][%s] %s\n",
                     (unsigned long long)(elapsed_ms / 1000ULL),
                     (unsigned long long)((elapsed_ms % 1000ULL) / 10ULL),
                     tag, msg);
    if (n <= 0) return;
    unsigned len = (unsigned)n < sizeof line ? (unsigned)n : (unsigned)(sizeof line - 1u);
    line[len - 1u] = '\n';

    ps_fast_lock(&g_log_lock);
    log_ring_append_locked(line, len);
    int fd = atomic_load_explicit(&g_log_fd, memory_order_acquire);
    if (fd >= 0) raw_write_all(fd, line, len);
    ps_fast_unlock(&g_log_lock);
}

void PSAOTLogFlush(void) {
    int fd = atomic_load_explicit(&g_log_fd, memory_order_acquire);
    if (fd >= 0) (void)fsync(fd);
}

unsigned PSAOTLogRead(char *out, unsigned capacity) {
    if (!out || !capacity) return 0;
    out[0] = '\0';
    ps_fast_lock(&g_log_lock);
    unsigned avail = g_log_len;
    unsigned take = avail < capacity - 1u ? avail : capacity - 1u;
    unsigned start = (g_log_pos + PS_LOG_RING_SIZE - take) % PS_LOG_RING_SIZE;
    for (unsigned i = 0; i < take; ++i) {
        out[i] = g_log_ring[(start + i) % PS_LOG_RING_SIZE];
    }
    out[take] = '\0';
    ps_fast_unlock(&g_log_lock);
    return take;
}

unsigned PSAOTLastCrash(char *out, unsigned capacity) {
    if (!out || !capacity) return 0;
    out[0] = '\0';
    if (!atomic_load_explicit(&g_fault_ready, memory_order_acquire)) return 0;
    unsigned i = 0;
    while (i + 1u < capacity && g_last_crash[i]) {
        out[i] = g_last_crash[i];
        ++i;
    }
    out[i] = '\0';
    return i;
}

uint64_t PSAOTKuserTraps(void) {
    return atomic_load_explicit(&g_kuser_traps, memory_order_relaxed);
}

// The translated call pushes one guest return address. The game owns skip
// input, phase transitions and the decision to play the prologue at all.
void movie_start(CPU *c) { c->rax = !PSAOTCancelled() && PSMovieStart(PSRecompGameDir()); c->rsp += 8; }
void movie_finished(CPU *c) { c->rax = PSMovieFinished(); c->rsp += 8; }
void movie_skip(CPU *c) { PSMovieCancel(); c->rsp += 8; }
void movie_abort(CPU *c) { PSMovieCancel(); c->rsp += 8; }
void movie_release(CPU *c) { PSMovieClose(); c->rsp += 8; }

void PSAOTFinishThread(PSRecompThreadState *ts, uint64_t startCPU) {
    ts->cpu_usage.tid = ts->tid;
    ts->cpu_usage.ns = PSCPUDelta(startCPU, PSCPUTimeNS(CLOCK_THREAD_CPUTIME_ID));
    ps_fast_lock(&g_log_lock);
    PSAccumulateGuestCPU(&g_guest_cpu, ts->cpu_usage);
    ps_fast_unlock(&g_log_lock);
}

static void report_session_cpu(char *out, unsigned capacity, unsigned presenter) {
    ps_fast_lock(&g_log_lock);
    PSGuestCPUTotals total = g_guest_cpu;
    uint64_t start = g_process_start;
    ps_fast_unlock(&g_log_lock);
    uint64_t mix, feeder;
    ps_audio_cpu_ns(&mix, &feeder);
    uint64_t process = PSCPUDelta(start, PSCPUTimeNS(CLOCK_PROCESS_CPUTIME_ID));
    int n = snprintf(out, capacity,
        "\nSession CPU (s) - process %.2f, guest %.2f (%u finished, present tid %u), mix %.2f, feeder %.2f",
        process / 1e9, total.ns / 1e9, total.finished, presenter, mix / 1e9, feeder / 1e9);
    for (unsigned i = 0; i < PS_CPU_TOP && total.top[i].ns && n > 0 && (unsigned)n < capacity; ++i) {
        const PSGuestCPU *w = &total.top[i];
        out += n;
        capacity -= (unsigned)n;
        n = snprintf(out, capacity,
            "\nGuest tid %u%s%s - %.2f CPU s, yields %llu, polls %llu, waits %llu (imm %llu fn 0x%llx ret 0x%llx h 0x%x kind %u), sleeps %llu, start 0x%llx",
            w->tid, w->name[0] ? " " : "", w->name,
            w->ns / 1e9, (unsigned long long)w->yields, (unsigned long long)w->polls,
            (unsigned long long)w->waits, (unsigned long long)w->imm_waits,
            (unsigned long long)w->wait_fn, (unsigned long long)w->wait_ret, w->wait_h, w->wait_kind,
            (unsigned long long)w->sleeps, (unsigned long long)w->start_fn);
    }
}

unsigned PSAOTPerfReport(char *out, unsigned capacity) {
    if (!out || !capacity) return 0;
    PSRecompPerfStats p;
    PSRecompGetPerfStats(&p);
    int n = snprintf(out, capacity,
        "CPU profile - main wait %.1f ms (%llu), cs %.1f ms (%llu), io %.1f ms (%llu r/%llu w), fmod %.1f ms (%llu), vm %.1f ms (%llu), kuser %llu, BDT %.1f MiB/%.1f ms, hints %llu, workers %d",
        (double)p.main_wait_ns / 1e6, (unsigned long long)p.main_wait_calls,
        (double)p.main_cs_ns / 1e6, (unsigned long long)p.main_cs_contended,
        (double)p.io_ns / 1e6, (unsigned long long)p.io_reads, (unsigned long long)p.io_writes,
        (double)p.fmod_ns / 1e6, (unsigned long long)p.fmod_calls,
        (double)p.vm_ns / 1e6, (unsigned long long)p.vm_calls,
        (unsigned long long)PSAOTKuserTraps(), p.archive_bytes/1048576.0,
        p.archive_ns/1e6, (unsigned long long)p.archive_hints, PSRecompActiveWorkers());
    if (n < 0) { out[0] = 0; return 0; }
    if ((unsigned)n+2 < capacity) {
        out[n++] = '\n';
        PSRecompFmodReport(out+n,capacity-(unsigned)n);
        n = (int)strlen(out);
        PSMovieReport(out+n,capacity-(unsigned)n);
        n = (int)strlen(out);
        PSRecompWaitReport(out+n,capacity-(unsigned)n);
        n = (int)strlen(out);
        report_session_cpu(out+n, capacity-(unsigned)n, p.focus_tid);
        return (unsigned)strlen(out);
    }
    return (unsigned)n < capacity ? (unsigned)n : capacity - 1u;
}

uint64_t PSAOTSamplePerf(PSRecompPerfStats *out) {
    PSRecompGetPerfStats(out);
    return PSCPUTimeNS(CLOCK_THREAD_CPUTIME_ID);
}

void PSAOTSetKeyboardHandler(PSAOTKeyboardFn fn) {
    PSRecompSetKeyboardHandler((PSRecompKeyboardFn)fn);
}

void PSAOTSubmitKeyboard(int submitted, const char *utf8_text) {
    PSRecompSubmitKeyboard(submitted, utf8_text);
}

#if defined(__APPLE__) && defined(__aarch64__)
// Emulate Windows KUSER_SHARED_DATA (0x7FFE0000..0x7FFE1000) reads on iOS ARM64.
// iOS permanently reserves 0..4 GiB as __PAGEZERO, so Arxan's direct reads of
// KUSER_SHARED_DATA (e.g. InterruptTime at 0x7FFE0008) fault with SIGSEGV/SIGBUS.
static uint64_t kuser_read(uint32_t off, unsigned bytes) {
    // 100 ns tick units from shared 64-bit monotonic timer (async-signal-safe, zero __udivti3).
    uint64_t t100ns = PSRecompMonotonicNs() / 100ULL;
    uint64_t ms = t100ns / 10000ULL;
    uint64_t sys100ns = 134116992000000000ULL + t100ns;
    uint64_t val = 0;
    uint32_t base = off & ~7u;
    if (base == 0x000) {
        // +0x00 TickCountLowDeprecated, +0x04 TickCountMultiplier (0x0FA00000 = 15.625ms)
        val = ((uint64_t)0x0FA00000u << 32) | (uint32_t)ms;
    } else if (base == 0x008) {
        // +0x08 InterruptTime (KSYSTEM_TIME: LowPart, High1Time, High2Time at +0x10)
        val = t100ns;
    } else if (base == 0x010) {
        // +0x10 InterruptTime.High2Time, +0x14 SystemTime.LowPart
        val = ((uint64_t)(uint32_t)sys100ns << 32) | (uint32_t)(t100ns >> 32);
    } else if (base == 0x018) {
        // +0x18 SystemTime.High1Time, +0x1C SystemTime.High2Time
        uint32_t hi = (uint32_t)(sys100ns >> 32);
        val = ((uint64_t)hi << 32) | hi;
    } else if (base == 0x268) {
        // +0x26C NtMajorVersion = 10
        val = (uint64_t)10u << 32;
    } else if (base == 0x270) {
        // +0x270 NtMinorVersion = 0, +0x274 ProcessorFeatures[0..3]
        val = 0;
    } else if (base == 0x278) {
        // ProcessorFeatures[4..11] (XMMI=6, XMMI64=10)
        val = (1ULL << 16) | (1ULL << 48);
    } else if (base == 0x280) {
        // ProcessorFeatures[12..19] (SSE3=13, COMPARE_EXCHANGE128=14)
        val = (1ULL << 8) | (1ULL << 16);
    } else if (base == 0x320) {
        // +0x320 TickCountQuad (KSYSTEM_TIME)
        val = ms;
    }
    unsigned shift = (off & 7u) * 8u;
    uint64_t out = val >> shift;
    if (bytes < 8) out &= (1ULL << (bytes * 8u)) - 1ULL;
    return out;
}

// Strictly async-signal-safe string formatting helpers (no malloc, no stdio, no locks).
typedef struct {
    char *buf;
    unsigned cap;
    unsigned len;
} SigBuf;

static void sb_str(SigBuf *sb, const char *s) {
    while (s && *s && sb->len + 1u < sb->cap) sb->buf[sb->len++] = *s++;
}
static void sb_hex(SigBuf *sb, uint64_t v) {
    static const char hex[] = "0123456789abcdef";
    sb_str(sb, "0x");
    char tmp[16];
    int n = 0;
    do { tmp[n++] = hex[v & 0xfu]; v >>= 4; } while (v && n < 16);
    while (n > 0 && sb->len + 1u < sb->cap) sb->buf[sb->len++] = tmp[--n];
}
static void sb_u64(SigBuf *sb, uint64_t v) {
    char tmp[24];
    int n = 0;
    do { tmp[n++] = (char)('0' + (v % 10u)); v /= 10u; } while (v && n < 24);
    while (n > 0 && sb->len + 1u < sb->cap) sb->buf[sb->len++] = tmp[--n];
}
static const char *sig_name(int sig) {
    switch (sig) {
        case SIGSEGV: return "SIGSEGV";
        case SIGBUS:  return "SIGBUS";
        case SIGILL:  return "SIGILL";
        case SIGFPE:  return "SIGFPE";
        default:      return "SIG";
    }
}

static void kuser_fault_handler(int sig, siginfo_t *info, void *uctx) {
    uintptr_t addr = info ? (uintptr_t)info->si_addr : 0;
    if ((sig == SIGSEGV || sig == SIGBUS) && addr >= 0x7FFE0000ULL && addr < 0x7FFE1000ULL && uctx) {
        ucontext_t *uc = (ucontext_t *)uctx;
        if (uc->uc_mcontext) {
            uint64_t pc = uc->uc_mcontext->__ss.__pc;
            uint32_t insn = *(const uint32_t *)(uintptr_t)pc;
            unsigned size = (insn >> 30) & 3u;
            unsigned rt = insn & 31u;
            int is_load = 0, is_signed = 0, sign64 = 0;
            if ((insn & 0x3ffffc00u) == 0x08dffc00u ||
                (insn & 0x3ffffc00u) == 0x38bfc000u ||
                (insn & 0x3fe00c00u) == 0x19400000u) {
                // LDARB/LDARH/LDAR, LDAPRB/LDAPRH/LDAPR, LDAPURB/LDAPURH/LDAPUR
                is_load = 1;
            } else if ((insn & 0x3fc00000u) == 0x39400000u ||
                       (insn & 0x3fe00c00u) == 0x38400000u ||
                       (insn & 0x3fe00c00u) == 0x38600800u) {
                // LDR / LDUR / LDR (reg) unsigned
                is_load = 1;
            } else if ((insn & 0x3f800000u) == 0x39800000u ||
                       (insn & 0x3fa00c00u) == 0x38800000u ||
                       (insn & 0x3fa00c00u) == 0x38a00800u) {
                // LDRSB / LDRSH / LDRSW signed
                is_load = 1;
                is_signed = 1;
                sign64 = ((insn >> 22) & 1u) == 0;
            }
            if (is_load) {
                atomic_fetch_add_explicit(&g_kuser_traps, 1u, memory_order_relaxed);
                unsigned bytes = 1u << size;
                uint64_t v = kuser_read((uint32_t)(addr - 0x7FFE0000ULL), bytes);
                if (is_signed && bytes < 8) {
                    unsigned bits = bytes * 8u;
                    if (v & (1ULL << (bits - 1u))) {
                        v |= ~((1ULL << bits) - 1ULL);
                        if (!sign64) v = (uint32_t)v;
                    }
                }
                if (rt < 29u) uc->uc_mcontext->__ss.__x[rt] = v;
                else if (rt == 29u) uc->uc_mcontext->__ss.__fp = v;
                else if (rt == 30u) uc->uc_mcontext->__ss.__lr = v;
                uc->uc_mcontext->__ss.__pc = pc + 4u;
                return;
            }
        }
    }

    uint64_t pc = 0, lr = 0, sp = 0;
    if (uctx) {
        ucontext_t *uc = (ucontext_t *)uctx;
        if (uc->uc_mcontext) {
            pc = uc->uc_mcontext->__ss.__pc;
            lr = uc->uc_mcontext->__ss.__lr;
            sp = uc->uc_mcontext->__ss.__sp;
        }
    }
    CPU *cpu = PSRecompCurrentCPU();
    PSRecompThreadState *ts = cpu ? PSRecompThread(cpu) : NULL;
    int can_unwind = (ts && ts->has_exit_jb);
    int during_stop = PSAOTCancelled();

    char msg[512];
    SigBuf sb = { msg, sizeof msg, 0 };
    sb_str(&sb, "[fault] sig=");
    sb_str(&sb, sig_name(sig));
    sb_str(&sb, "(");
    sb_u64(&sb, (uint64_t)(unsigned)sig);
    sb_str(&sb, ") addr=");
    sb_hex(&sb, (uint64_t)addr);
    sb_str(&sb, " pc=");
    sb_hex(&sb, pc);
    sb_str(&sb, " lr=");
    sb_hex(&sb, lr);
    sb_str(&sb, " sp=");
    sb_hex(&sb, sp);
    sb_str(&sb, " fn=");
    sb_hex(&sb, cpu ? cpu->fn : 0ULL);
    sb_str(&sb, " tid=");
    sb_u64(&sb, ts ? (uint64_t)ts->tid : 0ULL);
    sb_str(&sb, " guest=");
    sb_u64(&sb, cpu ? 1ULL : 0ULL);
    sb_str(&sb, " unwind=");
    sb_u64(&sb, can_unwind ? 1ULL : 0ULL);
    sb_str(&sb, " stop=");
    sb_u64(&sb, during_stop ? 1ULL : 0ULL);
    if (sb.len + 1u < sb.cap) sb.buf[sb.len++] = '\n';
    sb.buf[sb.len] = '\0';

    int fd = atomic_load_explicit(&g_log_fd, memory_order_acquire);
    if (fd >= 0) {
        raw_write_all(fd, msg, sb.len);
        (void)fsync(fd);
    }

    if (atomic_fetch_add_explicit(&g_fault_count, 1u, memory_order_acq_rel) == 0u) {
        unsigned copy_len = sb.len;
        if (copy_len && msg[copy_len - 1u] == '\n') copy_len--;
        if (copy_len >= sizeof g_last_crash) copy_len = sizeof g_last_crash - 1u;
        for (unsigned i = 0; i < copy_len; ++i) g_last_crash[i] = msg[i];
        g_last_crash[copy_len] = '\0';
        atomic_store_explicit(&g_fault_ready, 1u, memory_order_release);
    }

    if (can_unwind) {
        ts->has_exit_jb = 0;
        ts->exit_code = 0xFA7A0000u | ((unsigned)sig & 0xffu);
        atomic_store_explicit(&status, ts->exit_code, memory_order_relaxed);
        atomic_store_explicit(&exiting, 1u, memory_order_release);
        atomic_store_explicit(&reusable, 0u, memory_order_relaxed);
        PS_LONGJMP(ts->exit_jb, 1);
    }

    signal(sig, SIG_DFL);
}

static atomic_flag g_handler_installed = ATOMIC_FLAG_INIT;
void PSAOTInstallFaultHandler(void) {
    if (atomic_flag_test_and_set(&g_handler_installed)) return;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = kuser_fault_handler;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGILL, &sa, NULL);
    sigaction(SIGFPE, &sa, NULL);
}
#else
void PSAOTInstallFaultHandler(void) {}
#endif

unsigned PSAOTEntryOffset(void) { return (unsigned)(gentry-gimage_base); }
int PSAOTCancelled(void) {
    return atomic_load_explicit(&exiting, memory_order_relaxed) ||
           (cancelFlag && __atomic_load_n(cancelFlag, __ATOMIC_RELAXED));
}
void PSAOTExit(unsigned code) {
    atomic_store(&status,code);
    atomic_store(&exiting,1);
}
int PSAOTCanReuse(void) {
    return (int)atomic_load(&reusable);
}
extern size_t malloc_zone_pressure_relief(void *zone, size_t goal);

static void reset_session_now(void) {
    PSRecompFmodReset();
    PSRecompWin32Reset();
    PSRecompResetImage();
    malloc_zone_pressure_relief(NULL, 0);
    cancelFlag = NULL;
    atomic_store(&reusable, 0);
    atomic_store(&exiting, 0);
    atomic_store(&status, 0);
    atomic_flag_clear(&launched);
}
void PSAOTResetSession(void) {
    if (!atomic_exchange(&reusable, 0)) return;
    reset_session_now();
}
void PSAOTSetGamepad(uint8_t connected, uint16_t buttons, uint8_t lt, uint8_t rt,
                     int16_t lx, int16_t ly, int16_t rx, int16_t ry) {
    PSRecompGamepadState pad = {0};
    pad.connected = connected;
    pad.buttons = buttons;
    pad.left_trigger = lt;
    pad.right_trigger = rt;
    pad.thumb_lx = lx;
    pad.thumb_ly = ly;
    pad.thumb_rx = rx;
    pad.thumb_ry = ry;
    PSRecompSetGamepad(&pad);
}
void PSAOTSetStickDeadzone(unsigned mode) {
    PSRecompSetStickDeadzone(mode);
}

int PSAOTRun(const char *game, const char *saves, const char *work, uint64_t user, unsigned app,
             const uint8_t *ticket, unsigned length, void *graphics, const unsigned *cancel,
             unsigned *exitCode) {
    PSNativeSteamSession session={0};
    if (!user || app!=PS_SCHOLAR_APP_ID || !ticket || length<50 || length>sizeof session.ticket)
        return PS_AOT_SESSION;
    if (!PSRecompReserveImage()) return PS_AOT_ADDRESS;
    char path[1100];
    if (!game || !saves || !graphics || strlen(game)>=1024 ||
        snprintf(path,sizeof path,"%s/DarkSoulsII.exe",game)<0) return PS_AOT_PATH;
    // Detached game threads share image state. Never initialize over a previous session.
    if (atomic_flag_test_and_set(&launched)) return PS_AOT_RESTART;
    if (!PSRecompSetStorageRoots(saves,work)) {
        atomic_flag_clear(&launched);
        return PS_AOT_PATH;
    }
    PSAOTInstallFaultHandler();
    atomic_store(&exiting, 0);
    atomic_store(&status, 0);
    atomic_store(&reusable, 0);
    g_last_crash[0] = '\0';
    atomic_store(&g_fault_ready, 0u);
    atomic_store(&g_fault_count, 0u);
    cancelFlag=cancel;
    session.steamId=user;
    session.appId=app;
    session.ticketLength=length;
    memcpy(session.ticket,ticket,length);
    PSRecompSetD3D11Runtime(graphics);
    PSAOTLogLine("aot", "PSRecompInit");
    PSRecompInit(game,&session);
    PSClearPrivate(session.ticket, length);
    PSAOTLogLine("aot", "PSRecompLoadImage");
    if (!PSRecompLoadImage(path)) {
        PSAOTLogLine("aot", "PSRecompLoadImage failed");
        reset_session_now();
        return PS_AOT_IMAGE;
    }
    CPU *cpu=PSRecompCreateCPU(8u<<20);
    if (!cpu) {
        PSAOTLogLine("aot", "PSRecompCreateCPU failed");
        reset_session_now();
        return PS_AOT_STACK;
    }
    PSRecompThreadState *ts=PSRecompThread(cpu);
    ts->has_exit_jb=1;
    PSAOTLogLine("aot", "enter guest");
    uint64_t startCPU = PSCPUTimeNS(CLOCK_THREAD_CPUTIME_ID);
    if (PS_SETJMP(ts->exit_jb)==0 && !PSAOTCancelled())
        ts->exit_code=(uint32_t)PSRecompGuestCall(cpu,gentry,0,NULL);
    PSAOTFinishThread(ts, startCPU);
    ts->has_exit_jb=0;
    PSRecompClearCurrentCPU();
    PSRecompReleaseHeldCS(ts);
    *exitCode=atomic_load(&exiting) ? atomic_load(&status) : ts->exit_code;
    atomic_store(&exiting, 1);
    {
        char msg[128];
        snprintf(msg, sizeof msg, "guest returned code=0x%x workers=%d faults=%u",
                 *exitCode, PSRecompActiveWorkers(), atomic_load(&g_fault_count));
        PSAOTLogLine("aot", msg);
    }
    PSAOTLogLine("aot", "PSMovieClose");
    PSMovieClose();
    // Workers may still have parameters pointing into the main guest stack.
    // Keep that stack with the rest of the session if draining times out.
    PSAOTLogLine("aot", "PSRecompStopWorkers");
    int stopped = PSRecompStopWorkers(1500);
    if (stopped) {
        PSAOTLogLine("aot", "PSRecompDestroyCPU");
        PSRecompDestroyCPU(cpu);
    }
    int had_fault = atomic_load(&g_fault_count) != 0u;
    atomic_store(&reusable, (stopped && !had_fault) ? 1u : 0u);
    {
        char msg[128];
        snprintf(msg, sizeof msg, "stop workers=%d rem=%d reusable=%u",
                 stopped, PSRecompActiveWorkers(), atomic_load(&reusable));
        PSAOTLogLine("aot", msg);
    }
    PSAOTLogFlush();
    return PS_AOT_DONE;
}
