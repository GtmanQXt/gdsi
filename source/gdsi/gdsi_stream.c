// GDSi music streaming: a long sound stays in its own NitroFS file as IMA-ADPCM. The ARM9 reads it a
// little at a time, decodes it in software and writes PCM16 into a ring buffer that one sound channel
// repeats for ever. Hardware ADPCM cannot be used for the ring: when it loops it restores the state
// saved at the loop start instead of carrying on.
//
// The ring is kept filled half a lap ahead of the counted position, so the channel may run up to half
// a lap (0.37 s at 22050 Hz) ahead of or behind the count and still play the right samples (DeSmuME's
// mixer, for one, reads sample memory more than 46 ms late).
//
// Where the channel is: ARM9 timers 2 and 3 run on the same clock as the sound hardware. A sound channel
// at freq plays one sample every T = round(16756991 / freq) ticks of BUS/2 (the timer value libnds gives
// it), so timer 2 at BUS with reload 2T overflows once a sample and timer 3, cascaded, counts samples.
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gdsi.h"

#define RING     16384                 // samples (32 KB, 0.74 s at 22050 Hz)
#define AHEAD    (RING / 2)            // samples decoded ahead of the count
#define READBUF  2048                  // bytes of ADPCM read at a time (4096 samples)

#define STREAM_TIMER 2                 // and STREAM_TIMER + 1, cascaded

typedef struct __attribute__((packed)) {
    uint32_t magic;                    // "GSST"
    uint32_t rate, samples, loopSample, loopByte;
    int16_t loopPred; uint8_t loopIdx, loop;
    int16_t startPred; uint8_t startIdx, pad;
    uint8_t reserved[4];
} GsstHeader;

_Static_assert(sizeof(GsstHeader) == 32, "stream header");

struct GdsiStream {
    FILE *f;
    int16_t *ring;
    uint8_t *buf;
    int bufLen, bufPos;
    GsstHeader h;
    int pred, idx;                     // decoder state
    uint32_t src;                      // next sample of the sound to decode
    uint32_t written, played;          // samples written to / played from the ring since the start
    uint32_t end;                      // one-shot: written count where the sound ends (0 = not yet)
    uint16_t lastCount;
    int channel;
};

static const uint16_t step_table[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88,
    97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658,
    724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660,
    4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818,
    18500, 20350, 22385, 24623, 27086, 29794, 32767};
static const int8_t index_table[8] = {-1, -1, -1, -1, 2, 4, 6, 8};

static int next_byte(GdsiStream *st)
{
    if (st->bufPos >= st->bufLen) {
        st->bufLen = fread(st->buf, 1, READBUF, st->f);
        st->bufPos = 0;
        if (st->bufLen <= 0)
            return -1;
    }
    return st->buf[st->bufPos++];
}

static void rewind_to_loop(GdsiStream *st)
{
    fseek(st->f, st->h.loopByte, SEEK_SET);
    st->bufLen = st->bufPos = 0;
    st->pred = st->h.loopPred;
    st->idx = st->h.loopIdx;
    st->src = st->h.loopSample;
}

// n samples (even) into dst; the same steps and clamping as the sound hardware
ARM_CODE ITCM_CODE static void decode(GdsiStream *st, int16_t *dst, int n)
{
    int pred = st->pred, idx = st->idx;
    for (int i = 0; i < n; i += 2) {
        if (st->src >= st->h.samples && st->h.loop) {
            st->pred = pred;
            st->idx = idx;
            rewind_to_loop(st);
            pred = st->pred;
            idx = st->idx;
        }
        int b = st->src < st->h.samples ? next_byte(st) : -1;
        if (b < 0) {                   // a one-shot is over: silence
            if (!st->end)
                st->end = st->written + i;
            dst[i] = dst[i + 1] = 0;
            continue;
        }
        for (int k = 0; k < 2; k++, b >>= 4) {
            int code = b & 15, step = step_table[idx];
            int diff = step >> 3;
            if (code & 1) diff += step >> 2;
            if (code & 2) diff += step >> 1;
            if (code & 4) diff += step;
            if (code & 8) { pred -= diff; if (pred < -0x7FFF) pred = -0x7FFF; }
            else          { pred += diff; if (pred > 0x7FFF) pred = 0x7FFF; }
            idx += index_table[code & 7];
            idx = idx < 0 ? 0 : idx > 88 ? 88 : idx;
            dst[i + k] = pred;
        }
        st->src += 2;
    }
    st->pred = pred;
    st->idx = idx;
}

// decode up to `target` samples written, wrapping round the ring
static void refill(GdsiStream *st, uint32_t target)
{
    while (st->written + 2 <= target) {
        int at = st->written % RING;
        int n = (int)(target - st->written);
        if (n > RING - at)
            n = RING - at;
        n &= ~1;
        decode(st, st->ring + at, n);
        DC_FlushRange(st->ring + at, n * 2);
        st->written += n;
    }
}

static void timers_stop(void)
{
    TIMER_CR(STREAM_TIMER) = 0;
    TIMER_CR(STREAM_TIMER + 1) = 0;
}

int gdsi_stream_start(GdsiScene *s, int node, const GscSound *snd, int volume)
{
    gdsi_stream_stop(s);
    if (!s->path)
        return -1;
    char name[256];
    snprintf(name, sizeof(name), "%s%s", s->path, (const char *)(s->blob + snd->data));
    FILE *f = fopen(name, "rb");
    if (!f)
        return -1;
    GdsiStream *st = calloc(1, sizeof(GdsiStream));
    if (st) {
        st->ring = memalign(32, RING * 2);
        st->buf = malloc(READBUF);
    }
    if (!st || !st->ring || !st->buf || fread(&st->h, sizeof(st->h), 1, f) != 1 ||
        st->h.magic != 0x54535347 || !st->h.samples) {
        if (st) {
            free(st->ring);
            free(st->buf);
        }
        free(st);
        fclose(f);
        return -1;
    }
    st->f = f;
    st->pred = st->h.startPred;
    st->idx = st->h.startIdx;
    refill(st, AHEAD);

    // soundPlaySample() returns once the ARM7 has started the channel (it waits for the channel
    // number), so the count starts from there: timer 2 overflows once a sample (2T bus ticks),
    // timer 3 counts the overflows. Starting it any earlier would put the count ahead of the channel.
    uint32_t t = (BUS_CLOCK / 2 + st->h.rate / 2) / st->h.rate;
    timers_stop();
    TIMER_DATA(STREAM_TIMER) = (uint16_t)(0x10000 - 2 * t);
    TIMER_DATA(STREAM_TIMER + 1) = 0;
    TIMER_CR(STREAM_TIMER + 1) = TIMER_ENABLE | TIMER_CASCADE;
    TIMER_CR(STREAM_TIMER) = TIMER_ENABLE | ClockDivider_1;
    st->channel = soundPlaySample(st->ring, SoundFormat_16Bit, RING * 2, st->h.rate, volume, 64, true, 0);
    s->streamStartLag = TIMER_DATA(STREAM_TIMER + 1);   // samples the call took
    TIMER_CR(STREAM_TIMER) = 0;
    TIMER_CR(STREAM_TIMER + 1) = 0;
    TIMER_DATA(STREAM_TIMER + 1) = 0;
    TIMER_CR(STREAM_TIMER + 1) = TIMER_ENABLE | TIMER_CASCADE;
    TIMER_CR(STREAM_TIMER) = TIMER_ENABLE | ClockDivider_1;
    if (st->channel < 0) {
        s->stream = st;
        gdsi_stream_stop(s);
        return -1;
    }
    s->stream = st;
    s->streamNode = node;
    return st->channel;
}

void gdsi_stream_stop(GdsiScene *s)
{
    GdsiStream *st = s->stream;
    if (!st)
        return;
    if (st->channel >= 0)
        soundKill(st->channel);
    timers_stop();
    fclose(st->f);
    free(st->ring);
    free(st->buf);
    free(st);
    s->stream = NULL;
    if (s->streamNode >= 0)
        s->voice[s->streamNode] = -1;
    s->streamNode = -1;
}

void gdsi_stream_update(GdsiScene *s)
{
    GdsiStream *st = s->stream;
    if (!st)
        return;
    uint16_t count = TIMER_DATA(STREAM_TIMER + 1);
    st->played += (uint16_t)(count - st->lastCount);
    st->lastCount = count;
    if (st->end && st->played >= st->end) {
        gdsi_stream_stop(s);
        return;
    }
    if (st->played > st->written) {
        // fell behind (a frame of more than half a lap): carry on from where the channel is
        s->streamUnderruns++;
        st->written = st->played;
    }
    refill(st, st->played + AHEAD);
}
