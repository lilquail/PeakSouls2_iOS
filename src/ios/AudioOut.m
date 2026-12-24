#import "AudioOut.h"
#import "Platform.h"
#include <stddef.h>

#ifdef PS_AOT
#include "audio_mixer.h"
#include "Prologue.h"

#if !__has_include(<AudioToolbox/AudioToolbox.h>)
typedef struct {
    double   mSampleRate;
    uint32_t mFormatID;
    uint32_t mFormatFlags;
    uint32_t mBytesPerPacket;
    uint32_t mFramesPerPacket;
    uint32_t mBytesPerFrame;
    uint32_t mChannelsPerFrame;
    uint32_t mBitsPerChannel;
    uint32_t mReserved;
} AudioStreamBasicDescription;

typedef struct AudioQueueBuffer {
    const uint32_t mAudioDataBytesCapacity;
    void          *const mAudioData;
    uint32_t       mAudioDataByteSize;
    void          *mUserData;
    const uint32_t mPacketDescriptionCapacity;
    void          *const mPacketDescriptions;
    uint32_t       mPacketDescriptionCount;
} AudioQueueBuffer;

typedef struct OpaqueAudioQueue *AudioQueueRef;
typedef AudioQueueBuffer *AudioQueueBufferRef;
typedef void (*AudioQueueOutputCallback)(void *inUserData, AudioQueueRef inAQ, AudioQueueBufferRef inBuffer);

extern int32_t AudioQueueNewOutput(const AudioStreamBasicDescription *inFormat,
                                   AudioQueueOutputCallback inCallbackProc,
                                   void *inUserData,
                                   void *inCallbackRunLoop,
                                   void *inCallbackRunLoopMode,
                                   uint32_t inFlags,
                                   AudioQueueRef *outAQ);
extern int32_t AudioQueueAllocateBuffer(AudioQueueRef inAQ, uint32_t inBufferByteSize,
                                        AudioQueueBufferRef *outBuffer);
extern int32_t AudioQueueEnqueueBuffer(AudioQueueRef inAQ, AudioQueueBufferRef inBuffer,
                                       uint32_t inNumPacketDescs, const void *inPacketDescs);
extern int32_t AudioQueueStart(AudioQueueRef inAQ, const void *inStartTime);
extern int32_t AudioQueuePause(AudioQueueRef inAQ);
extern int32_t AudioQueueStop(AudioQueueRef inAQ, uint8_t inImmediate);
extern int32_t AudioQueueDispose(AudioQueueRef inAQ, uint8_t inImmediate);

extern NSString *const AVAudioSessionCategoryPlayback;
@interface AVAudioSession : NSObject
+ (instancetype)sharedInstance;
- (BOOL)setCategory:(NSString *)category error:(id *)outError;
- (BOOL)setActive:(BOOL)active error:(id *)outError;
@end
#else
#import <AudioToolbox/AudioToolbox.h>
#import <AVFAudio/AVFAudio.h>
#endif

_Static_assert(sizeof(AudioStreamBasicDescription) == 40, "Unexpected ASBD size");
_Static_assert(__builtin_offsetof(AudioQueueBuffer, mAudioData) == 8, "Unexpected mAudioData offset");
_Static_assert(__builtin_offsetof(AudioQueueBuffer, mAudioDataByteSize) == 16, "Unexpected mAudioDataByteSize offset");

enum {
    PS_AQ_BUFFERS = 3,
    PS_AQ_FRAMES  = 1024,
    PS_AQ_BYTES   = PS_AQ_FRAMES * 2 * 4, // stereo float32
};

static AudioQueueRef g_aq = NULL;
static AudioQueueBufferRef g_aq_bufs[PS_AQ_BUFFERS];
static int g_aq_running = 0;

static void ps_aq_callback(void *user, AudioQueueRef aq, AudioQueueBufferRef buf) {
    (void)user;
    if (!buf || !buf->mAudioData) return;
    ps_audio_mix((float *)buf->mAudioData, PS_AQ_FRAMES);
    PSMovieMix((float *)buf->mAudioData, PS_AQ_FRAMES);
    buf->mAudioDataByteSize = PS_AQ_BYTES;
    if (__atomic_load_n(&g_aq_running, __ATOMIC_ACQUIRE)) {
        AudioQueueEnqueueBuffer(aq, buf, 0, NULL);
    }
}

static void ps_audio_activate_session(void) {
    @autoreleasepool {
        AVAudioSession *session = [AVAudioSession sharedInstance];
        if (!session) return;
        id err = nil;
        [session setCategory:AVAudioSessionCategoryPlayback error:&err];
        [session setActive:1 error:&err];
    }
}

void PSAudioOutStart(void) {
    if (g_aq) {
        PSAudioOutSetPaused(0);
        return;
    }
    ps_audio_init();
    ps_audio_set_realtime(1);
    ps_audio_set_output_paused(0);
    ps_audio_activate_session();

    AudioStreamBasicDescription fmt = {
        .mSampleRate = 48000.0,
        .mFormatID = 0x6c70636du, // 'lpcm'
        .mFormatFlags = 0x09u,    // kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked
        .mBytesPerPacket = 8,
        .mFramesPerPacket = 1,
        .mBytesPerFrame = 8,
        .mChannelsPerFrame = 2,
        .mBitsPerChannel = 32,
        .mReserved = 0,
    };

    AudioQueueRef aq = NULL;
    if (AudioQueueNewOutput(&fmt, ps_aq_callback, NULL, NULL, NULL, 0, &aq) != 0 || !aq) {
        return;
    }

    __atomic_store_n(&g_aq_running, 1, __ATOMIC_RELEASE);
    int allocated = 0;
    for (int i = 0; i < PS_AQ_BUFFERS; ++i) {
        g_aq_bufs[i] = NULL;
        if (AudioQueueAllocateBuffer(aq, PS_AQ_BYTES, &g_aq_bufs[i]) == 0 && g_aq_bufs[i]) {
            __builtin_memset(g_aq_bufs[i]->mAudioData, 0, PS_AQ_BYTES);
            g_aq_bufs[i]->mAudioDataByteSize = PS_AQ_BYTES;
            AudioQueueEnqueueBuffer(aq, g_aq_bufs[i], 0, NULL);
            ++allocated;
        }
    }
    if (!allocated || AudioQueueStart(aq, NULL) != 0) {
        __atomic_store_n(&g_aq_running, 0, __ATOMIC_RELEASE);
        AudioQueueStop(aq, 1);
        AudioQueueDispose(aq, 1);
        for (int i = 0; i < PS_AQ_BUFFERS; ++i) g_aq_bufs[i] = NULL;
        return;
    }
    g_aq = aq;
}

void PSAudioOutSetPaused(int paused) {
    PSMoviePause(paused);
    ps_audio_set_output_paused(paused);
    if (!g_aq) return;
    if (paused) {
        AudioQueuePause(g_aq);
    } else {
        ps_audio_activate_session();
        (void)AudioQueueStart(g_aq, NULL);
    }
}

void PSAudioOutStopOutputOnly(void) {
    __atomic_store_n(&g_aq_running, 0, __ATOMIC_RELEASE);
    ps_audio_set_output_paused(1);
    if (g_aq) {
        AudioQueueRef aq = g_aq;
        g_aq = NULL;
        AudioQueueStop(aq, 1);
        AudioQueueDispose(aq, 1);
        for (int i = 0; i < PS_AQ_BUFFERS; ++i) g_aq_bufs[i] = NULL;
    }
}

void PSAudioOutStop(void) {
    PSAudioOutStopOutputOnly();
    ps_audio_shutdown();
}

uint64_t PSAudioOutMixedFrames(void) {
    return ps_audio_mixed_frames();
}

uint32_t PSAudioOutActiveVoices(void) {
    return ps_audio_active_voice_count();
}
#else
void PSAudioOutStart(void) {}
void PSAudioOutSetPaused(int paused) { (void)paused; }
void PSAudioOutStop(void) {}
void PSAudioOutStopOutputOnly(void) {}
uint64_t PSAudioOutMixedFrames(void) { return 0; }
uint32_t PSAudioOutActiveVoices(void) { return 0; }
#endif
