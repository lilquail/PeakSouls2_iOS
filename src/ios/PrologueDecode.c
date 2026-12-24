// Read the original local ASF file. No FFmpeg protocols, URLs or temp files.
#include "Prologue.h"
#include <stdio.h>
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswresample/swresample.h>

enum { QUEUE = 256, IO_BYTES = 65536, AUDIO_BLOCK = 8192 };
typedef struct {
    const PSMovieSink *sink;
    FILE *file;
    AVFormatContext *fmt;
    AVCodecContext *video, *audio;
    AVPacket *packet, *queue[QUEUE];
    AVFrame *frame;
    SwrContext *swr;
    int vi, ai;
    unsigned first, next, queuedBytes, samples, frames;
    float stereo[AUDIO_BLOCK * 2];
} Decoder;

static int readBytes(void *ctx, uint8_t *buffer, int count) {
    Decoder *d = ctx;
    if (d->sink->cancelled()) return AVERROR_EXIT;
    size_t n = fread(buffer, 1, count, d->file);
    return n ? (int)n : ferror(d->file) ? AVERROR(EIO) : AVERROR_EOF;
}

static int64_t seekBytes(void *ctx, int64_t offset, int mode) {
    FILE *f = ((Decoder *)ctx)->file;
    mode &= ~AVSEEK_FORCE;
    if (mode == AVSEEK_SIZE) {
        long pos = ftell(f);
        if (pos < 0 || fseek(f, 0, SEEK_END)) return AVERROR(EIO);
        long end = ftell(f);
        return fseek(f, pos, SEEK_SET) ? AVERROR(EIO) : end;
    }
    if ((long)offset != offset || fseek(f, (long)offset, mode)) return AVERROR(EIO);
    return ftell(f);
}

static int openTrack(Decoder *d, enum AVCodecID id, int *index, AVCodecContext **out) {
    const AVCodec *codec = avcodec_find_decoder(id);
    if (!codec) return AVERROR_DECODER_NOT_FOUND;
    for (unsigned i = 0; i < d->fmt->nb_streams; i++) {
        AVStream *stream = d->fmt->streams[i];
        if (stream->codecpar->codec_id != id) continue;
        *index = (int)i;
        *out = avcodec_alloc_context3(codec);
        if (!*out) return AVERROR(ENOMEM);
        int rc = avcodec_parameters_to_context(*out, stream->codecpar);
        if (rc < 0) return rc;
        (*out)->thread_count = 1;
        (*out)->max_pixels = PS_MOVIE_W * 1088;
        (*out)->pkt_timebase = stream->time_base;
        return avcodec_open2(*out, codec, NULL);
    }
    return AVERROR_STREAM_NOT_FOUND;
}

static int decodePacket(Decoder *d, AVCodecContext *codec, AVPacket *packet) {
    int rc = avcodec_send_packet(codec, packet);
    if (rc < 0) return rc;
    while (!d->sink->cancelled()) {
        AVFrame *f = d->frame;
        rc = avcodec_receive_frame(codec, f);
        if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF) return 0;
        if (rc < 0) return rc;
        if (codec == d->video) {
            if (f->format != AV_PIX_FMT_YUV420P || f->width != PS_MOVIE_W ||
                f->height != PS_MOVIE_H) return AVERROR_INVALIDDATA;
            const uint8_t *planes[] = { f->data[0], f->data[1], f->data[2] };
            // The original is constant 24 fps. ASF timestamps have only ms precision.
            d->sink->video(planes, f->linesize, d->frames++ * (PS_MOVIE_RATE / 24));
        } else {
            if (f->sample_rate != PS_MOVIE_RATE || f->nb_samples > AUDIO_BLOCK)
                return AVERROR_INVALIDDATA;
            if (!d->swr) {
                AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
                rc = swr_alloc_set_opts2(&d->swr, &stereo, AV_SAMPLE_FMT_FLT, PS_MOVIE_RATE,
                                         &f->ch_layout, f->format, f->sample_rate, 0, NULL);
                if (rc < 0 || (rc = swr_init(d->swr)) < 0) return rc;
            }
            uint8_t *out = (uint8_t *)d->stereo;
            rc = swr_convert(d->swr, &out, AUDIO_BLOCK, (const uint8_t **)f->extended_data, f->nb_samples);
            if (rc < 0) return rc;
            d->sink->audio(d->stereo, (unsigned)rc);
            d->samples += (unsigned)rc;
        }
        av_frame_unref(f);
    }
    return AVERROR_EXIT;
}

static int play(Decoder *d) {
    int rc = openTrack(d, AV_CODEC_ID_WMV3, &d->vi, &d->video);
    if (rc < 0) return rc;
    rc = openTrack(d, AV_CODEC_ID_WMAPRO, &d->ai, &d->audio);
    if (rc < 0) return rc;
    // In prologue.wmv video packets can precede their audio by 4.36 s.
    // Buffer compressed packets and maintain half a second of decoded audio.
    int eof = 0;
    while (!d->sink->cancelled()) {
        if (!eof && (d->first == d->next || d->samples < d->frames * (PS_MOVIE_RATE / 24) + PS_MOVIE_RATE / 2)
            && d->next - d->first < QUEUE && d->queuedBytes < (32u << 20)) {
            AVPacket *p = d->packet;
            rc = av_read_frame(d->fmt, p);
            if (rc == AVERROR_EOF) {
                eof = 1;
                rc = decodePacket(d, d->audio, NULL);
            } else if (rc >= 0 && p->stream_index == d->ai) {
                rc = decodePacket(d, d->audio, p);
            } else if (rc >= 0 && p->stream_index == d->vi) {
                AVPacket **slot = &d->queue[d->next++ % QUEUE];
                if (!*slot && !(*slot = av_packet_alloc())) return AVERROR(ENOMEM);
                d->queuedBytes += (unsigned)p->size;
                av_packet_move_ref(*slot, p);
            }
            av_packet_unref(p);
        } else if (d->first < d->next) {
            AVPacket *p = d->queue[d->first++ % QUEUE];
            d->queuedBytes -= (unsigned)p->size;
            rc = decodePacket(d, d->video, p);
            av_packet_unref(p);
        } else {
            rc = decodePacket(d, d->video, NULL);
            return rc < 0 || d->frames ? rc : AVERROR_INVALIDDATA;
        }
        if (rc < 0) return rc;
    }
    return AVERROR_EXIT;
}

int PSMovieDecode(const char *path, const PSMovieSink *sink) {
    Decoder *d = av_mallocz(sizeof *d);
    if (!d) return AVERROR(ENOMEM);
    d->sink = sink;
    d->file = fopen(path, "rb");
    int rc = d->file ? AVERROR(ENOMEM) : AVERROR(errno);
    AVIOContext *io = NULL;
    if (d->file && (d->fmt = avformat_alloc_context()) && (d->packet = av_packet_alloc())
        && (d->frame = av_frame_alloc())) {
        uint8_t *buf = av_malloc(IO_BYTES);
        if (buf) io = avio_alloc_context(buf, IO_BYTES, 0, d, readBytes, NULL, seekBytes);
        if (!io) av_free(buf);
        else {
            d->fmt->pb = io;
            d->fmt->flags |= AVFMT_FLAG_CUSTOM_IO;
            const AVInputFormat *asf = av_find_input_format("asf");
            rc = asf ? avformat_open_input(&d->fmt, NULL, asf, NULL) : AVERROR_DEMUXER_NOT_FOUND;
            if (rc >= 0) rc = play(d);
        }
    }
    av_frame_free(&d->frame);
    av_packet_free(&d->packet);
    for (unsigned i = 0; i < QUEUE; ++i) av_packet_free(&d->queue[i]);
    swr_free(&d->swr);
    avcodec_free_context(&d->video);
    avcodec_free_context(&d->audio);
    avformat_close_input(&d->fmt);
    if (io) av_freep(&io->buffer);
    avio_context_free(&io);
    if (d->file) fclose(d->file);
    av_free(d);
    return rc;
}
