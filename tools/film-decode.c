/* A Linux ARM64 process that demuxes and decodes MP4 in the Solin guest. */
#include "film_abi.h"

#include <arpa/inet.h>
#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/mem.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>

#define FILM_HTTP_BUFFER (32 * 1024)
#define FILM_RESAMPLE_BUFFER 8192
#define FILM_HOST "10.0.2.4"
#define FILM_PORT 8040
#define FILM_PATH "/film.mp4"
#define FILM_URL "http://" FILM_HOST ":8040" FILM_PATH

static const AVRational milliseconds = {1, 1000};

struct range_stream {
    int fd;
    int64_t offset, size;
};

struct decode_output {
    AVFormatContext *format;
    AVCodecContext *video, *audio;
    struct SwsContext *scale;
    SwrContext *resample;
    AVStream *video_track, *audio_track;
    int64_t origin_us, duration_ms, seek_ms, next_audio_ms;
    uint8_t pixels[FILM_MAX_WIDTH * FILM_MAX_HEIGHT * FILM_PIXEL_BYTES];
    int16_t samples[FILM_RESAMPLE_BUFFER * FILM_CHANNELS];
    bool scan;
    uint64_t video_frames, audio_frames, max_skew_ms;
    uint64_t first_video, last_video, first_audio, last_audio, peak_pages;
    uint64_t next_memory_sample;
};

static int write_all(int fd, const void *data, size_t count)
{
    const char *buffer = data;
    while (count) {
        ssize_t n = write(fd, buffer, count);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return AVERROR(n < 0 ? errno : EIO);
        buffer += n;
        count -= n;
    }
    return 0;
}

static ssize_t read_retry(int fd, void *buffer, size_t count)
{
    ssize_t n;
    do
        n = read(fd, buffer, count);
    while (n < 0 && errno == EINTR);
    return n;
}

static int read_line(int fd, char *line, size_t size)
{
    for (size_t i = 0; i + 1 < size; ++i) {
        if (read_retry(fd, line + i, 1) != 1)
            break;
        if (line[i] == '\n') {
            if (!i || line[i - 1] != '\r')
                break;
            line[i - 1] = '\0';
            return 0;
        }
    }
    return AVERROR_INVALIDDATA;
}

static int range_open(struct range_stream *range, int64_t start)
{
    if (range->fd >= 0)
        close(range->fd);
    range->fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (range->fd < 0)
        return AVERROR(errno);
    struct sockaddr_in address = {.sin_family = AF_INET, .sin_port = htons(FILM_PORT)};
    if (inet_pton(AF_INET, FILM_HOST, &address.sin_addr) != 1)
        return AVERROR(EINVAL);
    if (connect(range->fd, (struct sockaddr *)&address, sizeof(address)) < 0)
        return AVERROR(errno);
    char request[160];
    int length = snprintf(request, sizeof(request), "GET " FILM_PATH " HTTP/1.0\r\n"
                          "Host: " FILM_HOST ":8040\r\nRange: bytes=%" PRId64 "-\r\n\r\n", start);
    if (length < 0 || (size_t)length >= sizeof(request))
        return AVERROR(EINVAL);
    int result = write_all(range->fd, request, length);
    if (result < 0)
        return result;

    char line[256];
    if (read_line(range->fd, line, sizeof(line)) < 0 ||
        strcmp(line, "HTTP/1.0 206 Partial Content"))
        return AVERROR_INVALIDDATA;
    int64_t first = -1, last = -1, size = -1, body_length = -1;
    unsigned lines = 0;
    do {
        if (++lines > 16 || read_line(range->fd, line, sizeof(line)) < 0)
            return AVERROR_INVALIDDATA;
        if (!strncmp(line, "Content-Range:", 14) &&
            (first != -1 || sscanf(line, "Content-Range: bytes %" SCNd64 "-%" SCNd64 "/%" SCNd64,
                                  &first, &last, &size) != 3))
            return AVERROR_INVALIDDATA;
        if (!strncmp(line, "Content-Length:", 15) &&
            (body_length != -1 || sscanf(line, "Content-Length: %" SCNd64, &body_length) != 1))
            return AVERROR_INVALIDDATA;
    } while (line[0]);
    if (first != start || size <= first || last != size - 1 || body_length != size - first ||
        (range->size && range->size != size))
        return AVERROR_INVALIDDATA;
    range->offset = start;
    range->size = size;
    return 0;
}

static int range_read(void *opaque, uint8_t *buffer, int count)
{
    struct range_stream *range = opaque;
    int64_t remaining = range->size - range->offset;
    if (!remaining)
        return AVERROR_EOF;
    if (remaining < count)
        count = remaining;
    ssize_t n = read_retry(range->fd, buffer, count);
    if (n <= 0)
        return AVERROR(n < 0 ? errno : EIO);
    range->offset += n;
    return n;
}

static int64_t range_seek(void *opaque, int64_t offset, int whence)
{
    struct range_stream *range = opaque;
    if (whence == AVSEEK_SIZE)
        return range->size;
    if (whence != SEEK_SET || offset < 0 || offset > range->size)
        return AVERROR(EINVAL);
    if (offset == range->offset)
        return offset;
    if (offset == range->size) {
        close(range->fd);
        range->fd = -1;
        range->offset = offset;
        return offset;
    }
    int result = range_open(range, offset);
    return result < 0 ? result : offset;
}

static int open_mp4(struct decode_output *output, const char *source, struct range_stream *range,
                    AVIOContext **io)
{
    output->format = avformat_alloc_context();
    if (!output->format)
        return AVERROR(ENOMEM);
    /* Keep a corrupt interleave from growing the probe queue. */
    output->format->probesize = 256 * 1024;
    output->format->max_analyze_duration = AV_TIME_BASE;
    const AVInputFormat *mov = av_find_input_format("mov");
    if (!mov)
        return AVERROR_DEMUXER_NOT_FOUND;
    if (!strcmp(source, FILM_URL)) {
        int result = range_open(range, 0);
        if (result < 0)
            return result;
        uint8_t *buffer = av_malloc(FILM_HTTP_BUFFER);
        if (!buffer)
            return AVERROR(ENOMEM);
        *io = avio_alloc_context(buffer, FILM_HTTP_BUFFER, 0, range, range_read, NULL, range_seek);
        if (!*io) {
            av_free(buffer);
            return AVERROR(ENOMEM);
        }
        output->format->pb = *io;
        output->format->flags |= AVFMT_FLAG_CUSTOM_IO;
        return avformat_open_input(&output->format, NULL, mov, NULL);
    }
    if (source[0] != '/')
        return AVERROR(EINVAL);
    return avformat_open_input(&output->format, source, mov, NULL);
}

static int open_decoder(struct decode_output *output, enum AVMediaType type, enum AVCodecID codec_id,
                        AVStream **track, AVCodecContext **cc)
{
    const AVCodec *codec = NULL;
    int index = av_find_best_stream(output->format, type, -1, -1, &codec, 0);
    if (index < 0)
        return index;
    if (codec->id != codec_id)
        return AVERROR_INVALIDDATA;
    *track = output->format->streams[index];
    *cc = avcodec_alloc_context3(codec);
    if (!*cc)
        return AVERROR(ENOMEM);
    int result = avcodec_parameters_to_context(*cc, (*track)->codecpar);
    if (result < 0)
        return result;
    (*cc)->pkt_timebase = (*track)->time_base;
    (*cc)->thread_count = 1;
    (*cc)->max_pixels = 1920 * 1088;
    return avcodec_open2(*cc, codec, NULL);
}

static void sample_memory(struct decode_output *output, uint64_t time_ms)
{
    if (time_ms < output->next_memory_sample)
        return;
    output->next_memory_sample = time_ms + 5000;
    FILE *statm = fopen("/proc/self/statm", "r");
    if (!statm)
        return;
    uint64_t size, resident;
    if (fscanf(statm, "%" SCNu64 " %" SCNu64, &size, &resident) == 2 &&
        resident > output->peak_pages)
        output->peak_pages = resident;
    fclose(statm);
}

static void scan_record(struct decode_output *output, const struct film_record *record)
{
    if (record->type == FILM_VIDEO) {
        if (!output->video_frames)
            output->first_video = record->time_ms;
        ++output->video_frames;
        output->last_video = record->time_ms;
    } else if (record->type == FILM_AUDIO) {
        if (!output->audio_frames)
            output->first_audio = record->time_ms;
        output->audio_frames += record->frames;
        output->last_audio = record->time_ms + (record->frames * 1000u) / FILM_SAMPLE_RATE;
    }
    if (output->video_frames && output->audio_frames) {
        uint64_t video = output->last_video, audio = output->last_audio;
        uint64_t skew = video >= audio ? video - audio : audio - video;
        if (skew > output->max_skew_ms)
            output->max_skew_ms = skew;
    }
    sample_memory(output, record->time_ms);
}

static int emit(struct decode_output *output, struct film_record record, const void *payload)
{
    if (output->scan) {
        scan_record(output, &record);
        return 0;
    }
    record.magic = FILM_MAGIC;
    int result = write_all(STDOUT_FILENO, &record, sizeof(record));
    if (result < 0 || !record.bytes)
        return result;
    return write_all(STDOUT_FILENO, payload, record.bytes);
}

static int64_t frame_time(struct decode_output *output, AVStream *track, const AVFrame *frame)
{
    int64_t timestamp = frame->best_effort_timestamp;
    if (timestamp == AV_NOPTS_VALUE)
        return AV_NOPTS_VALUE;
    return av_rescale_q(av_rescale_q(timestamp, track->time_base, AV_TIME_BASE_Q) -
                        output->origin_us, AV_TIME_BASE_Q, milliseconds);
}

static int emit_video(struct decode_output *output, const AVFrame *frame)
{
    int64_t time_ms = frame_time(output, output->video_track, frame);
    if (time_ms == AV_NOPTS_VALUE || time_ms < output->seek_ms)
        return 0;
    int width = frame->width, height = frame->height;
    if (width <= 0 || height <= 0)
        return AVERROR_INVALIDDATA;
    AVRational sar = av_guess_sample_aspect_ratio(output->format, output->video_track, (AVFrame *)frame);
    if (sar.num > 0 && sar.den > 0) {
        int64_t display_width = av_rescale(width, sar.num, sar.den);
        if (display_width <= 0 || display_width > INT32_MAX)
            return AVERROR_INVALIDDATA;
        width = display_width;
    }
    if (width > FILM_MAX_WIDTH) {
        height = av_rescale(height, FILM_MAX_WIDTH, width);
        width = FILM_MAX_WIDTH;
    }
    if (height > FILM_MAX_HEIGHT) {
        width = av_rescale(width, FILM_MAX_HEIGHT, height);
        height = FILM_MAX_HEIGHT;
    }
    if (width <= 0 || height <= 0)
        return AVERROR_INVALIDDATA;
    output->scale = sws_getCachedContext(output->scale, frame->width, frame->height, frame->format,
                                        width, height, AV_PIX_FMT_BGRA, SWS_BILINEAR,
                                        NULL, NULL, NULL);
    if (!output->scale)
        return AVERROR(ENOMEM);
    uint8_t *planes[4] = {output->pixels};
    int strides[4] = {width * FILM_PIXEL_BYTES};
    int result = sws_scale(output->scale, (const uint8_t *const *)frame->data, frame->linesize,
                           0, frame->height, planes, strides);
    if (result != height)
        return result < 0 ? result : AVERROR_INVALIDDATA;
    return emit(output, (struct film_record){.type = FILM_VIDEO, .width = width, .height = height,
                .time_ms = time_ms, .bytes = width * height * FILM_PIXEL_BYTES}, output->pixels);
}

static int emit_samples(struct decode_output *output, int samples, int64_t start_ms)
{
    if (samples < 0)
        return samples;
    output->next_audio_ms = start_ms + av_rescale(samples, 1000, FILM_SAMPLE_RATE);
    if (output->next_audio_ms <= output->seek_ms)
        return 0;
    int consumed = 0;
    if (start_ms < output->seek_ms)
        consumed = av_rescale_rnd(output->seek_ms - start_ms, FILM_SAMPLE_RATE, 1000, AV_ROUND_UP);
    while (consumed < samples) {
        int frames = samples - consumed;
        if (frames > FILM_AUDIO_FRAMES)
            frames = FILM_AUDIO_FRAMES;
        int64_t time_ms = start_ms + av_rescale(consumed, 1000, FILM_SAMPLE_RATE);
        int result = emit(output, (struct film_record){.type = FILM_AUDIO, .frames = frames,
                          .time_ms = time_ms, .bytes = frames * FILM_CHANNELS * FILM_SAMPLE_BYTES},
                          output->samples + consumed * FILM_CHANNELS);
        if (result < 0)
            return result;
        consumed += frames;
    }
    return 0;
}

static int emit_audio(struct decode_output *output, const AVFrame *frame)
{
    if (!output->resample) {
        AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
        AVChannelLayout input = {0};
        int result = av_channel_layout_copy(&input, &frame->ch_layout);
        if (result < 0)
            return result;
        result = swr_alloc_set_opts2(&output->resample, &stereo, AV_SAMPLE_FMT_S16, FILM_SAMPLE_RATE,
                                     &input, frame->format, frame->sample_rate, 0, NULL);
        av_channel_layout_uninit(&input);
        if (result >= 0)
            result = swr_init(output->resample);
        if (result < 0)
            return result;
    }
    if (frame->sample_rate <= 0)
        return AVERROR_INVALIDDATA;
    int64_t time_ms = frame_time(output, output->audio_track, frame);
    if (time_ms == AV_NOPTS_VALUE)
        time_ms = output->next_audio_ms;
    else
        time_ms -= av_rescale(swr_get_delay(output->resample, frame->sample_rate), 1000, frame->sample_rate);
    if (swr_get_out_samples(output->resample, frame->nb_samples) > FILM_RESAMPLE_BUFFER)
        return AVERROR_INVALIDDATA;
    uint8_t *planes[] = {(uint8_t *)output->samples};
    int count = swr_convert(output->resample, planes, FILM_RESAMPLE_BUFFER,
                            (const uint8_t **)frame->extended_data, frame->nb_samples);
    return emit_samples(output, count, time_ms);
}

static int drain(struct decode_output *output, AVCodecContext *cc, AVFrame *frame, const AVPacket *packet)
{
    int result = avcodec_send_packet(cc, packet);
    if (result < 0)
        return result;
    while ((result = avcodec_receive_frame(cc, frame)) >= 0) {
        result = cc == output->video ? emit_video(output, frame) : emit_audio(output, frame);
        av_frame_unref(frame);
        if (result < 0)
            return result;
    }
    return result == AVERROR(EAGAIN) || result == AVERROR_EOF ? 0 : result;
}

static int decode(struct decode_output *output)
{
    AVPacket *packet = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    int result = AVERROR(ENOMEM);
    if (!packet || !frame)
        goto done;
    result = emit(output, (struct film_record){.type = FILM_INFO, .time_ms = output->duration_ms}, NULL);
    if (result < 0)
        goto done;
    while ((result = av_read_frame(output->format, packet)) >= 0) {
        if (packet->stream_index == output->video_track->index)
            result = drain(output, output->video, frame, packet);
        else if (packet->stream_index == output->audio_track->index)
            result = drain(output, output->audio, frame, packet);
        av_packet_unref(packet);
        if (result < 0)
            goto done;
    }
    if (result != AVERROR_EOF)
        goto done;
    if (output->format->pb && output->format->pb->error < 0) {
        result = output->format->pb->error;
        goto done;
    }
    result = drain(output, output->video, frame, NULL);
    if (result >= 0)
        result = drain(output, output->audio, frame, NULL);
    while (result >= 0 && output->resample) {
        uint8_t *planes[] = {(uint8_t *)output->samples};
        int count = swr_convert(output->resample, planes, FILM_RESAMPLE_BUFFER, NULL, 0);
        if (count < 0)
            result = count;
        if (count <= 0)
            break;
        result = emit_samples(output, count, output->next_audio_ms);
    }
    if (result >= 0)
        result = emit(output, (struct film_record){.type = FILM_END}, NULL);
done:
    av_frame_free(&frame);
    av_packet_free(&packet);
    return result;
}

static int play(struct decode_output *output, const char *source, struct range_stream *range, AVIOContext **io)
{
    int result = open_mp4(output, source, range, io);
    if (result < 0)
        return result;
    result = avformat_find_stream_info(output->format, NULL);
    if (result < 0)
        return result;
    result = open_decoder(output, AVMEDIA_TYPE_VIDEO, AV_CODEC_ID_H264,
                          &output->video_track, &output->video);
    if (result < 0)
        return result;
    result = open_decoder(output, AVMEDIA_TYPE_AUDIO, AV_CODEC_ID_AAC,
                          &output->audio_track, &output->audio);
    if (result < 0)
        return result;
    int64_t duration = output->format->duration;
    if (duration <= 0)
        return AVERROR_INVALIDDATA;
    output->duration_ms = av_rescale_q(duration, AV_TIME_BASE_Q, milliseconds);
    output->origin_us = output->format->start_time == AV_NOPTS_VALUE ? 0 : output->format->start_time;
    if (output->seek_ms >= output->duration_ms)
        return AVERROR(EINVAL);
    if (output->seek_ms) {
        int64_t target = av_rescale_q(output->seek_ms, milliseconds, AV_TIME_BASE_Q) + output->origin_us;
        result = avformat_seek_file(output->format, -1, INT64_MIN, target, target, 0);
        if (result < 0)
            return result;
    }
    return decode(output);
}

int main(int argc, char **argv)
{
    static struct decode_output output;
    av_log_set_level(AV_LOG_ERROR);
    if (argc > 1 && !strcmp(argv[1], "--scan")) {
        output.scan = true;
        --argc;
        ++argv;
    }
    if (argc < 2 || argc > 3) {
        fputs("Usage: film-decode [--scan] SOURCE [SEEK_MS]\n", stderr);
        return 2;
    }
    if (argc == 3) {
        char *end;
        errno = 0;
        output.seek_ms = strtoll(argv[2], &end, 10);
        if (errno || end == argv[2] || *end || output.seek_ms < 0 || output.seek_ms > INT64_MAX / 1000)
            return 2;
    }
    struct range_stream range = {.fd = -1};
    AVIOContext *io = NULL;
    int result = play(&output, argv[1], &range, &io);
    if (result >= 0 && output.scan) {
        printf("duration_ms=%" PRId64 " video_frames=%" PRIu64 " audio_frames=%" PRIu64
               " first_video_ms=%" PRIu64 " last_video_ms=%" PRIu64
               " first_audio_ms=%" PRIu64 " last_audio_ms=%" PRIu64
               " max_interleave_ms=%" PRIu64 " peak_rss_pages=%" PRIu64 "\n",
               output.duration_ms, output.video_frames, output.audio_frames, output.first_video,
               output.last_video, output.first_audio, output.last_audio, output.max_skew_ms,
               output.peak_pages);
    } else if (result < 0 && result != AVERROR(EPIPE)) {
        char message[AV_ERROR_MAX_STRING_SIZE];
        av_strerror(result, message, sizeof(message));
        fprintf(stderr, "film-decode: %s\n", message);
    }
    avcodec_free_context(&output.video);
    avcodec_free_context(&output.audio);
    sws_freeContext(output.scale);
    swr_free(&output.resample);
    avformat_close_input(&output.format);
    if (io) {
        av_freep(&io->buffer);
        avio_context_free(&io);
    }
    if (range.fd >= 0)
        close(range.fd);
    return result < 0;
}
