/**
 * music_nds.c — the soundtrack on the Nintendo DS: CD audio tracks 2-21 streamed from the card (phase N4).
 *
 * The game asks for the music through the PlayStation console's CD-audio calls (sr_cdaPlay / Halt / Volume, PauseCD /
 * ResumeCD around the loads). Here each track is a file MUSIC/TRKnn.PCM made on the host by tools/nds/mkmusic.py: 16-bit
 * stereo at the DS mixer's own rate of 32,768 Hz (a band-limited resample of the 44.1 kHz rip, so the hardware does not
 * have to alias it). Only a ring of RING_BYTES is in RAM: the main thread keeps it full from the card (platform_frame and
 * the menus' pump call ndsMusicPump), and maxmod's stream callback, which runs in the interrupt, copies the next block
 * out of it. A hold (a pack read is coming) or an empty ring gives silence and the song carries on where it stopped.
 */

#include <maxmod9.h>
#include <nds.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sonicr_functions.h"

#ifndef iprintf
#define iprintf printf /* BlocksDS's picolibc has no iprintf (as in platform_nds.c) */
#endif

#define RING_BYTES  (64 * 1024) /* half a second of audio */
#define READ_BYTES  (8 * 1024)
#define STREAM_RATE 32768
#define BLOCK_SAMPLES 2048 /* maxmod's stream buffer: 62 ms; the callback is called for half of it at a time */

typedef struct {
    char magic[4]; /* "SRMU" */
    uint32_t rate; /* 32768 */
    uint32_t frames;
    uint32_t loopStart; /* frame the song returns to when it loops */
} MusicHeader;

static uint8_t s_ring[RING_BYTES] __attribute__((aligned(4)));
static volatile uint32_t s_wr, s_rd; /* byte counters; the data is s_ring[count % RING_BYTES] */
static volatile int s_hold;          /* a pack read is under way: silence, nothing consumed */
static volatile int s_playing;       /* a song is open (the ring may still run dry) */
static volatile int s_volume = 128;  /* Mix_VolumeMusic 0..128 */
static int s_loop;
static FILE *s_file;
static uint32_t s_dataStart, s_loopStart, s_frames, s_frameAt;
static int s_started; /* mmInit and the stream are up */


/* ---- the sound effects: up to SFX_VOICES voices mixed into the same stream ----
 * SFX.BNK (tools/nds/mkfx.py): IMA ADPCM samples at their own rates, kept in RAM. A voice steps through its sample at
 * rate x freq / 22050 (the game's pitch: 22050 = as recorded), linearly interpolated, times its volume, added to the music.
 * The calls come from the game in the main thread; the callback runs in the interrupt, so a voice changes under a
 * critical section. */
#define SFX_VOICES  8
/* SFX_HW=1: the effects play on the DS's own sound channels (IMA-ADPCM in hardware, the ARM7 runs them) instead of being
 * mixed in the ARM9's stream interrupt (user, 2026-12-22). A play that finds no free channel falls back to the software voices
 * below. make ... CFLAGS+=-DSFX_HW=0 goes back to the software mixer alone. */
#ifndef SFX_HW
#define SFX_HW 0 /* off by default since 2026-12-23: the music and the effects clicked on the console (make SFX_HW=1 to try it again) */
#endif
#define SFX_FAR_VOL 20 /* of 256: a looping voice quieter than this (about -22 dB) is skipped by the mixer (user, 2026-12-18) */
#define SFX_SLOTS   64
#define SFX_RAM_CAP (400 * 1024) /* what the effects may take of the heap (the course arena needs its 560 KiB) */

typedef struct {
    const uint8_t *data; /* the coded nibbles after the first sample */
    const uint8_t *hw;   /* the same bytes with the DS's 4-byte ADPCM header in front (data = hw + 4), 0 if not kept */
    uint32_t samples;
    uint16_t rate;
    int16_t first;
} SfxSample;

typedef struct {
    const SfxSample *smp;
    uint32_t n;       /* samples decoded so far (the one in `cur`) */
    uint32_t frac;    /* 16.16 position between prev and cur */
    uint32_t step;    /* 16.16 samples per output sample */
    int32_t prev, cur;
    int pred, index;
    int vol;          /* 0..256 */
    int8_t slot;      /* the game's slot, -1 free */
    uint8_t loop, active;
    uint32_t serial;
} SfxVoice;

static const int16_t kIdxAdj[8] = {-1, -1, -1, -1, 2, 4, 6, 8};
static const uint16_t kStep[89] = {7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55,
    60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598,
    658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026,
    4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385,
    24623, 27086, 29794, 32767};

static SfxSample s_smp[SFX_SLOTS];       /* by slot (shared samples point at the same data) */
static SfxVoice s_sv[SFX_VOICES];
static struct { uint16_t vol, gain, freq; uint8_t voiceMode, voiceLoop; int8_t voice; int16_t hwId; uint32_t hwEnd; } s_sl[SFX_SLOTS]; /* hwId: the ARM7's channel, -1 none; hwEnd: when a one-shot ends (ms), 0 looping */
static uint32_t s_serial;
static int s_sfxReady;
static uint32_t s_sfxKb, s_sfxSlots;

static void voiceRestart(SfxVoice *v)
{
    v->pred = v->smp->first;
    v->index = 0;
    v->cur = v->prev = v->smp->first;
    v->n = 0;
    v->frac = 0;
}

static inline int32_t voiceNext(SfxVoice *v) /* the next sample of the voice's sample; at the end: loops or stops */
{
    if (v->n + 1 >= v->smp->samples) {
        if (!v->loop) { v->active = 0; return v->cur; }
        voiceRestart(v);
        return v->cur;
    }
    const uint32_t k = v->n; /* nibble k of the coded data */
    const uint32_t code = (v->smp->data[k >> 1] >> ((k & 1) * 4)) & 15;
    const int step = kStep[v->index];
    int d = step >> 3;
    if (code & 4) d += step;
    if (code & 2) d += step >> 1;
    if (code & 1) d += step >> 2;
    v->pred += (code & 8) ? -d : d;
    if (v->pred > 32767) v->pred = 32767;
    if (v->pred < -32768) v->pred = -32768;
    v->index += kIdxAdj[code & 7];
    if (v->index < 0) v->index = 0;
    if (v->index > 88) v->index = 88;
    v->n++;
    return v->pred;
}

/* The ADPCM step's difference for every (index, code & 7): what voiceNext computed with three branches per sample. */
static int32_t s_diff[89 * 8];
static int s_diffReady;
static void buildDiff(void)
{
    for (int i = 0; i < 89; i++)
        for (int c = 0; c < 8; c++) {
            const int step = kStep[i];
            int d = step >> 3;
            if (c & 4) d += step;
            if (c & 2) d += step >> 1;
            if (c & 1) d += step >> 2;
            s_diff[i * 8 + c] = d;
        }
    s_diffReady = 1;
}

/* adds the effects into `out` (stereo, `frames` samples). Each voice is stepped with its state in locals into one mono
 * 32-bit sum (this ran in the interrupt at up to 8 ms a block with eight voices: the state lived in memory, every voice
 * clamped both channels every sample); the sum is added to the music and clamped once. */
static void mixSfx(int16_t *out, uint32_t frames)
{
    static int32_t acc[BLOCK_SAMPLES];
    if (!s_diffReady) buildDiff();
    if (frames > BLOCK_SAMPLES) frames = BLOCK_SAMPLES;
    int any = 0;
    for (int i = 0; i < SFX_VOICES; i++) {
        SfxVoice *v = &s_sv[i];
        if (!v->active) continue;
        if (v->loop && v->vol < SFX_FAR_VOL) continue; /* a looping effect that is far away (the other racers' engines) is not stepped at all: it stands still and goes on where it stopped */
        if (!any) memset(acc, 0, frames * sizeof acc[0]), any = 1;
        const uint8_t *const data = v->smp->data;
        const uint32_t ns = v->smp->samples;
        const int32_t first = v->smp->first;
        const uint32_t stepOut = v->step;
        const int32_t vol = v->vol;
        const int loop = v->loop;
        uint32_t n = v->n, frac = v->frac;
        int32_t prev = v->prev, cur = v->cur;
        int pred = v->pred, index = v->index, active = 1;
        for (uint32_t f = 0; f < frames && active; f++) {
            const int32_t sm = prev + (((cur - prev) * (int32_t)(frac >> 4)) >> 12); /* 16 bits x 12 bits */
            acc[f] += (sm * vol) >> 8;
            frac += stepOut;
            while (frac >= 65536 && active) {
                frac -= 65536;
                prev = cur;
                if (n + 1 >= ns) {
                    if (!loop) { active = 0; break; }
                    pred = first, index = 0, cur = prev = first, n = 0, frac = 0; /* voiceRestart */
                    break;
                }
                const uint32_t code = (data[n >> 1] >> ((n & 1) * 4)) & 15;
                const int32_t d = s_diff[index * 8 + (code & 7)];
                pred += (code & 8) ? -d : d;
                if (pred > 32767) pred = 32767;
                if (pred < -32768) pred = -32768;
                index += kIdxAdj[code & 7];
                if (index < 0) index = 0;
                if (index > 88) index = 88;
                n++;
                cur = pred;
            }
        }
        v->n = n, v->frac = frac, v->prev = prev, v->cur = cur, v->pred = pred, v->index = index, v->active = (uint8_t)active;
        if (!v->active && v->slot >= 0) {
            if (s_sl[v->slot].voice == i) s_sl[v->slot].voice = -1;
            v->slot = -1;
        }
    }
    if (!any) return;
    for (uint32_t f = 0; f < frames; f++) {
        const int32_t m = acc[f];
        int32_t l = out[2 * f] + m, r = out[2 * f + 1] + m;
        out[2 * f] = (int16_t)(l > 32767 ? 32767 : l < -32768 ? -32768 : l);
        out[2 * f + 1] = (int16_t)(r > 32767 ? 32767 : r < -32768 ? -32768 : r);
    }
}

/* the maxmod stream callback, in the interrupt: `length` stereo samples of 16 bits */
uint32_t g_ndsMixWorst; /* ticks of the slowest stream callback since the statistics page read it */
extern uint32_t ndsTicks(void);
static mm_word streamCallbackBody(mm_word length, mm_addr dest, mm_stream_formats format);
static mm_word streamCallback(mm_word length, mm_addr dest, mm_stream_formats format)
{
    const uint32_t t0 = ndsTicks();
    const mm_word r = streamCallbackBody(length, dest, format);
    const uint32_t dt = ndsTicks() - t0;
    if (dt > g_ndsMixWorst) g_ndsMixWorst = dt;
    return r;
}

static mm_word streamCallbackBody(mm_word length, mm_addr dest, mm_stream_formats format)
{
    (void)format;
    uint8_t *out = (uint8_t *)dest;
    uint32_t want = length * 4u;
    uint32_t have = 0;
    if (s_playing && !s_hold) {
        have = s_wr - s_rd;
        if (have > want) have = want;
        uint32_t off = s_rd % RING_BYTES, first = RING_BYTES - off;
        if (first > have) first = have;
        memcpy(out, s_ring + off, first);
        if (have > first) memcpy(out + first, s_ring, have - first);
        const int vol = s_volume;
        if (vol < 128) {
            int16_t *p = (int16_t *)out;
            for (uint32_t i = 0; i < have / 2; i++) p[i] = (int16_t)((p[i] * vol) >> 7);
        }
        s_rd += have;
    }
    if (have < want) memset(out + have, 0, want - have);
    if (s_sfxReady) mixSfx((int16_t *)out, length);
    return length;
}

static void startStream(void)
{
    if (s_started) return;
    mm_ds_system sys = {.mod_count = 0, .samp_count = 0, .mem_bank = 0, .fifo_channel = FIFO_MAXMOD};
    if (!mmInit(&sys)) return;
    mm_stream st = {.sampling_rate = STREAM_RATE,
                    .buffer_length = BLOCK_SAMPLES,
                    .callback = streamCallback,
                    .format = MM_STREAM_16BIT_STEREO,
                    .timer = MM_TIMER0,
                    .manual = false};
    mmStreamOpen(&st);
#if SFX_HW
    soundEnable(); /* libnds' sound commands (the effects' channels) go through the same ARM7 core */
#endif
    s_started = 1;
}

/* read from the song into the free part of the ring; at the end of a looping song, back to its loop point */
/* the card reads of the pump, for the statistics page: ticks of the worst call since the page last read it, and the frame's total */
uint32_t g_ndsMusicWorst, g_ndsMusicTotal;
extern uint32_t ndsTicks(void);
static void musicPump(void);
void ndsMusicPump(void)
{
    const uint32_t t = ndsTicks();
    musicPump();
    const uint32_t d = ndsTicks() - t;
    g_ndsMusicTotal += d;
    if (d > g_ndsMusicWorst) g_ndsMusicWorst = d;
}

static void musicPump(void)
{
    if (!s_playing || !s_file) return;
    for (;;) {
        const uint32_t used = s_wr - s_rd;
        if (RING_BYTES - used < READ_BYTES) return;
        const uint32_t left = (s_frames - s_frameAt) * 4u;
        if (left == 0) {
            if (!s_loop) { /* a song that plays once: the ring drains, then silence */
                fclose(s_file);
                s_file = 0;
                return;
            }
            fseek(s_file, (long)(s_dataStart + s_loopStart * 4u), SEEK_SET);
            s_frameAt = s_loopStart;
            continue;
        }
        uint32_t off = s_wr % RING_BYTES;
        uint32_t n = READ_BYTES < left ? READ_BYTES : left;
        if (n > RING_BYTES - off) n = RING_BYTES - off; /* up to the end of the ring; the next read starts at its top */
        size_t got = fread(s_ring + off, 1, n, s_file);
        if (got == 0) { s_frames = s_frameAt; continue; }
        got &= ~3u;
        s_wr += (uint32_t)got;
        s_frameAt += (uint32_t)(got / 4u);
    }
}

void sr_cdaHalt(void)
{
    s_playing = 0;
    if (s_file) { fclose(s_file); s_file = 0; }
    s_rd = s_wr = 0;
}

void sr_cdaPlay(int track, int loop)
{
    sr_cdaHalt();
    char path[32];
    snprintf(path, sizeof(path), "MUSIC/TRK%02d.PCM", track);
    s_file = fopen(path, "rb");
    if (!s_file) return; /* no music file: the game runs silent */
    MusicHeader h;
    if (fread(&h, 1, sizeof(h), s_file) != sizeof(h) || memcmp(h.magic, "SRMU", 4) != 0 || h.rate != STREAM_RATE) {
        fclose(s_file);
        s_file = 0;
        return;
    }
    s_dataStart = sizeof(h);
    s_frames = h.frames;
    s_loopStart = h.loopStart < h.frames ? h.loopStart : 0;
    s_frameAt = 0;
    s_loop = loop;
    startStream();
    s_playing = 1;
    ndsMusicPump(); /* fill the ring before the first block is asked for */
}

void sr_cdaVolume(int volume) { s_volume = volume < 0 ? 0 : volume > 128 ? 128 : volume; }

/* a pack read is coming: the ring stays as it is, the stream plays silence until it ends */
void PauseCD(void) { s_hold = 1; }
void ResumeCD(void) { s_hold = 0; }
int sr_cdaHoldPush(void)
{
    const int before = s_hold;
    s_hold = 1;
    return before;
}
void sr_cdaHoldPop(int held)
{
    if (!held) s_hold = 0;
}
int RunningFromSlowMedia(void) { return 1; } /* an SD card: the loads hold the music (it would run dry anyway) */

/* ---- the game's sound-effect calls (audio/sr_sound.h) ---- */
static int pickVoice(int slot)
{
    if (s_sl[slot].voice >= 0 && s_sv[(int)s_sl[slot].voice].slot == slot) return s_sl[slot].voice; /* playing it again restarts */
    int best = -1;
    for (int i = 0; i < SFX_VOICES; i++)
        if (!s_sv[i].active) return i;
    for (int i = 0; i < SFX_VOICES; i++) /* none free: the oldest one-shot, else the oldest */
        if (!s_sv[i].loop && (best < 0 || s_sv[i].serial < s_sv[best].serial)) best = i;
    if (best < 0)
        for (int i = 0; i < SFX_VOICES; i++)
            if (best < 0 || s_sv[i].serial < s_sv[best].serial) best = i;
    return best;
}

static uint32_t stepOf(int slot)
{
    const uint32_t f = s_sl[slot].voiceMode ? s_sl[slot].freq : 22050u;
    return (uint32_t)(((uint64_t)s_smp[slot].rate * 65536u * f) / (22050u * (uint64_t)STREAM_RATE));
}

static int volOf(int slot) { return s_sl[slot].voiceMode ? s_sl[slot].gain : s_sl[slot].vol * 2; }

void sr_sndInit(void)
{
    if (s_sfxReady) return;
    for (int i = 0; i < SFX_SLOTS; i++) {
        s_sl[i].vol = 128, s_sl[i].gain = 256, s_sl[i].freq = 22050, s_sl[i].voice = -1, s_sl[i].hwId = -1;
    }
    for (int i = 0; i < SFX_VOICES; i++) s_sv[i].slot = -1;
    startStream();
    FILE *f = fopen("SFX/SFX.BNK", "rb");
    if (!f) { iprintf("sfx: no SFX/SFX.BNK\n"); return; }
    uint8_t hdr[12 + SFX_SLOTS * 16]; /* "SRSF", version, slot count, then the slot entries */
    if (fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr) || memcmp(hdr, "SRSF", 4) != 0) {
        fclose(f);
        iprintf("sfx: bad SFX.BNK\n");
        return;
    }
    /* the most played first, so a short heap loses the rare ones */
    static const uint8_t order[] = {0x1D, 0x20, 0x03, 0x04, 0x10, 0x15, 0x14, 0x18, 0x07, 0x08, 0x09, 0x0A, 0x0D, 0x02, 0x01,
        0x00, 0x35, 0x36, 0x37, 0x1B, 0x22, 0x32, 0x33, 0x34, 0x1F, 0x21, 0x0E, 0x0F, 0x12, 0x13, 0x16, 0x1A, 0x24, 0x1C,
        0x23, 0x27, 0x05, 0x06, 0x0B, 0x11, 0x1E, 0x2D};
    uint32_t used = 0;
    for (unsigned k = 0; k < sizeof(order); k++) {
        const int slot = order[k];
        const uint8_t *e = hdr + 12 + slot * 16;
        uint32_t off, n, rate, first;
        memcpy(&off, e, 4), memcpy(&n, e + 4, 4);
        rate = e[8] | (uint32_t)e[9] << 8;
        first = (uint16_t)(e[10] | e[11] << 8);
        if (!off || n < 2) continue;
        int shared = -1; /* an earlier slot with the same data */
        for (int j = 0; j < SFX_SLOTS; j++)
            if (s_smp[j].data && j != slot) {
                const uint8_t *ej = hdr + 12 + j * 16;
                uint32_t oj;
                memcpy(&oj, ej, 4);
                if (oj == off) { shared = j; break; }
            }
        SfxSample *sm = &s_smp[slot];
        if (shared >= 0) {
            *sm = s_smp[shared];
        } else {
            const uint32_t bytes = n / 2;
            if (used + bytes > SFX_RAM_CAP) continue;
            uint8_t *buf = (uint8_t *)malloc(((bytes + 4 + 3) & ~3u)); /* [header 4][nibbles][padding to a word] */
            if (!buf) continue;
            if (fseek(f, (long)off, SEEK_SET) != 0 || fread(buf + 4, 1, bytes, f) != bytes) { free(buf); continue; }
            buf[0] = (uint8_t)(first & 255), buf[1] = (uint8_t)(first >> 8), buf[2] = 0, buf[3] = 0; /* predictor, step index 0 */
            for (uint32_t z = bytes + 4; z & 3; z++) buf[z] = 0;
            DC_FlushRange(buf, (bytes + 4 + 3) & ~3u); /* the ARM7 reads it from main RAM */
            used += bytes + 4;
            sm->data = buf + 4;
            sm->hw = buf;
        }
        sm->samples = n, sm->rate = (uint16_t)rate, sm->first = (int16_t)first;
        s_sfxSlots++;
    }
    fclose(f);
    s_sfxKb = used / 1024;
    s_sfxReady = 1;
    iprintf("sfx: %u slots, %u KiB\n", (unsigned)s_sfxSlots, (unsigned)s_sfxKb);
}


/* ---- the effects on the DS's sound channels ---- */
#if SFX_HW
extern uint32_t platform_get_time_ms(void);

static int hwAlive(int slot) /* the slot's channel may still be playing it (a finished one-shot's channel may be another sound's now) */
{
    if (s_sl[slot].hwId < 0) return 0;
    if (s_sl[slot].hwEnd && (int32_t)(platform_get_time_ms() - s_sl[slot].hwEnd) >= 0) { s_sl[slot].hwId = -1; return 0; }
    return 1;
}

static void hwStop(int slot)
{
    if (hwAlive(slot)) soundKill(s_sl[slot].hwId);
    s_sl[slot].hwId = -1;
}

static unsigned hwFreq(int slot)
{
    const uint32_t f = s_sl[slot].voiceMode ? s_sl[slot].freq : 22050u;
    uint32_t hz = (uint32_t)(((uint64_t)s_smp[slot].rate * f) / 22050u);
    return hz < 1000 ? 1000 : hz > 48000 ? 48000 : hz;
}

static int hwVol(int slot)
{
    const int v = volOf(slot);
    return v <= 0 ? 0 : v >= 256 ? 127 : (v * 127) >> 8;
}

static int hwPlay(int slot)
{
    const SfxSample *sm = &s_smp[slot];
    if (!sm->hw) return 0;
    hwStop(slot);
    const int loop = s_sl[slot].voiceMode && s_sl[slot].voiceLoop;
    const unsigned hz = hwFreq(slot);
    const uint32_t bytes = 4 + sm->samples / 2;
    const int id = soundPlaySample(sm->hw, SoundFormat_ADPCM, (bytes + 3) & ~3u, (uint16_t)hz, (uint8_t)hwVol(slot), 64, loop, 1);
    if (id < 0) return 0;
    s_sl[slot].hwId = (int16_t)id;
    s_sl[slot].hwEnd = loop ? 0 : platform_get_time_ms() + (uint32_t)(((uint64_t)sm->samples * 1000u) / hz) + 40;
    return 1;
}
#endif

void sr_sndPlay(int slot, int loops)
{
    if (!s_sfxReady || slot < 0 || slot >= SFX_SLOTS || !s_smp[slot].data) return;
    if (loops == 0) s_sl[slot].voiceMode = 0;
#if SFX_HW
    if (hwPlay(slot)) return;
#endif
    const int cs = enterCriticalSection();
    const int i = pickVoice(slot);
    SfxVoice *v = &s_sv[i];
    if (v->active && v->slot >= 0 && v->slot != slot && s_sl[v->slot].voice == i) s_sl[v->slot].voice = -1;
    v->active = 0;
    v->smp = &s_smp[slot];
    v->slot = (int8_t)slot;
    v->loop = s_sl[slot].voiceMode && s_sl[slot].voiceLoop;
    v->step = stepOf(slot);
    v->vol = volOf(slot);
    v->serial = ++s_serial;
    voiceRestart(v);
    s_sl[slot].voice = (int8_t)i;
    v->active = 1;
    leaveCriticalSection(cs);
}

void sr_sndHalt(int slot)
{
    if (!s_sfxReady) return;
#if SFX_HW
    for (int k = 0; k < SFX_SLOTS; k++)
        if (slot < 0 || slot == k) hwStop(k);
#endif
    const int cs = enterCriticalSection();
    for (int i = 0; i < SFX_VOICES; i++)
        if (s_sv[i].active && (slot < 0 || s_sv[i].slot == slot)) {
            s_sv[i].active = 0;
            if (s_sv[i].slot >= 0 && s_sl[s_sv[i].slot].voice == i) s_sl[s_sv[i].slot].voice = -1;
            s_sv[i].slot = -1;
        }
    leaveCriticalSection(cs);
}

static void liveUpdate(int slot, int what) /* 0 volume, 1 pitch */
{
#if SFX_HW
    if (s_sfxReady && hwAlive(slot)) {
        if (what == 0) soundSetVolume(s_sl[slot].hwId, (uint8_t)((s_sl[slot].voiceMode && s_sl[slot].voiceLoop && volOf(slot) < SFX_FAR_VOL) ? 0 : hwVol(slot)));
        else soundSetFreq(s_sl[slot].hwId, (uint16_t)hwFreq(slot));
        return;
    }
#endif
    const int i = s_sl[slot].voice;
    if (!s_sfxReady || i < 0 || s_sv[i].slot != slot || !s_sv[i].active) return;
    if (what == 0) s_sv[i].vol = volOf(slot);
    else s_sv[i].step = stepOf(slot);
}

void sr_sndVolume(int slot, int volume)
{
    if (slot < 0 || slot >= SFX_SLOTS || volume < 0) return;
    s_sl[slot].vol = (uint16_t)(volume > 128 ? 128 : volume);
    if (!s_sl[slot].voiceMode) liveUpdate(slot, 0);
}

void sr_sndPan(int slot, int left, int right) { (void)slot; (void)left; (void)right; } /* the original plays centred */

void sr_sndVoice(int slot, int freqHz, int gain256, int loop)
{
    if (slot < 0 || slot >= SFX_SLOTS) return;
    s_sl[slot].voiceMode = 1;
    s_sl[slot].voiceLoop = loop ? 1 : 0;
    s_sl[slot].freq = (uint16_t)(freqHz > 0 && freqHz < 65536 ? freqHz : 22050);
    s_sl[slot].gain = (uint16_t)(gain256 < 0 ? 0 : gain256 > 256 ? 256 : gain256);
}

void sr_sndVoiceFreq(int slot, int freqHz)
{
    if (slot < 0 || slot >= SFX_SLOTS || freqHz <= 0 || freqHz >= 65536) return;
    s_sl[slot].freq = (uint16_t)freqHz;
    if (s_sl[slot].voiceMode) liveUpdate(slot, 1);
}

void sr_sndVoiceGain(int slot, int gain256)
{
    if (slot < 0 || slot >= SFX_SLOTS) return;
    s_sl[slot].gain = (uint16_t)(gain256 < 0 ? 0 : gain256 > 256 ? 256 : gain256);
    if (s_sl[slot].voiceMode) liveUpdate(slot, 0);
}
