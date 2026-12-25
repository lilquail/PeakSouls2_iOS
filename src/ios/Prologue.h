#pragma once
#include <stdint.h>

// The controller runs on the game thread. Cancel and pause can also come from UIKit.
int PSMovieStart(const char *gameDir);
int PSMovieFinished(void);
void PSMovieCancel(void);
void PSMovieClose(void);
void PSMoviePause(int paused);
void PSMovieReport(char *out, unsigned capacity);
void PSMovieMix(float *stereo, unsigned frames);
typedef int (*PSMovieUpload)(void *context, const uint8_t *planes[3], const int strides[3]);
int PSMoviePresent(PSMovieUpload upload, void *context);

// Synchronous decoder contract. Only the worker touches FFmpeg objects.
enum { PS_MOVIE_W = 1920, PS_MOVIE_H = 1080, PS_MOVIE_RATE = 48000, PS_AQ_FRAMES = 2048 };
typedef struct {
    int (*cancelled)(void);
    void (*audio)(const float *stereo, unsigned frames);
    void (*video)(const uint8_t *planes[3], const int strides[3], unsigned timeInSamples);
} PSMovieSink;
int PSMovieDecode(const char *path, const PSMovieSink *sink);
