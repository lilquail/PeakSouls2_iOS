#pragma once
#include <stdint.h>
#include "recomp_perf.h"

enum { PS_AOT_DONE, PS_AOT_SESSION, PS_AOT_RESTART, PS_AOT_ADDRESS, PS_AOT_PATH, PS_AOT_IMAGE, PS_AOT_STACK };
unsigned PSAOTEntryOffset(void);
unsigned PSAOTMissingImports(char *out,unsigned capacity);
unsigned PSAOTLastFatal(char *out,unsigned capacity);
unsigned PSAOTLastCrash(char *out,unsigned capacity);
void PSAOTInstallFaultHandler(void);
void PSAOTLogBegin(const char *path);
void PSAOTLogLine(const char *tag, const char *msg);
void PSAOTLogFlush(void);
unsigned PSAOTLogRead(char *out, unsigned capacity);
uint64_t PSAOTKuserTraps(void);
unsigned PSAOTPerfReport(char *out, unsigned capacity);
uint64_t PSAOTSamplePerf(PSRecompPerfStats *out);
struct PSRecompThreadState;
void PSAOTFinishThread(struct PSRecompThreadState *ts, uint64_t startCPU);
typedef void (*PSAOTKeyboardFn)(const char *desc, const char *existing,
                                uint32_t max_chars, int is_password);
void PSAOTSetKeyboardHandler(PSAOTKeyboardFn fn);
void PSAOTSubmitKeyboard(int submitted, const char *utf8_text);
int PSAOTRun(const char *game, const char *saves, const char *work, uint64_t user, unsigned app,
             const uint8_t *ticket, unsigned length, void *graphics, const unsigned *cancel,
             unsigned *exitCode);
int PSAOTCancelled(void);
void PSAOTExit(unsigned code);
int PSAOTCanReuse(void);
void PSAOTResetSession(void);
void PSRecompD3DBeginWait(void);
void PSRecompD3DEndWait(void);
void PSAOTSetGamepad(uint8_t connected, uint16_t buttons, uint8_t lt, uint8_t rt,
                     int16_t lx, int16_t ly, int16_t rx, int16_t ry);
void PSAOTSetStickDeadzone(unsigned mode);
struct PSMetalTemporalState;
void PSAOTBindTemporalState(struct PSMetalTemporalState *state);
