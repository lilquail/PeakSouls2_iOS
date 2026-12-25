#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Native iOS AudioQueue + AVAudioSession output driver for PeakSouls.
void PSAudioOutStart(void);
void PSAudioOutSetPaused(int paused);
void PSAudioOutStop(void);
void PSAudioOutStopOutputOnly(void);

#ifdef __cplusplus
}
#endif
