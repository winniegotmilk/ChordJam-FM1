/* SPDX-License-Identifier: GPL-3.0-only */
/* Chord Jam FM-1: a small chord-jam instrument for the M-VAVE FM-1, a sibling of the Chord Jam browser app.
 * Built on Dinghy (zvenson/dinghy, after Felucca and SLOOP): platform.c, kit_clock.h and kit_midi.h are theirs.
 *
 *   lower keys F3..E4   the white keys are the chords of the key (I ii iii IV V vi vii), the black keys colour them
 *                       while held: F#3 7th, G#3 sus4, A#3 add9, C#4 major<->minor, D#4 sus2
 *   upper keys F4..G5   a melody, every key a note of the scale (15 steps); OCT- / OCT+ move it
 *   PLAY                the band plays the island (the chord loop) round; a chord key held takes over while held
 *   REC                 write the island: each chord key goes into the next slot; SELECT moves the pen; HOME = done
 *   SELECT              the key (C..B)            SEL      the mode (major, minor, dorian, mixolydian)
 *   ALGORITHM           the chord sound (keys, pad, pluck)
 *   KNOB 1..4           chord pattern, bass pattern, drum groove, tempo
 *   PRESETS             how many slots the island has (1..8)
 *   ARP SEQ FX          chords, bass, drums on / off
 *   SAVE                save now (it also saves by itself a few seconds after a change, while the band is stopped)
 *   GLO                 the engine's timing in the corner
 *
 * Rules of the chip: integers only, no float, no 64-bit division (docs/RULES.md). tests/host.c runs this file on a
 * computer: tests/run_chordjam.sh. */
#include <stdint.h>
static void app_idle(void);
static void clock_rt(uint32_t st);
#define APP_NAME "CHORD JAM"
#define STORE_MAGIC 0x31464A43u                 /* "CJF1": never another firmware's settings */
#define CV_MAX (240u * 240u)                    /* the whole screen as a back buffer (113 KB of the pool) */
#define LCD_IDLE app_idle
#define MIDI_RT_HOOK(st) clock_rt(st)
#include "platform.c"
#include "cj_jam.h"
#include "cj_art.h"

/* ---- the clock's ticks (kit_clock.h, in the ISR), 24 a beat, queued at their frame; the off 16ths a little later
 * when the groove swings (they may then fall in the next block: a small queue keeps them) */
static struct { uint32_t ofs, step; } sev[24];  /* (step: the tick) */
static uint32_t nsev, fr_now, seq_ofs;          /* fr_now: frames rendered before this block */
static struct { uint32_t at, step; } swq[8];
static uint32_t nswq;
static volatile uint32_t swing_fr;              /* frames an off 16th is late (main loop: tempo x the groove's swing) */
static void app_tick(uint32_t tick, uint32_t ofs)
{
    if (tick % 12u == 6u && swing_fr && nswq < 8u) { swq[nswq].at = fr_now + ofs + swing_fr; swq[nswq].step = tick; nswq++; return; }
    if (nsev < 24u) { sev[nsev].ofs = ofs; sev[nsev].step = tick; nsev++; }
}
#define CLOCK_TICK(tick, ofs) app_tick(tick, ofs)
#include "kit_clock.h"

/* ======================================================================== the sound (audio ISR) */
#define SIN_BITS 11u
static int16_t SIN[1u << SIN_BITS];             /* one cycle, built at boot (RAM: quick in the ISR) */
#define SN(ph) ((int32_t)SIN[(uint32_t)(ph) >> (32u - SIN_BITS)])

static const uint32_t INC_C9[12] = {            /* MIDI 120..131: f * 2^32 / 44100; lower octaves shift right */
    815363807u, 863847862u, 915214929u, 969636441u, 1027294024u, 1088380105u,
    1153098554u, 1221665363u, 1294309365u, 1371273005u, 1452813141u, 1539201906u};
static const uint32_t PER_C9[12] = {            /* MIDI 120..131: 44100 / f in 16.16; lower octaves shift left */
    345214u, 325839u, 307551u, 290289u, 273997u, 258618u, 244103u, 230403u, 217471u, 205265u, 193745u, 182871u};
static uint32_t note_inc(uint32_t n) { if (n > 127u) n = 127u; return INC_C9[n % 12u] >> (10u - n / 12u); }
static uint32_t note_per(uint32_t n) { if (n > 127u) n = 127u; return PER_C9[n % 12u] << (10u - n / 12u); }

/* envelope coefficients per 16-frame chunk, Q15: 32768 * exp(-16 / (tau * 44100)) */
#define TAU_5MS 30416
#define TAU_20MS 32179
#define TAU_40MS 32473
#define TAU_80MS 32621
#define TAU_150MS 32689
#define TAU_300MS 32728
#define TAU_600MS 32748
#define TAU_1S 32756
#define TAU_2S 32762
#define CH 16u                                  /* the envelope chunk */

enum { VT_KEYS, VT_PAD, VT_PLUCK, VT_LEAD, VT_BASS };
enum { ST_OFF, ST_ATT, ST_DEC, ST_REL };
#define KS_LEN 512u
typedef struct {
    uint32_t ph, ph2, inc, inc2, age;
    int32_t env, sus, atk, dk, rk;              /* Q15 level; sustain; attack step per chunk; decay, release coefficients */
    int32_t k, k_end, kk;                       /* FM depth now, where it goes, its coefficient */
    int32_t lvl, panl, panr, gate, delay;       /* gate: frames left (-1 = held); delay: frames before it starts */
    int32_t lp, lp2, fc, last;                  /* filters (pad), the pluck's last output */
    uint32_t per, ksw;                          /* pluck: period 16.16, write position */
    uint8_t type, st, note, grp;                /* grp: 0 chords, 1 melody */
} cj_voice_t;
#define NCV 8u                                  /* chord voices */
#define NMV 2u                                  /* melody voices */
static cj_voice_t cv[NCV], mv[NMV], bv;
static int16_t ks_buf[NCV][KS_LEN];
static uint32_t ages, rnd = 0x2545F491u;
static uint32_t xrand(void) { rnd ^= rnd << 13; rnd ^= rnd >> 17; rnd ^= rnd << 5; return rnd; }

/* the effects: a ping-pong delay synced to the tempo and Felucca's ROOM reverb (stereo: two of it, the right one a
 * little longer), both fed by sends from the parts */
#define DL_LEN 24000u                           /* 0.54 s a side */
static int16_t dlL[DL_LEN] __attribute__((section(".pool")));
static int16_t dlR[DL_LEN] __attribute__((section(".pool")));
static uint32_t dlp;
static int32_t dl_lpL, dl_lpR, send[256], rsend[256];
static const uint16_t REV_COMB[2][4] = {{1116, 1188, 1277, 1356}, {1139, 1211, 1300, 1379}};
static const uint16_t REV_AP[2][2] = {{556, 441}, {579, 464}};
static int16_t rev_comb[1][1379 + 1300 + 1211 + 1139] __attribute__((section(".pool")));
static int16_t rev_ap[1][579 + 464] __attribute__((section(".pool")));
static struct { uint32_t comb_i[4], ap_i[2]; int32_t comb_lp[4]; } rv[2];
static int32_t lim_g = 32767;
static uint32_t lim_hits;                       /* blocks the limiter turned down (the levels are set so it rarely does) */
/* the mix and the effects (main loop writes, Q15 / frames) */
static volatile int32_t vol_c = 26000, vol_b = 26000, vol_d = 26000, vol_l = 26000, rev_ret = 9000, rev_size = 28000,
                        dly_ret = 9000;
static volatile int32_t vol_p = 20000, vol_r = 20000;   /* the pad, the groove's riffs */
/* the master: tone shelves and a bus compressor (FX 2), before the limiter (main loop writes) */
static volatile int32_t eq_lo = 18000, eq_hi = 8000;    /* low shelf boost, high shelf cut (Q15 of the band) */
static volatile int32_t cmp_thr = 18000, cmp_mk = 22000;   /* threshold; make-up gain Q14; thr >= 40000 = off */
static volatile uint32_t dly_fr = 11025, click_on, bsnd, lsnd, kit, psnd, hum = 40;   /* hum: humanize 0..127 */
/* the melody's bend (KNOB 1 while a melody key is down; it springs back), vibrato (KNOB 2) and the slide into a note: 1/16 semitones */
static volatile int32_t bend_to, vib_depth;
static int32_t bend_now, slide_now, lead_off16;
static uint32_t vib_ph;
static volatile uint32_t spk_on = 1;            /* SPEAKER bass+ (MASTER page; see master()) */
static volatile uint32_t ring = 100;            /* the comping rings on towards the next hit: 0 as written .. 127 to the next */


/* main loop -> ISR: commands in a ring (one writer each side) */
enum { CMD_LIVE_ON = 1, CMD_LIVE_OFF, CMD_MEL_ON, CMD_MEL_OFF, CMD_PANIC, CMD_LIVE_BAR, CMD_LIVE_OFF_BAR, CMD_LIVE_START };   /* _BAR: at the next bar; _START: the band begins on it */
typedef struct { uint8_t cmd, n, a; uint8_t note[6]; } cmd_t;  /* note[5] = the bass root */
static cmd_t cq[32];
static volatile uint32_t cq_w, cq_r;

/* what the band plays: written by the main loop, read by the ISR */
typedef struct { uint8_t n, note[5], bass, fifth, third, sev, second, minor, sixth, fourth; } chord_t;   /* second, sixth, fourth, (a triad's) sev: as the key gives them */
static chord_t slot_ch[8];                      /* the island's chords, voiced */
static volatile uint32_t loop_len = 4, cpat = 1, bpat = 1, groove = 0, csnd = 0, mutes = 7u;   /* mutes: bit set = on */
/* the next island, waiting for the turn of the loop (endless) or the next bar (now): main loop fills, then sets the flag */
static chord_t pend_ch[8];
static volatile uint32_t pend_len, pend_flag;   /* pend_flag: 1 at the end of the rounds, 2 at the next bar from the top, 3 at the next bar in place */
static uint32_t bar_in_isle;
/* ISR -> main loop */
static volatile uint32_t ui_slot, ui_step = ~0u, ui_live, ui_run, ui_isle, dsp_us, dsp_max;
static chord_t live_ch;
static uint32_t live_on, seq_run, cur_slot;
static const chord_t *cur_ch = &slot_ch[0];
#ifdef DINGHY_HOST
static uint32_t ev_tk;                          /* (host only, CJ_EVLOG: every note the band plays, by the clock's tick) */
#define EVLOG(kind, a, b) do { if (getenv("CJ_EVLOG")) printf("EV %u %s %u %u\n", ev_tk, kind, (unsigned)(a), (unsigned)(b)); } while (0)
#else
#define EVLOG(kind, a, b) do { } while (0)
#endif
/* a section: the island played `rounds` times in a role, by a band (the groove and its sounds). The main loop writes
 * start_sec while the band is stopped and pend_sec before it raises pend_flag; the ISR takes them at the bar */
enum { R_INTRO, R_VERSE, R_PRE, R_CHORUS, R_BRIDGE, R_BREAK, R_N };
typedef struct {
    uint16_t groove;
    uint8_t csnd, bsnd, psnd, lsnd, kit, role, fill, key, mode, rounds, tune, arr, mach;   /* fill: how the band gets INTO this section (1..7 | 0x40 the bass walks in | 0x80 a crash on its one) */
    uint32_t seed;                              /* the tune's: the same seed, the same motif */
} sect_t;
static sect_t pend_sec, start_sec, sec;
static volatile uint32_t ui_role;
static volatile uint32_t ui_pstep;              /* the 16th of the 4-bar pattern the band is on (the pattern pages) */
static const uint8_t MODE_STEPS[4][7];


/* ---- Felucca's engines (Felucca-Engines, MIT, firmware/engines), its FM6 (msfa, Apache-2.0, firmware/felucca) and its
 * drum voices (GPL, firmware/felucca): a small host after their tests/fe_host.c and Felucca's voice.c / eng_fm6.c.
 * Four parts (chords, bass, melody, pad), six voices each, the presets' own envelopes on Felucca's curves
 * (tools/gen_env.py), FM6 on its patch's envelopes, blocks of CTL (32) frames */
#undef FS
#include "fe_tables.h"
#undef FS
#define FS 44100u
#define NVOICE 6
#define NPART 5                                 /* chords, bass, melody, pad, and the band's answers to the tune */
#include "../engines/felucca_engine.h"
enum { P_ATK, P_REL, P_FTYPE, P_E0, P_E1, P_E2, P_E3, P_E4, P_E5, P_E6, P_E7, P_COUNT };
typedef struct track { int16_t p[P_COUNT]; voice_t v[NVOICE]; } track_t;
static track_t trk[NPART];
#include "../engines/dsp.c"
#include "../engines/eng_analog.c"
#include "../engines/eng_wheel.c"
#include "../engines/eng_phase.c"
#include "../engines/eng_lofi.c"
#include "../engines/eng_trio.c"
#include "../felucca/drum_voice.c"
#include "cj_env.h"
#include "cj_fm6_tables.h"
#include "../felucca/fm6_core.c"
#include "cj_kit.h"                             /* the kit's sampled voices (tools/make_kit.py) */
#include "cj_fm6_patches.h"                     /* FM6 patches fitted to sampled instruments (tools/fmfit) */

/* the sounds: a Felucca engine and one of its presets, FM6 and one of its patches, or one of ours (OWN_*).
 * gain: Q8, evens them out (measured: tests/scripts/cj_levels.txt) */
enum { E_ANALOG, E_WHEEL, E_PHASE, E_LOFI, E_TRIO, E_FM6, E_WAVE, OWN_KEYS = 10, OWN_PAD, OWN_STRING, OWN_BASS, OWN_LEAD, OWN_OFF };
#include "cj_wave.h"                            /* the sampled instruments (a real attack, then a real cycle looped) */
static const engine_t *const ENGS[5] = {&ENG_ANALOG, &ENG_WHEEL, &ENG_PHASE, &ENG_LOFI, &ENG_TRIO};
static volatile uint32_t wave_off;              /* (host test: the FM6 patches in their place) */
#include "cj_attacks.h"                         /* the struck FM sounds' sampled attacks (tools/make_attacks.py) */
/* a struck FM note's first instant: a short sample of it (above 1.5 kHz, 35 ms) over the FM note as it starts */
static struct { const cj_atk_t *a; uint32_t pos, inc; int32_t g; uint8_t pi; } atk[4];
static uint8_t fp_pre[NPART];                   /* the FM6 patch a part plays */
static void atk_start(uint32_t pi, uint32_t note, uint32_t vel, uint32_t gain)
{
    static const uint16_t SEMI[12] = {32768, 34716, 36781, 38968, 41285, 43740, 46341, 49097, 52016, 55109, 58386, 61858};   /* half speed (22050 Hz) << 16, a semitone a step */
    static uint32_t rr;
    uint32_t k, n = note < 36u ? 36u : note > 96u ? 96u : note, oct = n / 12u, in;
    if (wave_off) return;
    for (k = 0; k < sizeof CJ_ATK / sizeof CJ_ATK[0] && CJ_ATK[k].patch != fp_pre[pi]; k++) {}
    if (k >= sizeof CJ_ATK / sizeof CJ_ATK[0]) return;
    in = SEMI[n % 12u]; in = oct >= 5u ? in << (oct - 5u) : in >> (5u - oct);
    rr = (rr + 1u) & 3u;
    atk[rr].a = &CJ_ATK[k]; atk[rr].pos = 0; atk[rr].inc = in; atk[rr].pi = (uint8_t)pi; atk[rr].g = (int32_t)(CJ_ATK[k].level * vel / 127u * 850u / (gain ? gain : 850u));   /* (against the patch's own gain: a quiet patch is turned up after this) */
}
static uint8_t WAVE_OF[CJ_NFM6];                 /* FM6 patch -> its sampled instrument + 1 (0: none); filled at start */
static void wave_map(void)
{
    WAVE_OF[CJF_PIANO] = CJW_PIANO + 1; WAVE_OF[CJF_GTR_CLEAN] = CJW_GTR_CLEAN + 1; WAVE_OF[CJF_NYLON] = CJW_NYLON + 1; WAVE_OF[CJF_STEEL] = CJW_STEEL + 1;
    WAVE_OF[CJF_HARP] = CJW_HARP + 1; WAVE_OF[CJF_BASS_ACOUSTIC] = CJW_BASS_ACOUSTIC + 1; WAVE_OF[CJF_BASS_FINGER] = CJW_BASS_FINGER + 1;
    WAVE_OF[CJF_STRINGS] = CJW_STRINGS + 1; WAVE_OF[CJF_FLUTE] = CJW_FLUTE + 1; WAVE_OF[CJF_TRUMPET] = CJW_TRUMPET + 1; WAVE_OF[CJF_SAX] = CJW_SAX + 1;
    WAVE_OF[CJF_BRASS] = CJW_BRASS + 1;
}
static const uint16_t WAVE_GAIN[CJ_NWAVE] = {788, 970, 295, 865, 690, 850, 850, 1000, 800, 1026, 1024, 400};   /* each to the loudness of the FM sound it stands in for (measured on the host: piano .. brass) */
static const preset_t *const ENG_PRESETS[5] = {ANALOG_PRESETS, WHEEL_PRESETS, PHASE_PRESETS, LOFI_PRESETS, TRIO_PRESETS};
typedef struct { const char *name; uint8_t eng, pre; uint16_t gain; } snd_t;
#define GLV(i) ((uint32_t)CJ_GROOVE[groove % CJ_NGROOVE].lvl[i])   /* the groove's own balance: chords bass pad drums top (64: as it is) */
#define NCSND 34u
static const snd_t CSND[NCSND] = {                  /* (gain 0: the FM6 patch's own, CJ_FM6_GAIN) */
    {"tine ep", E_FM6, CJF_EP_TINE, 0}, {"soft ep", OWN_KEYS, 0, 410}, {"organ", E_WHEEL, 2, 275}, {"jazz organ", E_WHEEL, 1, 247},
    {"rock organ", E_WHEEL, 4, 238}, {"soft pad", E_ANALOG, 1, 196}, {"strings", E_ANALOG, 11, 193}, {"pwm strings", E_ANALOG, 3, 173},
    {"phase strings", E_PHASE, 2, 140}, {"dx pad", E_FM6, CJF_PAD_WARM, 837}, {"brass", E_ANALOG, 9, 226}, {"dx brass", E_FM6, CJF_BRASS, 984},
    {"sine keys", E_ANALOG, 5, 214}, {"synth pluck", E_ANALOG, 8, 300}, {"nylon", E_FM6, CJF_NYLON, 0}, {"guitar", OWN_STRING, 0, 410},
    {"marimba", E_FM6, CJF_MARIMBA, 10800}, {"bell", E_PHASE, 4, 341}, {"chip choir", E_TRIO, 4, 290}, {"8-bit", E_LOFI, 2, 122},
    {"warm pad", OWN_PAD, 0, 490}, {"dx organ", E_FM6, CJF_ORGAN, 870}, {"fm ep", E_FM6, CJF_EP_FM, 0}, {"clav", E_FM6, CJF_CLAV, 0},
    {"vibes", E_FM6, CJF_VIBES, 0}, {"steel gtr", E_FM6, CJF_STEEL, 520}, {"fm strings", E_FM6, CJF_STRINGS, 0},
    {"fm choir", E_FM6, CJF_CHOIR, 725}, {"tubular bell", E_FM6, CJF_BELL, 413}, {"piano", E_FM6, CJF_PIANO, 850},
    {"crunch gtr", E_FM6, CJF_GTR_DRIVE, 0}, {"clean gtr", E_FM6, CJF_GTR_CLEAN, 0}, {"muted gtr", E_FM6, CJF_GTR_MUTE, 0}, {"harp", E_FM6, CJF_HARP, 0},
};
#define NPSND 9u
static const snd_t PSND[NPSND] = {
    {"off", OWN_OFF, 0, 0}, {"soft pad", E_ANALOG, 1, 216}, {"strings", E_ANALOG, 11, 150}, {"dx pad", E_FM6, CJF_PAD_WARM, 643},
    {"phase strings", E_PHASE, 2, 72}, {"choir", E_TRIO, 4, 264}, {"flute organ", E_WHEEL, 3, 255}, {"fm strings", E_FM6, CJF_STRINGS, 395},
    {"fm choir", E_FM6, CJF_CHOIR, 845},
};
#define NBSND 9u
static const snd_t BSND[NBSND] = {
    {"fm bass", OWN_BASS, 0, 256}, {"sub bass", E_ANALOG, 7, 326}, {"square bass", E_ANALOG, 2, 362}, {"acid", E_ANALOG, 4, 362},
    {"fat bass", E_TRIO, 0, 525}, {"wave bass", E_LOFI, 1, 630}, {"finger bass", E_FM6, CJF_BASS_FINGER, 3025}, {"synth bass", E_FM6, CJF_BASS_SYNTH, 500},
    {"upright bass", E_FM6, CJF_BASS_ACOUSTIC, 1150},
};
#define NLSND 26u
static const snd_t LSND[NLSND] = {
    {"soft lead", OWN_LEAD, 0, 388}, {"saw lead", E_ANALOG, 0, 324}, {"flute", E_WHEEL, 3, 326}, {"sync lead", E_TRIO, 2, 332},
    {"pulse lead", E_LOFI, 0, 376}, {"wave lead", E_LOFI, 3, 551}, {"bell", E_PHASE, 4, 652}, {"wind", E_ANALOG, 10, 145},
    {"brass", E_PHASE, 0, 145}, {"tubular bell", E_FM6, CJF_BELL, 0}, {"fm flute", E_FM6, CJF_FLUTE, 215}, {"fm brass", E_FM6, CJF_BRASS, 795},
    {"nylon", E_FM6, CJF_NYLON, 0}, {"steel gtr", E_FM6, CJF_STEEL, 520}, {"vibes", E_FM6, CJF_VIBES, 0}, {"marimba", E_FM6, CJF_MARIMBA, 10800},
    {"tine ep", E_FM6, CJF_EP_TINE, 0}, {"clav", E_FM6, CJF_CLAV, 0}, {"fm strings", E_FM6, CJF_STRINGS, 0}, {"organ", E_WHEEL, 2, 275},
    {"trumpet", E_FM6, CJF_TRUMPET, 0}, {"sax", E_FM6, CJF_SAX, 0}, {"clean gtr", E_FM6, CJF_GTR_CLEAN, 0}, {"crunch gtr", E_FM6, CJF_GTR_DRIVE, 0},
    {"piano", E_FM6, CJF_PIANO, 0}, {"harp", E_FM6, CJF_HARP, 0},
};
#define NKIT 9u
static const char *const KIT_NAME[NKIT] = {"felucca", "80", "10", "66", "55", "77", "deep", "tight", "perc"};

typedef struct {
    const engine_t *e;
    const preset_t *pr;
    int32_t gate[NVOICE], wait[NVOICE], last[NVOICE], vs[NVOICE];
    uint32_t atk, dec, rel, sus;                /* the preset's envelope: Felucca's steps and coefficients */
    int32_t gain, poly, fm6;                    /* fm6: plays FM6 (its patch in fm6_p) */
    uint8_t note[NVOICE], vel[NVOICE], id;
} fpart_t;
static fpart_t fp[NPART];
static uint32_t fe_age;
static uint8_t fm6_p[NPART][FP_SIZE + 1u];
static fm6_note_t fm6_n[NPART][NVOICE];
static fm6_lfo_t fm6_l[NPART];
static int32_t fm6_dc[NPART][NVOICE];
static const int32_t FM6_DT0[6];

static void fm6_unpack(const uint8_t *b, uint8_t *v)   /* Felucca's eng_fm6.c: 128-byte record -> 155-byte voice */
{
    uint32_t k, i;
    for (k = 0; k < 6u; k++) {
        const uint8_t *o = b + k * 17u;
        uint8_t *d = v + k * FP_OP;
        for (i = 0; i < 11u; i++) d[i] = o[i] & 0x7Fu;
        d[FP_LC] = o[11] & 3u; d[FP_RC] = (o[11] >> 2) & 3u; d[FP_RS] = o[12] & 7u; d[FP_DET] = (o[12] >> 3) & 15u;
        d[FP_AMS] = o[13] & 3u; d[FP_KVS] = (o[13] >> 2) & 7u; d[FP_OL] = o[14] & 0x7Fu; d[FP_MODE] = o[15] & 1u;
        d[FP_FC] = (o[15] >> 1) & 31u; d[FP_FF] = o[16] & 0x7Fu;
    }
    for (i = 0; i < 9u; i++) v[FP_PR1 + i] = b[102 + i] & 0x7Fu;   /* pitch EG, algorithm */
    v[FP_ALG] &= 31u;
    v[FP_FB] = b[111] & 7u; v[FP_OKS] = (b[111] >> 3) & 1u;
    for (i = 0; i < 4u; i++) v[FP_LFS + i] = b[112 + i] & 0x7Fu;   /* LFO speed, delay, PMD, AMD */
    v[FP_LKS] = b[116] & 1u; v[FP_LFW] = (b[116] >> 1) & 7u; v[FP_LPMS] = (b[116] >> 4) & 7u;
    v[FP_TRNSP] = b[117] & 0x7Fu;
    for (i = 0; i < 10u; i++) v[FP_NAME + i] = b[118 + i] & 0x7Fu;
    v[FP_SIZE] = 0;
}

static void fp_select(uint32_t pi, const snd_t *s)   /* (ISR) a sound into a part: from rest when it changes */
{
    fpart_t *P = &fp[pi];
    track_t *t = &trk[pi];
    snd_t ws;
    uint32_t id, k;
    if (!WAVE_OF[CJF_PIANO]) wave_map();
    if (s->eng == E_FM6 && !wave_off && WAVE_OF[s->pre % CJ_NFM6]) {   /* an instrument that has its sampled voice plays that */
        ws.name = s->name; ws.eng = E_WAVE; ws.pre = (uint8_t)(WAVE_OF[s->pre % CJ_NFM6] - 1u); ws.gain = WAVE_GAIN[ws.pre];
        s = &ws;
    }
    id = 1u + (uint32_t)s->eng * 32u + s->pre;   /* (32 a kind: FM6 has 24 patches) */
    if (P->id == (uint8_t)id) return;
    {
        uint8_t *b = (uint8_t *)t;
        for (k = 0; k < sizeof *t; k++) b[k] = 0;
        b = (uint8_t *)&drw_t[pi]; for (k = 0; k < sizeof drw_t[pi]; k++) b[k] = 0;
        b = (uint8_t *)drw_v[pi]; for (k = 0; k < sizeof drw_v[pi]; k++) b[k] = 0;
        b = (uint8_t *)fm6_n[pi]; for (k = 0; k < sizeof fm6_n[pi]; k++) b[k] = 0;
    }
    P->id = (uint8_t)id;
    P->gain = s->gain ? s->gain : (s->eng == E_FM6 ? CJ_FM6_GAIN[s->pre % CJ_NFM6] : 256);
    for (k = 0; k < NVOICE; k++) P->gate[k] = P->wait[k] = P->last[k] = 0;
    P->fm6 = s->eng == E_FM6;
    P->e = s->eng < 5u ? ENGS[s->eng] : s->eng == E_WAVE ? &ENG_WAVE : 0;
    if (P->fm6) {
        fp_pre[pi] = s->pre;
        fm6_unpack(CJ_FM6[s->pre % CJ_NFM6], fm6_p[pi]);
        fm6_lfo_reset(&fm6_l[pi], fm6_p[pi]);
        P->poly = pi == 1u ? 1 : pi == 2u ? 2 : 4;   /* (FM6 is the heaviest: four voices a part) */
        return;
    }
    if (!P->e) return;
    P->pr = s->eng == E_WAVE ? &WAVE_PRESETS[s->pre % CJ_NWAVE] : &ENG_PRESETS[s->eng][s->pre];
    for (k = 0; k < 8u; k++) t->p[P_E0 + k] = P->pr->e[k];
    t->p[P_ATK] = P->pr->env[0]; t->p[P_REL] = P->pr->env[3]; t->p[P_FTYPE] = 0;
    P->atk = ENV_LIN[P->pr->env[0] & 127u]; P->dec = ENV_EXP[P->pr->env[1] & 127u];
    P->sus = (uint32_t)(P->pr->env[2] & 127u) << 17; P->rel = ENV_EXP[P->pr->env[3] & 127u];
    P->poly = pi == 1u ? 1 : pi == 2u ? (P->pr->mono ? 1 : 2) : NVOICE;
}
static void fp_start(uint32_t pi, uint32_t k)
{
    fpart_t *P = &fp[pi];
    voice_t *v = &trk[pi].v[k];
    int sounding = v->active && v->stage != 0;
    uint32_t ph0 = v->ph[0], ph1 = v->ph[1], ph2 = v->ph[2], j;
    int32_t sv[8];
    for (j = 0; j < 8u; j++) sv[j] = v->s[j];
    v->note = P->note[k]; v->vel = P->vel[k]; v->gate = 1; v->active = 1; v->stage = 1; v->age = ++fe_age;
    v->pitch16 = v->pitch_cur = (int32_t)v->note * 16; v->fine = (int32_t)(k & 1u) * 3 - 1;   /* (a hair apart) */
    v->side = (uint8_t)(k & 1u);
    P->vs[k] = 14500 + (int32_t)P->vel[k] * 144;   /* the velocity: -7 dB .. 0 (a band, not a solo: even) */
    if (P->fm6) {                               /* FM6 hears the velocity itself (its operators' sensitivity) */
        const uint8_t *p = fm6_p[pi];
        P->vs[k] = 32767;
        fm6_note_init(&fm6_n[pi][k], p, (int32_t)v->note + p[FP_TRNSP] - 24, P->vel[k], !sounding || !fm6_n[pi][k].live);
        atk_start(pi, v->note, P->vel[k], (uint32_t)P->gain);
        fm6_lfo_key(&fm6_l[pi]);
        if (!sounding) fm6_dc[pi][k] = 0;
        return;
    }
    if (!sounding) { v->env = v->env_out = 0; P->last[k] = 0; }
    P->e->note_on(&trk[pi], v);
    if (sounding) {                             /* a retrigger keeps the phases and the kept slots (fe_host.c) */
        v->ph[0] = ph0; v->ph[1] = ph1; v->ph[2] = ph2;
        for (j = 0; j < 8u; j++) if (j != 2u && j != 3u && (P->e->keep >> j & 1u)) v->s[j] = sv[j];
    }
}
static uint32_t fp_note(uint32_t pi, uint32_t note, int32_t gate, int32_t delay, uint32_t vel)
{
    fpart_t *P = &fp[pi];
    uint32_t k, best = 0, bs = 0xFFFFFFFFu;
    if (!P->e && !P->fm6) return 99u;
    for (k = 0; k < (uint32_t)P->poly; k++) {   /* a free voice, else a released one, else the oldest */
        voice_t *v = &trk[pi].v[k];
        uint32_t sc = !v->active && !P->wait[k] ? 0u : v->stage == 3u ? 1u + (uint32_t)(v->env >> 12) : 65536u + (v->age & 65535u);
        if (sc < bs) { bs = sc; best = k; }
    }
    P->note[best] = (uint8_t)note; P->vel[best] = (uint8_t)(vel > 127u ? 127u : vel < 1u ? 1u : vel); P->gate[best] = gate;
    if (delay > 0) P->wait[best] = delay; else { P->wait[best] = 0; fp_start(pi, best); }
    return best;
}
static void fp_release(uint32_t pi, int32_t note)   /* note < 0: all */
{
    fpart_t *P = &fp[pi];
    uint32_t k;
    for (k = 0; k < NVOICE; k++)
        if (note < 0 || P->note[k] == (uint8_t)note) {
            P->wait[k] = 0; P->gate[k] = 0;
            if (trk[pi].v[k].active && trk[pi].v[k].stage != 3u) { trk[pi].v[k].gate = 0; trk[pi].v[k].stage = 3; }
        }
}
static uint32_t fp_render(uint32_t pi, int32_t *buf)   /* one CTL block of a part into buf (mono, added); 1 if it sounds */
{
    fpart_t *P = &fp[pi];
    track_t *t = &trk[pi];
    uint32_t k, any = 0, i;
    int32_t lfv = 0, lfd = 0;
    if (!P->e && !P->fm6) return 0;
    for (k = 0; k < 4u; k++) if (atk[k].a && atk[k].pi == pi) {   /* the sampled attacks of this part's notes */
        const uint8_t *d = &CJ_ATK_PCM[atk[k].a->at];
        for (i = 0; i < CTL; i++) {
            uint32_t q = atk[k].pos >> 16;
            if (q + 1u >= atk[k].a->n) { atk[k].a = 0; break; }
            buf[i] += ((CJ_MULAW[d[q]] * 4) * atk[k].g) >> 8;
            atk[k].pos += atk[k].inc;
        }
        any = 1;
    }
    if (P->fm6) { lfv = fm6_lfo_sample(&fm6_l[pi]); lfd = fm6_lfo_delay(&fm6_l[pi]); }
    else if (P->e->block) P->e->block(t);
    for (k = 0; k < NVOICE; k++) {
        voice_t *v = &t->v[k];
        vmod_t m;
        if (pi == 2u && trk[pi].v[k].active) {      /* the melody bends */
            trk[pi].v[k].pitch16 = trk[pi].v[k].pitch_cur = (int32_t)trk[pi].v[k].note * 16 + lead_off16;
        }
        int32_t a;
        uint32_t base;
        if (P->wait[k]) { P->wait[k] -= (int32_t)CTL; if (P->wait[k] <= 0) { P->wait[k] = 0; fp_start(pi, k); } else continue; }
        if (!v->active) continue;
        if (P->gate[k] > 0) { P->gate[k] -= (int32_t)CTL; if (P->gate[k] <= 0) { P->gate[k] = 0; v->gate = 0; v->stage = 3; } }
        if (P->fm6) {                           /* FM6: the patch's envelopes are the voice (eng_fm6.c fm6_render) */
            const uint8_t *p = fm6_p[pi];
            fm6_note_t *n = &fm6_n[pi][k];
            int32_t bus[CTL];
            if (!v->gate && n->down) fm6_note_key(n, p, 0);
            if (fm6_note_done(n, p, p[FP_ALG])) { n->live = 0; v->active = 0; v->stage = 0; continue; }
            if (!fm6_note_compute(n, p, bus, lfv, lfd, fm6_note_logfreq(v->pitch16 + (p[FP_TRNSP] - 24) * 16, 0), p[FP_ALG], p[FP_FB],
                                  FM6_DT0, 0)) continue;
            for (i = 0; i < CTL; i++) {
                int32_t x = bus[i] - fm6_dc[pi][k];
                fm6_dc[pi][k] += x >> 10;       /* (FM puts sidebands at 0 Hz) */
                buf[i] += (int32_t)(((int64_t)x * VOICE_FS) >> 26);
            }
            any = 1;
            continue;
        }
        switch (v->stage) {                     /* Felucca's env_tick (voice.c) */
        case 1: v->env += (int32_t)P->atk; if (v->env >= 1 << 24) { v->env = 1 << 24; v->stage = 2; } break;
        case 2: v->env += mulq16((int32_t)P->sus - v->env, (int32_t)P->dec); break;
        case 3: v->env -= mulq16(v->env, (int32_t)P->rel); if (v->env < (1 << 12)) { v->env = 0; v->stage = 0; v->active = 0; } break;
        }
        if (!v->active) continue;
        a = v->env >> 9;
        if (P->e->amp) a = P->e->amp(t, v, a);
        if (!v->active) continue;
        a = (a * P->vs[k]) >> 15;
        base = pitch_inc((uint32_t)clamp(v->pitch16, 0, 2047));
        m.inc = base + (uint32_t)((int32_t)(base >> 12) * v->fine); m.pitch16 = v->pitch16;
        m.amp0 = P->last[k]; m.amp1 = a; m.envq15 = a; m.fine = v->fine; m.shape = 64 << 8;
        m.cutoff = (P->pr->fenv * a) >> 7;      /* ENV -> FILTER */
        P->last[k] = a;
        P->e->render(t, v, buf, CTL, &m);
        any = 1;
    }
    return any;
}

/* the drums: Felucca's voices on its 8 lanes (kick snare clap closed-hat open-hat tom rim bell), its own kit or a
 * model kit's pieces; the coefficients for the three levels of a hit made when the kit changes */
#define NDL 13u                                 /* kick snare clap hat-closed hat-open tom rim cowbell crash ride conga shaker clave */
static struct { dv_coef_t c[3]; dv_voice_t v; dv_metal_t mb; uint8_t cur, g; } dl[NDL];
static uint32_t kit_set = 99;
/* human timing and touch: a note of the band (hu_band: the band is playing, not your hands) starts a few
 * milliseconds late, by chance and by the humanize dial, and a little louder or softer; the drums wander least */
static uint32_t now_tk, hu_band;
static int32_t hu_take(uint32_t part, uint32_t *vel)   /* part: 0 drums, 1 bass, 2 chords, 3 the tune -> the note's start, samples from now */
{
    uint32_t r;
    if (!hu_band || !hum) return 0;
    r = xrand();
    *vel = *vel * (94u + ((r >> 8) % 13u)) / 100u;
    if (!*vel) *vel = 1u;
    return (int32_t)((r >> 16) % (1u + hum * (part ? 5u : 2u)));
}
static struct { int32_t wait; uint8_t vel; int8_t semi; } dpend[13][2];   /* drum hits waiting for their moment */
/* the sampled voices: a sampled hit for every lane but the kick (cj_kit.h: 22050 Hz, mu-law), played
 * at half speed into the 44100 Hz mix; a tom at the pitch asked for. Felucca's own kit plays them on every lane; a
 * model kit (80, 10 ...) keeps its synthesised drums and takes only the cymbals and hand percussion, which it has not. */
#define KS_SCALE 3                              /* a sample's 14 bits against Felucca's voices (measured: tests/kit levels) */
static struct { uint32_t pos, inc; uint16_t live, fade; } ks[NDL];
static volatile uint32_t kit_synth;             /* (host test: the synthesised kit) */
static uint32_t ks_on(uint32_t l) { return !kit_synth && CJ_KITV[l].n && (kit_set == 0u || l >= 8u); }
static void drums_kit(uint32_t k)               /* (ISR) */
{
    static const uint8_t OWN[NDL] = {DVT_PUNCH, DVT_SNARE, DVT_CLAP, DVT_HATC, DVT_HATO, DVT_TOM, DVT_RIM, DVT_BELL, DVT_CYM, DVT_CYM,
                                     DVT_CONGA, DVT_HATC, DVT_CLAVE};
    static const uint8_t LV[3] = {84, 92, 100}, AC[3] = {0, 0, 40};
    uint32_t l, j;
    if (k == kit_set) return;
    kit_set = k;
    for (l = 0; l < NDL; l++) {
        uint32_t type = (k == 0u || l >= 8u) ? OWN[l] : DV_KTYPE(k, l);   /* (the model kits have 8 lanes: the rest are ours) */
        for (j = 0; j < 3u; j++) {
            dv_param_t p;
            dv_default(&p, type);
            p.level = LV[j]; p.accent = AC[j];
            if (l == 9u) { p.decay = (uint8_t)(p.decay * 2u / 3u); p.tune = 40; p.level = (uint8_t)(LV[j] - 14u); }   /* the ride: shorter, higher, softer */
            if (l == 11u) { p.decay = (uint8_t)(p.decay / 2u); p.tune = 48; p.level = (uint8_t)(LV[j] - 10u); }     /* the shaker */
            dv_setup(&dl[l].c[j], &p);
        }
        dv_init(&dl[l].v, dl[l].c[0].type);
        if (dv_uses_metal(dl[l].c[0].type)) dv_metal_tune(&dl[l].mb, &dl[l].c[0]);
    }
}
static void drum_fire(uint32_t lane, uint32_t vel, int32_t semi);
static void drum_hit(uint32_t lane, uint32_t vel, int32_t semi)   /* vel 1..127; semi: semitones above the lane's own pitch (the toms) */
{
    if (!vel || lane >= NDL) return;
    if (vel > 127u) vel = 127u;
    EVLOG("drum", lane, vel);
    {
        int32_t d;
        d = hu_take(0, &vel);
        if (d > 0) { uint32_t q = dpend[lane][0].wait > 0 ? 1u : 0u; dpend[lane][q].wait = d; dpend[lane][q].vel = (uint8_t)vel; dpend[lane][q].semi = (int8_t)semi; return; }
    }
    drum_fire(lane, vel, semi);
}
static void drum_fire(uint32_t lane, uint32_t vel, int32_t semi)
{
    static const uint16_t RATE[13] = {24548, 26008, 27554, 29193, 30929, 32768, 34716, 36781, 38968, 41285, 43740, 46341, 49097};   /* half speed, -5 .. +7 semitones */
    dl[lane].cur = (uint8_t)(vel < 56u ? 0u : vel < 100u ? 1u : 2u);
    dl[lane].g = (uint8_t)(52u + vel * 92u / 127u);
    if (ks_on(lane)) { ks[lane].pos = 0; ks[lane].inc = RATE[semi < -5 ? 0 : semi > 7 ? 12 : semi + 5]; ks[lane].live = 1; ks[lane].fade = 0; }
    else dv_trigger(&dl[lane].v);
    if (lane == 3u) { dv_choke(&dl[4].v); if (ks[4].live) ks[4].fade = 256; }   /* a closed hat chokes the open one */
}
static void drum(uint32_t lane, uint32_t vel) { drum_hit(lane, vel, 0); }

/* ---- our own voices (e.piano, warm pad, guitar string, fm bass, soft lead), as before */
static void env_start(cj_voice_t *v, int32_t atk, int32_t dk, int32_t sus, int32_t rk)
{
    v->atk = atk; v->dk = dk; v->sus = sus; v->rk = rk; v->st = ST_ATT;
}
static cj_voice_t *pick(cj_voice_t *pool, uint32_t n)
{
    uint32_t i, best = 0, bs = 0xFFFFFFFFu;
    for (i = 0; i < n; i++) {                   /* a free one, else the quietest released, else the oldest */
        uint32_t s;
        if (pool[i].st == ST_OFF) s = 0;
        else if (pool[i].st == ST_REL) s = 1u + (uint32_t)pool[i].env;
        else s = 65536u + (0xFFFFu - ((ages - pool[i].age) & 0xFFFFu));
        if (s < bs) { bs = s; best = i; }
    }
    return &pool[best];
}
static uint32_t own_chord_type(void) { uint32_t e = CSND[csnd % NCSND].eng; return e == OWN_KEYS ? VT_KEYS : e == OWN_PAD ? VT_PAD : VT_PLUCK; }
static uint32_t chord_is_strum(void) { uint32_t e = CSND[csnd % NCSND].eng; return e == OWN_STRING || (e == E_ANALOG && CSND[csnd % NCSND].pre == 8u); }

static void chord_note_on(uint32_t note, int32_t gate, int32_t delay, uint32_t vel)
{
    int32_t hd = hu_take(2, &vel), lvl = 2300 + (int32_t)(vel > 127u ? 127u : vel) * 18;
    delay += hd;   /* (-7 dB .. 0, as the Felucca parts) */
    cj_voice_t *v;
    uint32_t i;
    EVLOG("chord", note, vel);
    if (CSND[csnd % NCSND].eng <= E_FM6) { fp_select(0, &CSND[csnd % NCSND]); fp_note(0, note, gate, delay, vel); return; }
    v = pick(cv, NCV);
    i = (uint32_t)(v - cv);
    v->type = (uint8_t)own_chord_type(); v->note = (uint8_t)note; v->grp = 0; v->age = ++ages;
    v->inc = note_inc(note); v->gate = gate; v->delay = delay;
    v->panl = (note & 1u) ? 32767 : 26000; v->panr = (note & 1u) ? 26000 : 32767;
    lvl = (((lvl * (vol_c >> 3)) >> 12) * (int32_t)CSND[csnd % NCSND].gain) >> 8;
    lvl = (lvl * (int32_t)GLV(0) * 37) >> 11;   /* (x 1.15: set by ear and by tools/balance.py) */
    if (v->type == VT_KEYS) {                   /* FM electric piano: 1:1, a bright start that mellows */
        v->ph = 0; v->ph2 = 0; v->inc2 = v->inc;
        v->k = 30000; v->k_end = 6000; v->kk = TAU_150MS; v->lvl = lvl * 5 / 4;
        v->env = 0; env_start(v, 12000, TAU_600MS, 9000, TAU_150MS);
    } else if (v->type == VT_PAD) {             /* two soft saws, a little apart, through two poles */
        v->ph = xrand(); v->ph2 = xrand(); v->inc2 = v->inc + (v->inc >> 9);
        v->fc = 2600; v->lvl = lvl * 7 / 4;
        v->env = 0; env_start(v, 120, TAU_2S, 26000, TAU_600MS);
    } else {                                    /* a string (Karplus-Strong), lit by a burst of soft noise */
        uint32_t k, len;
        int32_t s = 0;
        v->per = note_per(note) - 32768u;       /* (the averaging adds half a frame) */
        len = v->per >> 16;
        if (len + 2u >= KS_LEN) { v->per = (KS_LEN - 3u) << 16; len = KS_LEN - 3u; }
        for (k = 0; k < KS_LEN; k++) {
            s += (((int32_t)(xrand() >> 16) - 32768) - s) >> 1;
            ks_buf[i][k] = (int16_t)(k <= len + 1u ? s * 3 / 4 : 0);
        }
        v->ksw = len + 1u; v->last = 0; v->lvl = lvl * 3;
        v->env = 32767; env_start(v, 32767, 32767, 32767, TAU_80MS); v->st = ST_DEC;
    }
}
static void chord_release_all(int32_t hard)
{
    uint32_t i;
    fp_release(0, -1);
    for (i = 0; i < NCV; i++)
        if (cv[i].st != ST_OFF) { if (hard) cv[i].st = ST_OFF, cv[i].env = 0; else cv[i].gate = 0; }
}
static void lead_on(uint32_t note)
{
    cj_voice_t *v;
    if (LSND[lsnd % NLSND].eng <= E_FM6) { fp_select(2, &LSND[lsnd % NLSND]); fp_note(2, note, -1, 0, 100); return; }
    v = pick(mv, NMV);
    v->type = VT_LEAD; v->note = (uint8_t)note; v->grp = 1; v->age = ++ages;
    v->inc = note_inc(note); v->inc2 = v->inc << 1; v->gate = -1; v->delay = 0;
    v->k = 22000; v->k_end = 9000; v->kk = TAU_300MS; v->lvl = (((7000 * (vol_l >> 3)) >> 12) * (int32_t)LSND[lsnd % NLSND].gain) >> 8;
    v->panl = 32767; v->panr = 24000;
    if (v->env < 64) v->env = 0;
    env_start(v, 3000, TAU_1S, 20000, TAU_300MS);
}
static uint32_t riff_on(uint32_t note, int32_t gate, int32_t delay, uint32_t vel)   /* the groove's top line and the tune, on the melody's sound */
{
    cj_voice_t *v;
    vel = (vel * (uint32_t)(vol_r >> 7)) >> 8;
    EVLOG("tune", note, vel);
    vel = (vel * (GLV(4) + 24u)) >> 6;
    if (vel > 127u) vel = 127u;
    if (!vel) return 99u;
    delay += hu_take(3, &vel);
    if (LSND[lsnd % NLSND].eng <= E_FM6) { fp_select(2, &LSND[lsnd % NLSND]); return fp_note(2, note, gate, delay, vel); }
    v = pick(mv, NMV);
    v->type = VT_LEAD; v->note = (uint8_t)note; v->grp = 1; v->age = ++ages;
    v->inc = note_inc(note); v->inc2 = v->inc << 1; v->gate = gate; v->delay = delay;
    v->k = 22000; v->k_end = 9000; v->kk = TAU_300MS;
    v->lvl = (int32_t)((((7000 * (vol_l >> 3)) >> 12) * (int32_t)LSND[lsnd % NLSND].gain) >> 8) * (int32_t)vel / 110;
    v->panl = 32767; v->panr = 24000;
    if (v->env < 64) v->env = 0;
    env_start(v, 3000, TAU_1S, 20000, TAU_300MS);
    return 99u;
}
static uint8_t pad_held[5];
static void pad_off(void);
static uint32_t pad_n;
static void pad_play(const chord_t *c, int32_t gate)   /* the pad: the chord held low and wide, again only when it changes */
{
    uint32_t i, same = c->n == pad_n;
    if (PSND[psnd % NPSND].eng == OWN_OFF || !vol_p) { if (pad_n) { fp_release(3, -1); pad_n = 0; } return; }
    for (i = 0; same && i < c->n && i < 5u; i++) same = pad_held[i] == c->note[i];
    if (same) {                                 /* (the same chord: let it ring on) */
        for (i = 0; i < NVOICE; i++) if (fp[3].gate[i] > 0) fp[3].gate[i] = gate;
        return;
    }
    fp_select(3, &PSND[psnd % NPSND]);
    fp_release(3, -1);
    for (i = 0; i < c->n && i < 3u; i++) fp_note(3, c->note[i] < 55u ? c->note[i] + 12u : c->note[i] > 74u ? c->note[i] - 12u : c->note[i], gate, (int32_t)i * 64, 80);   /* (the pad's register: G3..D5) */
    for (i = 0; i < 5u; i++) pad_held[i] = i < c->n ? c->note[i] : 0;
    pad_n = c->n;
}
static void pad_off(void) { if (pad_n) { fp_release(3, -1); pad_n = 0; } }
static void lead_off(uint32_t note)
{
    uint32_t i;
    fp_release(2, (int32_t)note);
    for (i = 0; i < NMV; i++) if (mv[i].note == note && mv[i].gate) mv[i].gate = 0;
}
static void bass_on(uint32_t note, int32_t gate, uint32_t vel)
{
    cj_voice_t *v = &bv;
    int32_t hd;
    EVLOG("bass", note, vel);
    hd = hu_take(1, &vel);
    if (spk_on) note += 12u;                    /* SPEAKER bass+: the bass an octave up, where a small speaker can play it (110..208 Hz) */
    if (BSND[bsnd % NBSND].eng <= E_FM6) { fp_select(1, &BSND[bsnd % NBSND]); fp_note(1, note, gate, hd, vel); return; }
    v->type = VT_BASS; v->note = (uint8_t)note; v->inc = note_inc(note); v->inc2 = v->inc;
    v->gate = gate; v->delay = hd; v->k = 26000; v->k_end = 7000; v->kk = TAU_80MS; v->lvl = (((((11000 * (vol_b >> 3)) >> 12) * (int32_t)BSND[bsnd % NBSND].gain) >> 8) * (int32_t)(vel > 127u ? 127u : vel)) / 100;
    v->lvl = (v->lvl * (int32_t)GLV(1) * 58) >> 12;   /* (x 0.9) */
    v->panl = v->panr = 32767;
    env_start(v, 8000, TAU_300MS, 21000, TAU_40MS);
}

/* the chunk's envelope; returns the level now (Q15, with the voice's level) */
static int32_t env_chunk(cj_voice_t *v, uint32_t len)
{
    if (v->delay > 0) { v->delay -= (int32_t)len; return -1; }
    if (v->gate > 0) { v->gate -= (int32_t)len; if (v->gate <= 0) v->gate = 0; }
    if (!v->gate && v->st != ST_REL && v->st != ST_OFF) v->st = ST_REL;
    switch (v->st) {
    case ST_ATT: v->env += v->atk; if (v->env >= 32767) { v->env = 32767; v->st = ST_DEC; } break;
    case ST_DEC: v->env = v->sus + (((v->env - v->sus) * v->dk) >> 15); break;
    case ST_REL: v->env = (v->env * v->rk) >> 15; if (v->env < 24) { v->env = 0; v->st = ST_OFF; } break;
    }
    v->k = v->k_end + (((v->k - v->k_end) * v->kk) >> 15);
    return (v->env * v->lvl) >> 15;
}

static void render_voice(cj_voice_t *v, uint32_t idx, int32_t *out, uint32_t len, int32_t *snd)
{
    int32_t a0 = (v->env * v->lvl) >> 15, a1 = env_chunk(v, len), da, a, s, l, r;
    uint32_t i, ph = v->ph, ph2 = v->ph2;
    if (a1 < 0) return;                         /* (not started: strum) */
    da = (a1 - a0) / (int32_t)len;
    a = a0;
    switch (v->type) {
    case VT_KEYS: case VT_LEAD: case VT_BASS: {
        int32_t k = v->k >> 1;                  /* depth: k * 2 / 32768 cycles of 2 pi */
        for (i = 0; i < len; i++) {
            ph += v->inc; ph2 += v->inc2;
            s = SN(ph + (uint32_t)(SN(ph2) * k));
            if (v->type == VT_BASS) s = s + (s >> 1) - ((((s * s) >> 15) * s) >> 16);   /* (a little warmth) */
            s = (s * a) >> 15;
            out[2u * i] += (s * v->panl) >> 15;
            out[2u * i + 1u] += (s * v->panr) >> 15;
            if (snd && v->type != VT_BASS) snd[i] += s >> 2;
            a += da;
        }
        break;
    }
    case VT_PAD: {
        int32_t lp = v->lp, lp2 = v->lp2, fc = v->fc;
        for (i = 0; i < len; i++) {
            ph += v->inc; ph2 += v->inc2;
            s = ((int32_t)(ph >> 17) + (int32_t)(ph2 >> 17)) - 32768;
            lp += ((s - lp) * fc) >> 15;
            lp2 += ((lp - lp2) * fc) >> 15;
            s = (lp2 * a) >> 15;
            out[2u * i] += (s * v->panl) >> 15;
            out[2u * i + 1u] += (s * v->panr) >> 15;
            if (snd) snd[i] += s >> 1;
            a += da;
        }
        v->lp = lp; v->lp2 = lp2;
        break;
    }
    case VT_PLUCK: {
        int16_t *b = ks_buf[idx];
        uint32_t w = v->ksw, pi = v->per >> 16, fr = (v->per >> 1) & 0x7FFFu;
        int32_t last = v->last, damp = v->st == ST_REL ? 31000 : 32700;
        for (i = 0; i < len; i++) {
            uint32_t r0 = (w - pi) & (KS_LEN - 1u), r1 = (r0 - 1u) & (KS_LEN - 1u);
            int32_t y = b[r0] + (((b[r1] - b[r0]) * (int32_t)fr) >> 15);
            int32_t nw = (((y + last) >> 1) * damp) >> 15;
            last = y;
            b[w] = (int16_t)nw;
            w = (w + 1u) & (KS_LEN - 1u);
            s = (y * a) >> 15;
            out[2u * i] += (s * v->panl) >> 15;
            out[2u * i + 1u] += (s * v->panr) >> 15;
            if (snd) snd[i] += s >> 2;
            a += da;
        }
        v->ksw = w; v->last = last;
        if (v->st == ST_DEC) v->env = 32767;    /* (the string decays by itself; the envelope only ends it) */
        break;
    }
    }
    v->ph = ph; v->ph2 = ph2;
    (void)l; (void)r;
}

/* one CTL block (32 frames) of everything but the effects: our voices in two chunks of 16, the Felucca parts, the
 * drums, the click; sends at send[p..], rsend[p..] */
static uint32_t click_left, click_ph, click_inc, click_wait;
static void render_block(int32_t *out, uint32_t p)
{
    static int32_t b[CTL], y[CTL], mb[CTL];
    uint32_t i, h, pi, l;
    for (h = 0; h < 2u; h++) {
        int32_t *o = out + 2u * CH * h, *sd = send + p + CH * h;
        for (i = 0; i < NCV; i++) if (cv[i].st != ST_OFF) render_voice(&cv[i], i, o, CH, sd);
        for (i = 0; i < NMV; i++) if (mv[i].st != ST_OFF) render_voice(&mv[i], 0, o, CH, sd);
        if (bv.st != ST_OFF) render_voice(&bv, 0, o, CH, 0);
    }
    if (bend_to - bend_now < 3 && bend_now - bend_to < 3) bend_now = bend_to; else bend_now += (bend_to - bend_now) / 3;       /* the melody's pitch now: the bend (smoothed), the slide dying away, the vibrato */
    if (slide_now > -3 && slide_now < 3) slide_now = 0; else slide_now -= slide_now / 3;
    vib_ph += 25711616u;                        /* 5.5 Hz at a block of 32 frames */
    lead_off16 = bend_now + slide_now + (((int32_t)SN(vib_ph) * vib_depth) >> 15);
    for (i = 0; i < NMV; i++) if (mv[i].st != ST_OFF && mv[i].type == VT_LEAD) { mv[i].inc = note_inc(mv[i].note); mv[i].inc += (uint32_t)((int32_t)(mv[i].inc >> 14) * lead_off16 * 59); mv[i].inc2 = mv[i].inc << 1; }
    for (pi = 0; pi < NPART; pi++) {            /* the parts: chords and pad in the middle, the melody a little left */
        int32_t vol = pi == 0u ? vol_c : pi == 1u ? vol_b : pi == 2u ? vol_l : pi == 4u ? (vol_c * (vol_r >> 7)) >> 8 : vol_p, g;   /* (the answers: on the chords' fader and the tune's) */
        for (i = 0; i < CTL; i++) b[i] = 0;
        if (!fp_render(pi, b)) continue;
        g = (fp[pi].gain * vol) >> 15;
        if (pi != 2u) g = (g * (int32_t)GLV(pi == 0u || pi == 4u ? 0u : pi == 1u ? 1u : 2u)) >> 6;
        if (pi == 0u) g = (g * 37) >> 5;        /* the chords x 1.15, the bass x 0.9: set by ear and by tools/balance.py */
        else if (pi == 1u) g = (g * 58) >> 6;
        if (!CJ_GROOVE[groove % CJ_NGROOVE].evn[CL_DRUMS]) g += (g * 3) >> 2;   /* (a band without a drummer plays up: the quiet genres) */
        for (i = 0; i < CTL; i++) {
            int32_t x = ((b[i] >> 2) * g) >> 8;
            if (pi == 2u) { out[2u * i] += x; out[2u * i + 1u] += (x * 27000) >> 15; send[p + i] += x >> 1; rsend[p + i] += x >> 1; }
            else if (pi == 0u) { out[2u * i] += x; out[2u * i + 1u] += x; send[p + i] += x >> 2; rsend[p + i] += x >> 1; }
            else if (pi == 4u) { out[2u * i] += (x * 26000) >> 15; out[2u * i + 1u] += x; send[p + i] += x >> 2; rsend[p + i] += x >> 1; }   /* (a little right, across from the melody) */
            else if (pi == 3u) { out[2u * i] += x; out[2u * i + 1u] += x; send[p + i] += x >> 3; rsend[p + i] += x; }
            else { out[2u * i] += x; out[2u * i + 1u] += x; rsend[p + i] += x >> 4; }
        }
    }
    for (l = 0; l < NDL; l++) {                 /* Felucca's drums: each lane at its place, the snare and clap into the room */
        static const int16_t PL[NDL] = {32767, 32767, 29000, 25000, 25000, 32767, 32767, 26000, 32767, 24000, 32767, 32767, 27000};
        static const int16_t PR[NDL] = {32767, 32767, 32767, 32767, 32767, 27000, 28000, 32767, 28000, 32767, 25000, 23000, 32767};
        int32_t dg = ((vol_d >> 1) * (int32_t)GLV(3)) >> 6;
        const dv_coef_t *c;
        { uint32_t q; for (q = 0; q < 2u; q++) if (dpend[l][q].wait > 0) { dpend[l][q].wait -= (int32_t)CTL; if (dpend[l][q].wait <= 0) drum_fire(l, dpend[l][q].vel, dpend[l][q].semi); } }
        c = &dl[l].c[dl[l].cur];
        if (ks[l].live) {                       /* a sampled voice */
            const cj_kitv_t *kv = &CJ_KITV[l];
            const uint8_t *d = &CJ_KIT_PCM[kv->at];
            for (i = 0; i < CTL; i++) {
                uint32_t q = ks[l].pos >> 16;
                int32_t a, b2, sv;
                if (q + 1u >= kv->n || !ks[l].live) { ks[l].live = 0; y[i] = 0; continue; }
                a = CJ_MULAW[d[q]]; b2 = CJ_MULAW[d[q + 1u]];
                sv = (a + (((b2 - a) * (int32_t)(ks[l].pos & 0xFFFFu)) >> 16)) * (int32_t)kv->gain >> 8;
                if (ks[l].fade) { sv = sv * (int32_t)ks[l].fade >> 8; if (!--ks[l].fade) ks[l].live = 0; }
                y[i] = sv * KS_SCALE;
                ks[l].pos += ks[l].inc;
            }
        } else {
            if (!dl[l].v.live && !dl[l].v.trig) continue;
            if (dv_uses_metal(c->type)) dv_metal_run(&dl[l].mb, mb, CTL);
            dv_run(c, &dl[l].v, mb, y, CTL);
        }
#ifdef DINGHY_HOST
        if (getenv("CJ_KIT_CAL")) { static int32_t pk[NDL]; for (i = 0; i < CTL; i++) { int32_t v_ = y[i] < 0 ? -y[i] : y[i]; if (v_ > pk[l]) { pk[l] = v_; printf("KITCAL lane %u peak %d vel %u %s\n", l, pk[l], dl[l].g, ks[l].live ? "sample" : "synth"); } } }
#endif
        for (i = 0; i < CTL; i++) {
            int32_t x = (((y[i] * dg) >> 14) * (int32_t)dl[l].g) >> 7;
            out[2u * i] += (x * PL[l]) >> 15; out[2u * i + 1u] += (x * PR[l]) >> 15;
            if (l == 1u || l == 2u || l == 5u || l == 10u) rsend[p + i] += x >> 2;
        }
    }
    for (i = 0; i < CTL && click_left; i++) {   /* the click on the beat (GLOBAL: CLICK) */
        int32_t s;
        if (click_wait) { click_wait--; continue; }
        click_ph += click_inc;
        s = ((int32_t)SN(click_ph) * (int32_t)click_left) / 1400;
        out[2u * i] += s; out[2u * i + 1u] += s;
        click_left--;
    }
}

/* Felucca's ROOM (fx.c rev_room: 4 damped combs + 2 allpasses, Freeverb-like), one tank; the right side the same 11 ms
 * later, for width at half the cost */
#define REV_W 487u
static int16_t rev_w[REV_W];
static uint32_t rev_wi;
static void reverb(int32_t *out, uint32_t n)
{
    uint32_t i, k;
    int32_t size = rev_size, damp = 32767 - 64 * 200;
    for (i = 0; i < n; i++) {
        int32_t a = 0, in = mulq15(rsend[i], 2580), r;
        int16_t *c = rev_comb[0];
        for (k = 0; k < 4u; k++) {
            int32_t o = c[rv[0].comb_i[k]];
            rv[0].comb_lp[k] = o + mulq15(rv[0].comb_lp[k] - o, 32767 - damp);
            c[rv[0].comb_i[k]] = (int16_t)clamp(in + mulq15(rv[0].comb_lp[k], size), -32768, 32767);
            if (++rv[0].comb_i[k] >= REV_COMB[0][k]) rv[0].comb_i[k] = 0;
            a += o;
            c += REV_COMB[0][k];
        }
        c = rev_ap[0];
        for (k = 0; k < 2u; k++) {
            int32_t o = c[rv[0].ap_i[k]], v = a + (o >> 1);
            c[rv[0].ap_i[k]] = (int16_t)clamp(v, -32768, 32767);
            a = o - a;
            if (++rv[0].ap_i[k] >= REV_AP[0][k]) rv[0].ap_i[k] = 0;
            c += REV_AP[0][k];
        }
        r = rev_w[rev_wi];
        rev_w[rev_wi] = (int16_t)clamp(a, -32768, 32767);
        if (++rev_wi >= REV_W) rev_wi = 0;
        out[2u * i] += (a * rev_ret) >> 15;
        out[2u * i + 1u] += (r * rev_ret) >> 15;
    }
}

/* the delay: ping-pong, darkened, at the tempo's 1/8, dotted 1/8 or 1/4 (dly_fr) */
/* tone: a low shelf (~150 Hz, one pole) boosted, a high shelf (above ~5 kHz) cut; then squash: a peak compressor per
 * 32-frame block, 6:1 above the threshold, attack ~1.5 ms, release ~190 ms, ramped across the block, with make-up */
static int32_t eq_l1[2], eq_l2[2], eq_dc[2], cmp_env, cmp_g = 32767;
/* SPEAKER bass+ (MASTER page), for the FM-1's own small speaker, which plays next to nothing under ~200 Hz:
 *   - the band's bass plays an octave up (bass_on: 110..208 Hz instead of 55..104);
 *   - what is under ~110 Hz goes (6 dB an octave: it only costs headroom there);
 *   - the band 120..350 Hz, where the speaker begins, comes up (about +9 dB at its middle);
 *   - Felucca's BASS+ harmonics (fx.c spk_bass): the bass below ~150 Hz (4 poles) clipped at its own envelope (a
 *     level-following trapezoid: odd harmonics), band-passed ~220 Hz..1 kHz and added, so the kick's sub is heard too.
 * Flat (headphones, a line out) leaves all of this out. Measured through a model of a small speaker: tools/balance.py */
static int32_t sb_lp[4], sb_env, sb_h1, sb_h2, sb_hl, lc_s[4], lc_e[4];
static int32_t spk_bass(int32_t m)
{
    int32_t a, t, u;
    sb_lp[0] += ((m - sb_lp[0]) * 692) >> 15;
    sb_lp[1] += ((sb_lp[0] - sb_lp[1]) * 692) >> 15;
    sb_lp[2] += ((sb_lp[1] - sb_lp[2]) * 692) >> 15;
    sb_lp[3] += ((sb_lp[2] - sb_lp[3]) * 692) >> 15;
    a = sb_lp[3] < 0 ? -sb_lp[3] : sb_lp[3];
    if (a > sb_env) sb_env += (a - sb_env) >> 2;
    else if (sb_env > 0) sb_env -= (sb_env >> 11) + 1;
    t = sb_lp[3] * 8;
    t = t < -sb_env ? -sb_env : t > sb_env ? sb_env : t;
    sb_h1 += (t - sb_h1) >> 5;
    u = t - sb_h1;
    sb_h2 += (u - sb_h2) >> 5;
    u -= sb_h2;
    sb_hl += (u - sb_hl) >> 3;
    return sb_hl * 3;                           /* (Felucca: x 1.5 before its limiter; here the bus compressor follows) */
}
static int32_t sp_b1[2], sp_b2[2];
static int32_t lowcut1(int32_t x, int32_t *lc, int32_t *err)   /* x minus its one-pole low-pass, ~110 Hz (the remainder kept: no offset) */
{
    int32_t e = x - *lc + *err, d = e >> 6;
    *err = e - d * 64;
    *lc += d;
    return x - *lc;
}
static void master(int32_t *out, uint32_t n)
{
    uint32_t i, ch, p;
    int32_t lo = eq_lo, hi = eq_hi;
    for (i = 0; i < n; i++)
        for (ch = 0; ch < 2u; ch++) {
            int32_t x = out[2u * i + ch] - (eq_dc[ch] >> 12);
            eq_dc[ch] += x;                             /* (a DC blocker, ~2 Hz: the shifts' rounding leans negative) */
            eq_l1[ch] += ((x - eq_l1[ch]) * 692) >> 15;      /* 150 Hz */
            eq_l2[ch] += ((x - eq_l2[ch]) * 15500) >> 15;    /* 4.5 kHz */
            out[2u * i + ch] = x + (((eq_l1[ch] >> 2) * (lo >> 2)) >> 11) - ((((x - eq_l2[ch]) >> 2) * (hi >> 2)) >> 11);
        }
    if (spk_on)
        for (i = 0; i < n; i++) {
            int32_t b = spk_bass((out[2u * i] + out[2u * i + 1u]) >> 1), l, r;
            l = lowcut1(out[2u * i], &lc_s[0], &lc_e[0]);
            r = lowcut1(out[2u * i + 1u], &lc_s[2], &lc_e[2]);
            sp_b1[0] += ((l - sp_b1[0]) * 555) >> 15; sp_b2[0] += ((l - sp_b2[0]) * 1593) >> 15;   /* 120 Hz, 350 Hz: the band between, where the speaker begins */
            sp_b1[1] += ((r - sp_b1[1]) * 555) >> 15; sp_b2[1] += ((r - sp_b2[1]) * 1593) >> 15;
            out[2u * i] = l + (sp_b2[0] - sp_b1[0]) * 3 + b; out[2u * i + 1u] = r + (sp_b2[1] - sp_b1[1]) * 3 + b;
        }
    for (p = 0; p < n; p += CTL) {
        int32_t pk = 0, target = 32767, g0 = cmp_g, dg, thr = cmp_thr;
        for (i = p; i < p + CTL; i++) {
            int32_t a = out[2u * i] < 0 ? -out[2u * i] : out[2u * i], b = out[2u * i + 1u] < 0 ? -out[2u * i + 1u] : out[2u * i + 1u];
            if (a > pk) pk = a;
            if (b > pk) pk = b;
        }
        if (pk > cmp_env) cmp_env += (pk - cmp_env) >> 1;
        else cmp_env -= (cmp_env - pk) >> 8;   /* (release ~190 ms: it holds across the beats, the glue) */
        if (thr < 40000 && cmp_env > thr) {
            int32_t comp = thr + (cmp_env - thr) / 6, e = cmp_env >> 4;   /* 6:1 */
            if (e > 0) target = ((comp >> 4) << 15) / e;
            if (target > 32767) target = 32767;
        }
        if (thr < 40000) target = (target * (cmp_mk >> 1)) >> 13;   /* make-up (Q14): up to ~2x */
        dg = (target - g0) / (int32_t)CTL;
        for (i = p; i < p + CTL; i++, g0 += dg) {
            out[2u * i] = ((out[2u * i] >> 1) * (g0 >> 1)) >> 13;
            out[2u * i + 1u] = ((out[2u * i + 1u] >> 1) * (g0 >> 1)) >> 13;
        }
        cmp_g = target;
    }
}

static void delay(int32_t *out, uint32_t n)
{
    uint32_t i, d = dly_fr < DL_LEN - 1u ? dly_fr : DL_LEN - 1u;
    for (i = 0; i < n; i++) {
        uint32_t r = dlp >= d ? dlp - d : dlp + DL_LEN - d;
        int32_t yl = dlL[r], yr = dlR[r], wl, wr;
        dl_lpL += (yr - dl_lpL) >> 2; dl_lpR += (yl - dl_lpR) >> 2;
        wl = send[i] + ((dl_lpL * 12500) >> 15); wr = (send[i] >> 2) + ((dl_lpR * 12500) >> 15);
        dlL[dlp] = (int16_t)clamp(wl, -32767, 32767);
        dlR[dlp] = (int16_t)clamp(wr, -32767, 32767);
        if (++dlp >= DL_LEN) dlp = 0;
        out[2u * i] += (yl * dly_ret) >> 15;
        out[2u * i + 1u] += (yr * dly_ret) >> 15;
    }
}

/* ---- the band's patterns. Chords: 16 steps, tone | length << 4 (length 0 = 16): tone 0..12 a note of the chord
 * upwards, 13 the chord strummed down, 14 up, 15 the chord at once. The last one, "groove", is the comping of the
 * groove playing (Chord Jam's own, 2 bars) */
#define NCPAT 6u
static const char *const CPAT_NAME[NCPAT] = {"held", "strum", "arp up", "arp wave", "broken", "groove"};
static const uint8_t CPAT[5][16] = {
    {0x0F, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {0x4D, 0, 0, 0, 0x2D, 0, 0x4E, 0, 0, 0, 0x2E, 0, 0x2D, 0, 0x2E, 0},
    {0x30, 0, 0x31, 0, 0x32, 0, 0x33, 0, 0x30, 0, 0x31, 0, 0x32, 0, 0x33, 0},
    {0x20, 0x21, 0x22, 0x23, 0x24, 0x23, 0x22, 0x21, 0x20, 0x21, 0x22, 0x23, 0x24, 0x23, 0x22, 0x21},
    {0x30, 0, 0x32, 0, 0x31, 0, 0x32, 0, 0x30, 0, 0x32, 0, 0x31, 0, 0x32, 0},
};
/* Bass: tone (1 root 2 fifth 3 octave 4 third 5 seventh 6 a half step into the next chord 7 the second) | velocity << 3
 * (1..7) | length << 6 (16ths); the last one, "groove", is the bass of the groove playing (Chord Jam's, 2 bars) */
#define NBPAT 4u
#define B_(t, v, l) ((t) | (v) << 3 | (l) << 6)
static const char *const BPAT_NAME[NBPAT] = {"root", "root 5th", "walk", "groove"};
static const uint16_t BPAT[3][16] = {
    {B_(1, 6, 7), 0, 0, 0, 0, 0, 0, 0, B_(1, 5, 6), 0, 0, 0, 0, 0, B_(1, 4, 1), 0},
    {B_(1, 6, 5), 0, 0, 0, 0, 0, B_(2, 4, 1), 0, B_(3, 5, 5), 0, 0, 0, 0, 0, B_(2, 4, 1), 0},
    {B_(1, 6, 3), 0, 0, 0, B_(4, 5, 3), 0, 0, 0, B_(2, 5, 3), 0, 0, 0, B_(6, 5, 3), 0, 0, 0},
};

static uint32_t frames_per_step(void) { uint32_t t = clk_tempo; return 661500u / (t < 40u ? 40u : t); }
static uint32_t jitter(uint32_t span) { return hum ? (xrand() >> 16) % (1u + span * hum / 127u) : 0u; }   /* (humanize) */

/* a hit of the groove's comping: the chord tones it names (Chord Jam's voicings: shells, the third and the fifth ...),
 * placed from `lo` up, slightly rolled; none named: the whole chord. A single tone is a line: it does not stop the rest */
static const uint8_t TONE_IV[8] = {0, 1, 2, 3, 12, 14, 9, 5};   /* root, third, fifth, seventh (of the chord), octave, ninth, sixth, fourth */
static uint32_t tone_iv(const chord_t *c, uint32_t t)
{
    return t == 1u ? c->third : t == 2u ? c->fifth : t == 3u ? c->sev : t == 5u ? 12u + c->second : t == 6u ? c->sixth : t == 7u ? c->fourth : TONE_IV[t];
}
/* the comping player's hand: a guitar is strummed, low to high on the beat and back up off it, the up stroke
 * quicker and lighter; other chords land a hair apart. (The band's strokes only: your own chords from the keys sound
 * as you play them.) */
static const uint8_t CKIND[NCSND] = {2, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 3, 3, 0, 0, 0, 0, 2, 2, 3, 1, 0, 0, 3, 2, 1, 1, 1, 0};   /* 1 a guitar, 2 keys, 3 mallets and bells */
static void stroke_play(uint8_t *nt, uint32_t n, int32_t gate, uint32_t vel, uint32_t bass)   /* nt: the stroke's notes, rising */
{
    uint32_t up = now_tk % 24u != 0u, i;
    (void)bass;
    if (!hu_band || !hum || n < 2u || CKIND[csnd % NCSND] != 1u) {
        for (i = 0; i < n; i++) chord_note_on(nt[i], gate, (int32_t)(i * 45u), vel);
        return;
    }
    for (i = 0; i < n; i++) {
        uint32_t v = up ? vel * 4u / 5u : vel;
        chord_note_on(nt[up ? n - 1u - i : i], gate, (int32_t)(i * (up ? 130u : 200u) * (64u + hum) / 128u), v ? v : 1u);
    }
}
static void play_chord_now(const chord_t *c, int32_t gate, uint32_t strum, uint32_t vel)
{
    uint32_t i;
    chord_release_all(0);
    if (!strum) { uint8_t nt[6]; for (i = 0; i < c->n && i < 6u; i++) nt[i] = c->note[i]; stroke_play(nt, i, gate, vel, c->bass); return; }
    for (i = 0; i < c->n; i++) {
        uint32_t k = strum == 2u ? c->n - 1u - i : i;
        chord_note_on(c->note[k], gate, (int32_t)(i * (strum == 2u ? 350u : 520u)), vel);
    }
}
static void comp_hit(const chord_t *c, uint32_t mask, uint32_t vel, int32_t gate, uint32_t lo)
{
    uint32_t t, k = 0, root = c->bass % 12u, a, b;
    uint8_t nt[8];
    if (!mask) { play_chord_now(c, gate, 0, vel); return; }
    if (mask & (mask - 1u)) chord_release_all(0);
    for (t = 0; t < 8u; t++)
        if (mask >> t & 1u) nt[k++] = (uint8_t)(lo + (root + tone_iv(c, t) + 12u - lo % 12u) % 12u + (t == 4u || t == 5u ? 12u : 0u));
    for (a = 1; a < k; a++) { uint8_t v = nt[a]; for (b = a; b > 0u && nt[b - 1u] > v; b--) nt[b] = nt[b - 1u]; nt[b] = v; }
    stroke_play(nt, k > 6u ? 6u : k, gate, vel, c->bass);
}

/* ---- the band's player. The groove's lanes are Chord Jam's own events on the clock's ticks (cj_jam.h); a section
 * plays them in a role (who plays, how loud, what is left out), shaped by the phrase's dynamics, with a fill and the
 * bass walking into the next section, and a tune of its own over the chords */
static uint32_t sec_t0, fill_now, bass_fill, pad_end, mel_n, mel_cur, mel_quiet, now_tk;
static struct { uint8_t t, len, note, vel; } mel[6];   /* the tune's notes in this bar: 16th, 16ths long */
static const chord_t *nx_ch = &slot_ch[0];
static chord_t live_pend;                       /* a chord key pressed ahead: it takes over at the bar (KEYS: change on the bar) */
static uint32_t live_pend_f;                    /* 1 on, 2 off, at the next bar */
/* who plays in a role (a bit per lane: drums perc bass comp pad top) and how loud (Q7) */
static const uint8_t ROLE_LANES[R_N] = {0x19, 0x3D, 0x3F, 0x3F, 0x3D, 0x1E};
static const uint8_t ROLE_GAIN[R_N] = {105, 128, 112, 140, 116, 100};
/* fills: (tick in the bar, lane, velocity) ..., 255; and the tick they start at (the pattern's snare, hats and toms
 * make room from there; 5 the machine's roll takes the kick too, 6 the beat stops) */
static const uint8_t FILLS[8][37] = {
    {255},
    {72, 1, 70, 78, 1, 82, 84, 1, 96, 90, 1, 110, 255},
    {48, 1, 84, 60, 1, 76, 72, 1, 88, 78, 1, 80, 84, 5, 96, 90, 5, 108, 255},
    {48, 1, 80, 54, 1, 70, 60, 5, 84, 66, 5, 78, 72, 5, 92, 78, 5, 86, 84, 1, 104, 90, 1, 114, 255},
    {72, 1, 84, 80, 1, 92, 88, 5, 104, 255},
    {48, 1, 50, 54, 1, 56, 60, 1, 62, 66, 1, 68, 72, 1, 76, 75, 1, 80, 78, 1, 86, 81, 1, 92, 84, 1, 98, 87, 1, 104, 90, 1, 110, 93, 1, 118, 255},
    {255},
    {84, 4, 78, 90, 1, 64, 255},
};
static const uint8_t FILL_FROM[8] = {96, 72, 48, 48, 72, 48, 48, 84};
static void sec_take(const sect_t *s)
{
    sec = *s;
    groove = sec.groove; csnd = sec.csnd; bsnd = sec.bsnd; psnd = sec.psnd; lsnd = sec.lsnd; kit = sec.kit;
    drums_kit(kit);
    ui_role = sec.role;
}
static uint32_t scale_step(uint32_t n, int32_t d)   /* n, d steps along the section's scale */
{
    const uint8_t *S = MODE_STEPS[sec.mode & 3u];
    int32_t rel = (int32_t)n - (int32_t)sec.key, oct = rel / 12, r = rel % 12, i;
    for (i = 6; i > 0 && (int32_t)S[i] > r; i--) {}
    i += d;
    while (i < 0) { i += 7; oct--; }
    while (i > 6) { i -= 7; oct++; }
    return (uint32_t)((int32_t)sec.key + oct * 12 + (int32_t)S[i]);
}
static uint32_t chord_snap(const chord_t *c, uint32_t n)   /* the chord's root, third or fifth nearest n */
{
    uint32_t root = c->bass % 12u, k, best = n, bd = 99u;
    for (k = 0; k < 3u; k++) {
        uint32_t pc = (root + (k == 0u ? 0u : k == 1u ? c->third : c->fifth)) % 12u, dn = (n + 120u - pc) % 12u, up = (12u - dn) % 12u;
        if (dn < bd) { bd = dn; best = n - dn; }
        if (up < bd) { bd = up; best = n + up; }
    }
    return best;
}
/* the tune, a bar at a time: a rhythm cell and a contour from the section's seed (the same seed, the same motif);
 * bars 1 and 3 of four are the motif, bar 2 an answer, bar 4 a close; the strong notes land on the chord, the others
 * walk the scale. It sings in the chorus and the break, and in some verses and lifts. */
static const uint8_t MCELL[8][11] = {           /* n, then (16th, 16ths long) ... */
    {4, 0, 6, 6, 2, 8, 4, 12, 4}, {3, 0, 4, 4, 4, 8, 8}, {5, 2, 2, 4, 4, 8, 2, 10, 2, 12, 4}, {3, 0, 8, 8, 4, 12, 4},
    {5, 0, 2, 2, 2, 4, 4, 10, 2, 12, 4}, {2, 8, 4, 12, 4}, {2, 0, 12, 12, 4}, {2, 0, 4, 4, 10},
};
static const int8_t MDELTA[8] = {-3, -2, -1, -1, 1, 1, 2, 3};
static void mel_make(uint32_t bar, const chord_t *c)
{
    uint32_t h = sec.seed, role = sec.role, b = bar & 3u, cell, n, i, lo, hh;
    mel_n = 0;
    if (sec.tune < 2u || !vol_r || now_tk < mel_quiet) return;
    if (!(role == R_CHORUS || role == R_BREAK || (role == R_VERSE && (h >> 20 & 1u)) || (role == R_PRE && (h >> 21 & 1u)))) return;
    if (role == R_BREAK) cell = (b & 1u) ? 5u : 6u;
    else if (b == 0u || b == 2u) cell = h % 6u;
    else if (b == 1u) { cell = (h >> 3) % 6u; if (cell == h % 6u) cell = (cell + 3u) % 6u; }
    else cell = (h >> 6 & 1u) ? 7u : 6u;
    n = MCELL[cell][0];
    lo = CJ_GROOVE[groove % CJ_NGROOVE].lo[1];
    lo = lo < 62u ? 62u : lo > 74u ? 74u : lo;
    if (!mel_cur) mel_cur = chord_snap(c, lo + 7u);
    hh = (h ^ (b == 1u ? 0x9E3779B9u : b == 3u ? 0x7F4A7C15u : 0u)) * 2654435761u;
    for (i = 0; i < n && i < 6u; i++) {
        uint32_t t = MCELL[cell][1u + 2u * i], len = MCELL[cell][2u + 2u * i], nt;
        nt = scale_step(mel_cur, MDELTA[(hh >> (8u + 3u * i)) & 7u]);
        if ((t & 7u) == 0u || len >= 8u || i + 1u == n) nt = chord_snap(c, nt);
        else {                                  /* a passing note a half step from a chord tone the key does not have takes the chord's */
            uint32_t k, root = c->bass % 12u;
            for (k = 0; k < 7u; k++) {
                uint32_t iv = k == 0u ? 0u : k == 1u ? c->third : k == 2u ? c->fifth : k == 3u ? c->sev : k == 4u ? c->second : k == 5u ? c->sixth : c->fourth, pc = (root + iv) % 12u, d = (nt + 120u - pc) % 12u;
                if (k && !iv) continue;
                if ((d == 1u || d == 11u) && scale_step(60u + pc, 0) % 12u != pc) { nt = d == 1u ? nt - 1u : nt + 1u; break; }
            }
        }
        while (nt > lo + 17u) nt -= 12u;
        while (nt + 3u < lo) nt += 12u;
        mel[mel_n].t = (uint8_t)t; mel[mel_n].len = (uint8_t)len; mel[mel_n].note = (uint8_t)nt;
        mel[mel_n].vel = (uint8_t)(76u + (t == 0u ? 12u : 0u) + ((hh >> (2u * i)) & 7u));
        mel_n++; mel_cur = nt;
    }
}
static void bar_start(uint32_t tk)
{
    uint32_t L = loop_len ? loop_len : 1u, i, total;
    if (live_pend_f == 1u) { live_ch = live_pend; live_on = 1; ui_live = 1; }
    else if (live_pend_f == 2u) { live_on = 0; ui_live = 0; }
    live_pend_f = 0;
    if (tk == 0u) { sec_take(&start_sec); bar_in_isle = 0; sec_t0 = 0; pad_end = 0; mel_cur = 0; mel_quiet = 0; }
    total = L * (sec.rounds ? sec.rounds : 1u);
    if (pend_flag >= 2u || (pend_flag == 1u && bar_in_isle >= total)) {
        uint32_t keep = pend_flag == 3u, crash = pend_flag == 1u && (pend_sec.fill & 0x80u);
        for (i = 0; i < 8u; i++) slot_ch[i] = pend_ch[i];
        loop_len = L = pend_len ? pend_len : 1u;
        sec_take(&pend_sec);
        if (keep) bar_in_isle %= L; else { bar_in_isle = 0; sec_t0 = tk; mel_cur = 0; }
        pend_flag = 0; ui_isle++;
        total = L * (sec.rounds ? sec.rounds : 1u);
        if (crash && (mutes & 4u)) drum(8, 100);
    }
    cur_slot = bar_in_isle % L;
    i = bar_in_isle + 1u == total && pend_flag == 1u;   /* the section's last bar, and the next one is known */
    fill_now = i ? (pend_sec.fill & 15u) : 0u;
    bass_fill = i && (pend_sec.fill & 0x40u);
    nx_ch = i ? &pend_ch[0] : &slot_ch[(cur_slot + 1u) % L];
    mel_make((tk - sec_t0) / 96u, live_on ? &live_ch : &slot_ch[cur_slot]);
    if (bar_in_isle % L == 0u) { EVLOG("pass", 0, bar_in_isle / L); }
    bar_in_isle++;
    ui_slot = cur_slot;
}
/* ---- your own patterns (the pattern pages): 4 bars of 16ths for the drums, the bass and the chords; one that is on
 * plays in place of the groove's lane, in every section */
typedef struct {
    uint8_t magic, on;                          /* on: bit 0 drums, 1 bass, 2 chords */
    uint8_t b[64][2], c[64][2];                 /* bass: tone (1 root 2 fifth 3 octave 4 third 5 seventh 6 into the next chord ...) | level << 4, 16ths long; chords: voicing | level << 4, 16ths long */
    uint32_t d[64];                             /* drums: 2 bits a kit lane (0 off, 1 soft, 2 medium, 3 loud) */
} upat_t;
static upat_t upat;
static const uint8_t UVEL[4] = {0, 46, 80, 112};
static const uint8_t UVOICE[9] = {0, 0, 0x0B, 0x05, 0x06, 0x01, 0x02, 0x04, 0x10};   /* voicing -> chord tones: (off) full shell power top, then single notes: root third fifth octave */
/* the feel dials, per instrument (0 drums, 1 bass, 2 chords; 64: as written): soft .. loud leaves space or fills in,
 * simple .. busy straightens out or adds ghost notes, pushes, pickups and approach notes */
static volatile uint8_t feel_e[3] = {64, 64, 64}, feel_c[3] = {64, 64, 64};
static uint32_t fhash(uint32_t a, uint32_t b)   /* 0..127, the same for the same place in the same section */
{
    uint32_t h = (a * 2654435761u) ^ (b * 40503u) ^ sec.seed;
    h ^= h >> 15; h *= 0x2C1B3C6Du; h ^= h >> 12;
    return h & 127u;
}
static struct { uint32_t at; uint8_t kind, a, vel, len; } addq[8];   /* notes the dials add, a little later: 1 a drum, 2 a bass note, 3 a chord hit */
static void add_later(uint32_t at, uint32_t kind, uint32_t a, uint32_t vel, uint32_t len)
{
    uint32_t i;
    for (i = 0; i < 8u; i++)
        if (!addq[i].kind) { addq[i].at = at; addq[i].kind = (uint8_t)kind; addq[i].a = (uint8_t)a; addq[i].vel = (uint8_t)(vel > 127u ? 127u : vel < 1u ? 1u : vel); addq[i].len = (uint8_t)len; return; }
}
static uint32_t vel_feel(uint32_t vel, uint32_t inst, uint32_t w)   /* soft .. loud: x 0.62 .. 1.38 (w: the weight, Q7) */
{
    int32_t e = (int32_t)feel_e[inst] - 64, v = (int32_t)vel * (128 + e * 97 * (int32_t)w / 16384) / 128;
    return (uint32_t)(v < 1 ? 1 : v > 127 ? 127 : v);
}
/* what is written at a place (ticks from the section's start): a drum of `mask` (a bit per kit lane): its velocity, or 0 */
static uint32_t drum_at(uint32_t pos, uint32_t mask)
{
    const cj_groove_t *g = &CJ_GROOVE[groove % CJ_NGROOVE];
    uint32_t l, i, best = 0;
    if (upat.on & 1u) {
        uint32_t w, ln;
        if (pos % 6u) return 0;
        w = upat.d[(pos / 6u) & 63u];
        for (ln = 0; ln < NDL; ln++) if ((mask >> ln & 1u) && (w >> (2u * ln) & 3u) && UVEL[w >> (2u * ln) & 3u] > best) best = UVEL[w >> (2u * ln) & 3u];
        return best;
    }
    for (l = CL_DRUMS; l <= CL_PERC; l++) {
        uint32_t p = pos % ((g->lng >> l & 1u) ? 768u : 384u);
        const uint32_t *ev = &CJ_EV[g->ev0[l]];
        for (i = 0; i < g->evn[l]; i++) {
            uint32_t t = ev[i] & 1023u;
            if (t < p) continue;
            if (t > p) break;
            if ((mask >> (ev[i] >> 24 & 15u) & 1u) && ((ev[i] >> 10) & 63u) * 2u > best) best = ((ev[i] >> 10) & 63u) * 2u;
        }
    }
    return best;
}
static uint32_t lane_at(uint32_t l, uint32_t from, uint32_t to)   /* a note of the bass or the comping written in [from, to) (ticks from the section's start)? its event + 1 */
{
    const cj_groove_t *g = &CJ_GROOVE[groove % CJ_NGROOVE];
    uint32_t per = (g->lng >> l & 1u) ? 768u : 384u, i, k;
    const uint32_t *ev = &CJ_EV[g->ev0[l]];
    if (upat.on & (l == CL_BASS ? 2u : 4u)) {
        for (k = from; k < to; k++) if (k % 6u == 0u && ((l == CL_BASS ? upat.b : upat.c)[(k / 6u) & 63u][0] & 15u)) return 1u + (k / 6u & 63u);
        return 0;
    }
    for (k = from; k < to; k++)
        for (i = 0; i < g->evn[l]; i++) {
            uint32_t t = ev[i] & 1023u;
            if (t == k % per) return i + 1u;
            if (t > k % per) break;
        }
    return 0;
}
static uint32_t bass_pitch(uint32_t tn, const chord_t *bc)
{
    uint32_t nt = bc->bass;
    if (tn == 2u) nt += bc->fifth;
    else if (tn == 3u) nt += 12u;
    else if (tn == 4u) nt += bc->third;
    else if (tn == 5u) nt += bc->sev;
    else if (tn == 6u) nt = nx_ch->bass - 1u;
    else if (tn == 7u) nt += bc->second;
    else if (tn == 8u) nt += bc->sixth;
    else if (tn == 9u) nt += bc->fourth;
    else if (tn == 10u) nt = nt + bc->fifth - 12u;
    return nt;
}
/* a drum of the pattern, through the section's role, the fill's window and the dials */
static void drum_ev(uint32_t ln, uint32_t vel, uint32_t fl, uint32_t tb, uint32_t pos, uint32_t is_kit)
{
    uint32_t role = sec.role % R_N, hat = ln == 3u || ln == 4u || ln == 9u, back = ln == 1u || ln == 2u || ln == 6u, perc = ln == 7u || ln >= 10u;
    uint32_t on_beat = tb % 24u == 0u, on_8 = tb % 12u == 0u, ch = fhash(pos, ln);
    int32_t e = (int32_t)feel_e[0] - 64, c = (int32_t)feel_c[0] - 64;
    uint32_t thin = e < 0 ? (uint32_t)(-e) * 2u : 0u, fill = e > 0 ? (uint32_t)e * 2u : 0u, plain = c < 0 ? (uint32_t)(-c) * 2u : 0u, busy = c > 0 ? (uint32_t)c * 2u : 0u;
    if (is_kit) {
        if (role == R_INTRO && (fl || ln == 5u || ln == 8u)) return;        /* quiet: no embellishments, toms or crashes */
        if (role == R_BRIDGE && !sec.mach && (ln == 3u || ln == 4u)) return;   /* the bridge: the hats rest (not a machine's) */
        if (fill_now && tb >= FILL_FROM[fill_now] && (ln != 0u || (fill_now == 5u && tb >= 72u))) return;
    }
    if (thin && ((hat && !on_beat && ch < thin) || (back && vel < 50u && ch < thin) || (ln == 8u && ch < thin * 4u / 5u) || (perc && !on_8 && ch < thin * 7u / 10u))) return;
    if (plain && ((fl && ch < plain) || ((ln == 0u || back || hat || perc) && !on_8 && fhash(pos + 7u, ln) < plain * 6u / 5u)
                  || ((hat || perc) && !on_beat && fhash(pos + 13u, ln) < plain * 3u / 4u))) return;
    vel = vel_feel(vel, 0, ln == 0u || back ? 109u : 128u);
    drum(ln, vel);
    if (fill && hat && on_beat && !drum_at(pos + 12u, 0x218u) && fhash(pos + 21u, ln) < fill) add_later(now_tk + 12u, 1, ln == 4u ? 3u : ln, vel * 72u / 100u, 0);   /* louder: the hats fill in the eighths */
    if (fill > 45u && ln == 0u && tb == 0u && ((pos / 96u) & 3u) == 0u && !drum_at(pos, 0x100u) && fhash(pos + 23u, 8) < fill) drum(8, 88u + 30u * fill / 128u);   /* crashes mark the phrases */
    if (busy && hat && on_8 && !drum_at(pos + 6u, 0x218u) && fhash(pos + 31u, ln) < busy * 3u / 4u) add_later(now_tk + 6u, 1, ln == 4u ? 3u : ln, vel * 58u / 100u, 0);   /* busier: sixteenths */
    if (busy && ln == 0u && tb == 0u && !drum_at(pos + 42u, 1u) && fhash(pos + 33u, 0) < busy / 2u) add_later(now_tk + 42u, 1, 0, vel * 70u / 100u, 0);   /* a kick pickup into beat three */
}
static void bass_ev(uint32_t tn, uint32_t vel, uint32_t len, uint32_t tb, uint32_t pos, const chord_t *c)   /* len: ticks */
{
    uint32_t fpt = frames_per_step() / 6u, nt;
    int32_t e = (int32_t)feel_e[1] - 64, cc = (int32_t)feel_c[1] - 64;
    uint32_t fill = e > 0 ? (uint32_t)e * 2u : 0u, plain = cc < 0 ? (uint32_t)(-cc) * 2u : 0u;
    const chord_t *bc = (tn & 16u) ? nx_ch : c;                         /* (on the next chord already) */
    if (bass_fill && tb >= 78u) return;
    if (plain && tb % 12u && fhash(pos + 7u, 20) < plain * 6u / 5u) return;   /* simpler: the syncopations straighten out */
    if (plain > 90u && tb % 24u == 0u && (tn & 15u) != 6u) tn = (tn & 16u) | 1u;   /* very simple: roots */
    vel = vel_feel(vel, 1, 128);
    nt = bass_pitch(tn & 15u, bc);
    bass_on(nt, (int32_t)(len * fpt) - 300 > 400 ? (int32_t)(len * fpt) - 300 : 400, vel + 4u - jitter(9));
    if (fill > 45u && tb == 0u && nt + 12u <= 62u && fhash(pos + 41u, 21) < fill * 9u / 10u) add_later(now_tk + 12u, 2, nt + 12u, vel * 78u / 100u, 10);   /* louder: the octave answers the downbeat */
}
static void comp_ev(uint32_t what, uint32_t vel, uint32_t len, uint32_t tb, uint32_t pos, const chord_t *c, uint32_t lo)
{
    uint32_t fpt = frames_per_step() / 6u, chord = !what || (what & (what - 1u));
    int32_t e = (int32_t)feel_e[2] - 64, cc = (int32_t)feel_c[2] - 64;
    uint32_t thin = e < 0 ? (uint32_t)(-e) * 2u : 0u, plain = cc < 0 ? (uint32_t)(-cc) * 2u : 0u, busy = cc > 0 ? (uint32_t)cc * 2u : 0u;
    if (thin && tb % 24u && len < 14u && fhash(pos, 30) < thin * 6u / 10u) return;
    if (plain && ((tb % 12u && fhash(pos + 7u, 30) < plain * 6u / 5u) || (tb % 24u && fhash(pos + 13u, 30) < plain * 3u / 4u))) return;
    vel = vel_feel(vel, 2, 128);
    if (busy > 70u && chord && what && !(what & 0x28u) && fhash(pos + 5u, 31) < busy / 2u) what |= c->sev == 10u || c->sev == 11u ? 0x08u : 0x20u;   /* busier: a colour on top */
    comp_hit(c, what, vel, (int32_t)(len * fpt) - 150, lo);
    if (busy && chord && tb % 24u == 0u && !lane_at(CL_COMP, pos + 12u, pos + 13u) && fhash(pos + 51u, 32) < busy * 65u / 100u)
        add_later(now_tk + 12u, 3, what, vel * 72u / 100u, len < 10u ? len : 10u);   /* busier: a push on the off-beat */
}
static void seq_tick_in(uint32_t tk);
static void seq_tick(uint32_t tk)                /* (what it starts is the band's: it takes the players' timing and touch) */
{
    hu_band = 1;
    seq_tick_in(tk);
    hu_band = 0;
}
static void seq_tick_in(uint32_t tk)
{
    uint32_t tb = tk % 96u, fpt = frames_per_step() / 6u, fps = frames_per_step(), pos, l, i, role, rg, lanes, stop, len, code;
    const cj_groove_t *g;
    const chord_t *c;
    now_tk = tk;
#ifdef DINGHY_HOST
    ev_tk = tk;
#endif
    if (tb == 0u) bar_start(tk);
    c = live_on ? &live_ch : &slot_ch[cur_slot];
    cur_ch = c;
    if (tb % 6u == 0u) { ui_step = tk / 6u; ui_pstep = ((tk - sec_t0) / 6u) & 63u; }
    if (click_on && tb % 24u == 0u) { click_left = 300; click_ph = 0; click_inc = tb ? 155826907u : 233740360u; click_wait = 0u; }
    g = &CJ_GROOVE[groove % CJ_NGROOVE];
    pos = tk - sec_t0;
    role = sec.role % R_N;
    rg = role == R_PRE ? 108u + 24u * (pos % 384u) / 384u : ROLE_GAIN[role];   /* (the lift grows into the chorus) */
    lanes = ROLE_LANES[role];
    stop = fill_now == 6u && tb >= 48u;
#ifdef DINGHY_HOST
    if (getenv("CJ_TRACE") && tb == 0u)
        printf("%6u ms  BAR tick %u groove %u role %u slot %u/%u bass %u fill %u key %u\n", fm1_ms, tk, groove, role, cur_slot + 1u, loop_len, c->bass, fill_now, sec.key);
    if (tb == 0u) { uint32_t m_ = 0, k_; for (k_ = 0; k_ < c->n; k_++) m_ |= 1u << (c->note[k_] % 12u); EVLOG("barpcs", m_, 0); }
    if (tb % 24u == 0u) { EVLOG("lim", lim_g, cmp_g); }
    if (tb == 0u) { EVLOG("groove", groove, sec.role); }
    if (tb == 0u) { EVLOG("barchord", c->bass % 12u | c->third << 4 | c->fifth << 8 | c->sev << 12 | c->second << 16 | c->sixth << 20 | c->fourth << 24, sec.key | sec.mode << 4 | lim_hits << 8); }
#endif
    if (tb == 0u) {                             /* the pad: the bar's chord, held (as its lane says, when it has one) */
        if (!(lanes >> CL_PAD & 1u)) pad_off();
        else if (!g->evn[CL_PAD]) pad_play(c, (int32_t)(96u * fpt));
        else if (pad_end > tk) pad_play(c, (int32_t)((pad_end - tk > 96u ? 96u : pad_end - tk) * fpt));
        else pad_off();
    }
    for (i = 0; i < 8u; i++)                    /* what the dials added a moment ago */
        if (addq[i].kind && addq[i].at <= tk) {
            uint32_t k = addq[i].kind;
            addq[i].kind = 0;
            if (addq[i].at != tk || stop) continue;
            if (k == 1u && (mutes & 4u) && (lanes & 1u)) drum(addq[i].a, addq[i].vel);
            else if (k == 2u && (mutes & 2u) && (lanes >> CL_BASS & 1u)) bass_on(addq[i].a, (int32_t)((uint32_t)addq[i].len * fpt) - 200, addq[i].vel);
            else if (k == 3u && (mutes & 1u) && (lanes >> CL_COMP & 1u)) comp_hit(c, addq[i].a, addq[i].vel, (int32_t)((uint32_t)addq[i].len * fpt) - 150, g->lo[0] < 43u ? 43u : g->lo[0] > 62u ? 62u : g->lo[0]);
        }
    for (l = 0; l < CL_N; l++) {
        uint32_t per = (g->lng >> l & 1u) ? 768u : 384u, p = pos % per, n = g->evn[l], ex = g->expr[l], xg = 128u;
        const uint32_t *ev = &CJ_EV[g->ev0[l]];
        if (!n || !(lanes >> l & 1u)) continue;
        if (l <= CL_PERC && (!(mutes & 4u) || (upat.on & 1u) || stop)) continue;
        if (l == CL_BASS && (!(mutes & 2u) || bpat != 3u || stop || (upat.on & 2u))) continue;
        if (l == CL_COMP && (!(mutes & 1u) || cpat != 5u || stop || (upat.on & 4u))) continue;
        if (l == CL_TOP && (!sec.tune || !vol_r || mel_n)) continue;   /* (where the band plays a tune of its own, the groove's written line rests) */
        if (ex & 7u) {                          /* the phrase's dynamics: from its floor up to full, in its shape */
            uint32_t x = p * 256u / per, fl = (ex >> 3) * 128u / 31u, sh = ex & 7u;
            x = sh == 1u ? x : sh == 2u ? 256u - x : sh == 3u ? (x < 128u ? 256u - 2u * x : 2u * x - 256u) : sh == 4u ? (x < 128u ? 2u * x : 512u - 2u * x) : (2u * x) & 255u;
            xg = fl + (((128u - fl) * x) >> 8);
        }
        for (i = 0; i < n; i++) {
            uint32_t w = ev[i], t = w & 1023u, vel, what = w >> 24, fl = w >> 23 & 1u;
            if (t < p) continue;
            if (t > p) break;
            vel = ((((w >> 10) & 63u) * 2u * rg) >> 7) * xg >> 7;
            vel = vel < 1u ? 1u : vel > 127u ? 127u : vel;
            len = (w >> 16) & 127u;
            if (len >= 96u) len = 96u + (len - 96u) * 24u;
            if (l <= CL_PERC) {
                uint32_t ln = what & 15u;
                drum_ev(ln, vel, fl, tb, pos, l == CL_DRUMS);
            }
            else if (l == CL_BASS) {
                bass_ev(what & 31u, vel, len, tb, pos, c);
            }
            else if (l == CL_COMP) {
                uint32_t lo = g->lo[0], nx = per;
                if (fl && (role == R_INTRO || role == R_BRIDGE)) continue;
                if (!what || (what & (what - 1u))) {   /* a chord: it rings on towards the next hit (a player's hands) */
                    uint32_t k;
                    for (k = i + 1u; k < n; k++) if ((ev[k] & 1023u) > t) { nx = (ev[k] & 1023u) - t; break; }
                    if (k >= n) nx = per - t + (ev[0] & 1023u);
                    if (nx > 96u) nx = 96u;
                    if (nx > len) len += ((nx - len) * (ring > 127u ? 127u : ring)) / 127u;   /* (how long a chord rings on: your ring dial) */
                }
                comp_ev(what, vel, len, tb, pos, c, lo < 43u ? 43u : lo > 62u ? 62u : lo);
            } else if (l == CL_PAD) {
                pad_end = tk + len;
                pad_play(c, (int32_t)((len > 96u - tb ? 96u - tb : len) * fpt));
            } else {
                uint32_t tt, root = c->bass % 12u, lo = g->lo[1];
                lo = lo < 60u ? 60u : lo > 76u ? 76u : lo;
                for (tt = 0; tt < 8u; tt++)
                    if (what >> tt & 1u)
                        riff_on(lo + (root + tone_iv(c, tt) + 12u - lo % 12u) % 12u + (tt == 4u || tt == 5u ? 12u : 0u), (int32_t)(len * fpt) - 150, 0, vel);
            }
        }
    }
    if (tb % 6u == 0u && upat.on && !stop) {    /* your own patterns, on the 16ths */
        uint32_t st = (pos / 6u) & 63u;
        if ((upat.on & 1u) && (mutes & 4u) && (lanes & 1u)) {
            uint32_t w = upat.d[st], ln;
            for (ln = 0; w && ln < NDL; ln++)
                if (w >> (2u * ln) & 3u) drum_ev(ln, (UVEL[w >> (2u * ln) & 3u] * rg) >> 7, 0, tb, pos, 1);
        }
        if ((upat.on & 2u) && (mutes & 2u) && bpat == 3u && (lanes >> CL_BASS & 1u) && (upat.b[st][0] & 15u))
            bass_ev(upat.b[st][0] & 15u, (UVEL[upat.b[st][0] >> 4 & 3u] * rg) >> 7, (upat.b[st][1] ? upat.b[st][1] : 1u) * 6u, tb, pos, c);
        if ((upat.on & 4u) && (mutes & 1u) && cpat == 5u && (lanes >> CL_COMP & 1u) && (upat.c[st][0] & 15u)) {
            uint32_t lo = g->lo[0];
            comp_ev(UVOICE[(upat.c[st][0] & 15u) % 9u], (UVEL[upat.c[st][0] >> 4 & 3u] * rg) >> 7, (upat.c[st][1] ? upat.c[st][1] : 1u) * 6u, tb, pos, c, lo < 43u ? 43u : lo > 62u ? 62u : lo);
        }
    }
    {                                           /* busier: a ghost note before the backbeat, the bass walks into its next note */
        uint32_t bd = feel_c[0] > 64u ? (feel_c[0] - 64u) * 2u : 0u, bb = feel_c[1] > 64u ? (feel_c[1] - 64u) * 2u : 0u;
        if (bd && tb % 6u == 0u && (mutes & 4u) && (lanes & 1u) && !stop && !fill_now && role != R_INTRO && drum_at(pos + 6u, 0x46u) >= 60u && !drum_at(pos, 0x46u)
            && fhash(pos + 61u, 1) < bd) drum(1, 24u + 12u * bd / 128u);
        if (bb && tb % 12u == 0u && (mutes & 2u) && bpat == 3u && (lanes >> CL_BASS & 1u) && !stop && !bass_fill && fhash(pos + 63u, 22) < bb) {
            uint32_t k = lane_at(CL_BASS, pos + 12u, pos + 13u);
            if (k && !lane_at(CL_BASS, pos > 17u ? pos - 17u : 0u, pos + 12u)) {   /* (a gap of 1.2 beats and more before it) */
                uint32_t tn = (upat.on & 2u) ? (upat.b[k - 1u][0] & 15u) : (CJ_EV[g->ev0[CL_BASS] + k - 1u] >> 24 & 31u);
                const chord_t *tc = tb >= 84u ? nx_ch : c;
                if ((tn & 15u) != 6u) bass_on(bass_pitch(tn & 15u, (tn & 16u) ? nx_ch : tc) - 1u, (int32_t)(11u * fpt) - 200, vel_feel(70, 1, 128));
            }
        }
    }
    if (fill_now && (mutes & 4u) && (g->evn[CL_DRUMS] || (upat.on & 1u))) {   /* the fill into the next section */
        const uint8_t *f = FILLS[fill_now & 7u];
        for (; f[0] != 255u; f += 3)
            if (f[0] == tb) drum(f[1], vel_feel(((uint32_t)f[2] * rg) >> 7, 0, 110));
    }
    if (bass_fill && tb == 84u && (mutes & 2u) && bpat == 3u && (lanes >> CL_BASS & 1u) && g->evn[CL_BASS] && !stop)
        bass_on(nx_ch->bass - 1u, (int32_t)(12u * fpt) - 300, 86);   /* the bass walks in from a half step below */
    for (i = 0; i < mel_n; i++)                 /* the tune (a chord held from the keys: it keeps its rhythm on that chord's notes) */
        if ((uint32_t)mel[i].t * 6u == tb && tk >= mel_quiet) {
            EVLOG("mel", live_on ? chord_snap(c, mel[i].note) : mel[i].note, mel[i].t);
            riff_on(live_on ? chord_snap(c, mel[i].note) : mel[i].note, (int32_t)((uint32_t)mel[i].len * 6u * fpt) - 150, 0, ((uint32_t)mel[i].vel * rg) >> 7);
        }
    if (tb % 6u) return;
    {                                           /* the built-in patterns, on the 16ths */
        uint32_t step = tk / 6u;
        if ((mutes & 1u) && cpat < 5u) {        /* tone | length << 4 */
            code = CPAT[cpat][step & 15u];
            if (code) {
                uint32_t t = code & 15u, vel = (step & 3u) ? 84u : 98u;
                len = code >> 4; if (!len) len = 16u;
                if (t >= 13u) play_chord_now(c, (int32_t)(len * fps) - 200, t == 13u ? 1u : t == 14u ? 2u : 0u, vel);
                else if (c->n) chord_note_on(c->note[t % c->n] + 12u * (t / c->n), (int32_t)(len * fps) - 200, jitter(90), vel);
            }
        }
        if ((mutes & 2u) && bpat < 3u) {
            code = BPAT[bpat][step & 15u];
            if (code) {
                uint32_t t = code & 7u, nt = c->bass;
                len = (code >> 6) & 31u; if (!len) len = 1u;
                if (t == 2u) nt = c->bass + c->fifth;
                else if (t == 3u) nt = c->bass + 12u;
                else if (t == 4u) nt = c->bass + c->third;
                else if (t == 5u) nt = c->bass + c->sev;
                else if (t == 7u) nt = c->bass + c->second;
                else if (t == 6u) nt = nx_ch->bass - 1u;
                bass_on(nt, (int32_t)(len * fps) - 300, ((code >> 3) & 7u) * 17u + 6u + 4u - jitter(9));
            }
        }
    }
}

static void take_cmds(void)
{
    while (cq_r != cq_w) {
        const cmd_t *c = &cq[cq_r % 32u];
        uint32_t i;
        switch (c->cmd) {
        case CMD_LIVE_ON:
        case CMD_LIVE_BAR:
        case CMD_LIVE_START: {
            chord_t *d = c->cmd == CMD_LIVE_BAR && clk_run ? &live_pend : &live_ch;
            d->n = c->n;
            for (i = 0; i < 5u; i++) d->note[i] = c->note[i];
            d->bass = c->note[5]; d->fifth = 7; d->third = c->a & 15u; d->sev = 10; d->second = 2; d->sixth = 9; d->fourth = 5;
            d->minor = (uint8_t)(c->a >> 4);
            if (d == &live_pend) { live_pend_f = 1; break; }   /* (it waits for the bar) */
            live_pend_f = 0;
            live_on = 1; ui_live = 1;
            if (c->cmd == CMD_LIVE_START) break;               /* (the band is about to begin on it) */
            if (clk_run) {                      /* the band follows at once: the chord, and its root in the bass */
                play_chord_now(&live_ch, (int32_t)(frames_per_step() * 8u), chord_is_strum(), 100);
                if (mutes & 2u) bass_on(live_ch.bass, (int32_t)(frames_per_step() * 4u), 100);
                pad_play(&live_ch, (int32_t)(frames_per_step() * 16u));
            } else
                play_chord_now(&live_ch, -1, chord_is_strum(), 100);
            break;
        }
        case CMD_LIVE_OFF_BAR:
            if (clk_run) { live_pend_f = 2; break; }
            /* fall through */
        case CMD_LIVE_OFF:
            live_on = 0; ui_live = 0;
            if (!clk_run) chord_release_all(0);
            break;
        case CMD_MEL_ON:
            lead_on(c->note[0]); mel_quiet = now_tk + 192u;
            if (c->a) slide_now = -16 * (int32_t)c->a;   /* (a slide in from the scale's note below) */
            break;   /* (you play: the band's tune rests two bars) */
        case CMD_MEL_OFF: lead_off(c->note[0]); break;
        case CMD_PANIC: chord_release_all(1); for (i = 0; i < NMV; i++) mv[i].gate = 0; bv.gate = 0; break;
        }
        cq_r++;
    }
}

static void app_audio(int32_t *out, uint32_t n)
{
    uint32_t i, j, e = 0, p;
    int32_t peak = 0, g;
#ifndef DINGHY_HOST
    uint32_t t0 = fm1_ticks();
#endif
    if (n > 256u) n = 256u;
    n &= ~(CTL - 1u);                           /* (256: whole blocks) */
    nsev = 0;
    clock_audio(n);
    for (i = 0; i < nswq;) {                    /* the swung 16ths that fall in this block */
        if (swq[i].at < fr_now + n) {
            if (nsev < 24u) { sev[nsev].ofs = swq[i].at > fr_now ? swq[i].at - fr_now : 0u; sev[nsev].step = swq[i].step; nsev++; }
            swq[i] = swq[--nswq];
        } else i++;
    }
    for (i = 1; i < nsev; i++)                  /* in time order */
        for (j = i; j > 0 && sev[j - 1u].ofs > sev[j].ofs; j--) { uint32_t o = sev[j].ofs, st = sev[j].step; sev[j] = sev[j - 1u]; sev[j - 1u].ofs = o; sev[j - 1u].step = st; }
    drums_kit(kit);
    take_cmds();
    if (clk_run != seq_run) {                   /* START / STOP: the band begins at the top, or lets go */
        seq_run = clk_run; ui_run = clk_run;
        if (!seq_run) { chord_release_all(0); bv.gate = 0; fp_release(1, -1); fp_release(2, -1); fp_release(3, -1); pad_n = 0; ui_step = ~0u; nswq = 0; }
    }
    for (i = 0; i < n; i++) send[i] = rsend[i] = 0;
    for (p = 0; p < n; p += CTL) {              /* the steps at the start of the block they fall in (< 0.73 ms early) */
        while (e < nsev && sev[e].ofs < p + CTL) { seq_ofs = sev[e].ofs; if (seq_run) seq_tick(sev[e].step); e++; }
        render_block(out + 2u * p, p);
    }
    fr_now += n;
    delay(out, n);
    reverb(out, n);
    master(out, n);
    for (i = 0; i < 2u * n; i++) { int32_t v = out[i] < 0 ? -out[i] : out[i]; if (v > peak) peak = v; }
    g = lim_g + ((32767 - lim_g) >> 6);         /* a limiter: down at the block, back up over ~0.4 s */
    if (peak > 0 && (uint32_t)peak * (uint32_t)(g >> 2) > 27000u * 8192u) g = (int32_t)((27000u * 32768u) / (uint32_t)peak);
    if (g > 32767) g = 32767;
    {                                           /* (ramped across the block: no step) */
        int32_t g0 = lim_g, dg = (g - g0) / (int32_t)n;
        for (i = 0; i < n; i++, g0 += dg) {
            int32_t l = (out[2u * i] * (g0 >> 1)) >> 14, r = (out[2u * i + 1u] * (g0 >> 1)) >> 14;
            if (l > 28000) l = 28000 + ((l - 28000) >> 2); else if (l < -28000) l = -28000 + ((l + 28000) >> 2);
            if (r > 28000) r = 28000 + ((r - 28000) >> 2); else if (r < -28000) r = -28000 + ((r + 28000) >> 2);
            l = l > 31500 ? 31500 : l < -31500 ? -31500 : l; r = r > 31500 ? 31500 : r < -31500 ? -31500 : r;
            out[2u * i] = l; out[2u * i + 1u] = r;
        }
    }
    lim_g = g;
    if (g < 32700) lim_hits++;
#ifndef DINGHY_HOST
    {
        uint32_t us = (fm1_ticks() - t0) / FM1_TICKS_PER_US;
        dsp_us = us;
        if (us > dsp_max) dsp_max = us;
    }
#endif
}

/* ======================================================================== music: keys, modes, chords (main loop) */
static const uint8_t MODE_STEPS[4][7] = {{0, 2, 4, 5, 7, 9, 11}, {0, 2, 3, 5, 7, 8, 10}, {0, 2, 3, 5, 7, 9, 10}, {0, 2, 4, 5, 7, 9, 10}};
static const char *const MODE_NAME[4] = {"major", "minor", "dorian", "mixolydian"};
static const char *const NOTE_NAME[12] = {"C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B"};
enum { MOD_7 = 1, MOD_SUS4 = 2, MOD_9 = 4, MOD_SWAP = 8, MOD_SUS2 = 16 };
/* chord qualities: the progressions' and the ones the keys make. Intervals above the root */
enum { Q_MAJ, Q_MIN, Q_DIM, Q_AUG, Q_SUS2, Q_SUS4, Q_7, Q_MAJ7, Q_M7, Q_M7B5, Q_DIM7, Q_ADD9, Q_9, Q_MAJ9, Q_M9, Q_6,
       Q_M6, Q_13, Q_7S9, Q_M11, Q_7SUS4, Q_MADD9, NQ };
static const struct { uint8_t n, iv[5]; char sfx[6]; uint8_t minor; } QUAL[NQ] = {
    {3, {0, 4, 7}, "", 0}, {3, {0, 3, 7}, "m", 1}, {3, {0, 3, 6}, "dim", 1}, {3, {0, 4, 8}, "+", 0},
    {3, {0, 2, 7}, "sus2", 0}, {3, {0, 5, 7}, "sus4", 0}, {4, {0, 4, 7, 10}, "7", 0}, {4, {0, 4, 7, 11}, "maj7", 0},
    {4, {0, 3, 7, 10}, "m7", 1}, {4, {0, 3, 6, 10}, "m7b5", 1}, {4, {0, 3, 6, 9}, "dim7", 1}, {4, {0, 4, 7, 14}, "add9", 0},
    {5, {0, 4, 7, 10, 14}, "9", 0}, {5, {0, 4, 7, 11, 14}, "maj9", 0}, {5, {0, 3, 7, 10, 14}, "m9", 1}, {4, {0, 4, 7, 9}, "6", 0},
    {4, {0, 3, 7, 9}, "m6", 1}, {5, {0, 4, 10, 14, 21}, "13", 0}, {4, {0, 4, 10, 15}, "7#9", 0}, {5, {0, 3, 10, 14, 17}, "m11", 1},
    {4, {0, 5, 7, 10}, "7sus4", 0}, {4, {0, 3, 7, 14}, "madd9", 1},
};

#define SET_VER 5u
#define SET_V4_SIZE 52u                         /* the earlier, shorter settings: the same start, without the last line */
typedef struct {
    uint8_t ver, key, mode, tempo, genre, groove_old, cpat, bpat, csnd, mutes, endless, oct, len, squash1;   /* squash + 1 (0: unset) */
    uint16_t prog;                              /* the progression last taken from the library (CJ_PROG) */
    uint16_t slot[8];                           /* the island: semitones above the tonic << 5 | quality */
    uint8_t bsnd, lsnd, kit, rev, rsize, dly, dtime, vc, vb, vd, vl, midich, swing, rounds, click, psnd;
    uint8_t vp, vr, hum, tone;                  /* pad and tune volumes, humanize; tone: low end | top end << 4, 0: unset */
    uint16_t grv;                               /* the groove (CJ_GROOVE) */
    uint8_t feel[6], fills, spare2;             /* the feel dials: soft .. loud and simple .. busy of the drums, the bass, the chords (64: as written); how often the drummer fills */
    uint8_t kplay, ksnap, klatch, flour;        /* the chord keys: 0 the band plays while one is down (stopped), 1 just the chord; the change 0 at once, 1 on the bar; 0 while pressed, 1 it holds; the melody: 0 plain, 1 slides, 2 a third under, 3 both */
    uint8_t arr, variety, tune, spare;          /* arrange: 0 the loop as written, 1 a song; endless variety 1..5; the tune: 0 off, 1 the groove's hooks, 2 the band's own */
} set_t;
static set_t set;
/* how each genre's drummer fills (0 none, 1 a kit, 2 swing, 3 a machine, 4 a pocket that stops, 5 toms) and two genres near it */
static const uint8_t GFAM[CJ_NGENRE] = {1, 1, 1, 1, 4, 2, 1, 3, 1, 2, 1, 2};
static const uint8_t GREL[CJ_NGENRE][2] = {{8, 2}, {11, 0}, {0, 10}, {8, 4}, {3, 7}, {9, 6}, {5, 3}, {8, 4}, {3, 7}, {5, 11}, {1, 11}, {9, 1}};
static uint32_t set_ring(void) { return (31u - ((set.mutes >> 3) & 31u)) * 4u + 3u; }
static void set_ring_to(uint32_t r) { set.mutes = (uint8_t)((set.mutes & 7u) | (31u - (r > 127u ? 127u : r) / 4u) << 3); }
static uint32_t set_squash(void) { return set.squash1 ? set.squash1 - 1u : 64u; }
static uint32_t set_low(void) { return set.tone & 15u ? (set.tone & 15u) - 1u : 9u; }   /* (stored + 1: 0 = unset) */
static uint32_t set_high(void) { return set.tone & 15u ? set.tone >> 4 : 5u; }
static void set_tone(uint32_t lo, uint32_t hi) { set.tone = (uint8_t)(((lo > 14u ? 14u : lo) + 1u) | (hi & 15u) << 4); }
static uint32_t sc(uint32_t i) { return MODE_STEPS[set.mode][i % 7u] + 12u * (i / 7u); }   /* the scale, upwards */

/* a chord of the keys: degree 0..6 of the mode, with the colours held -> a slot */
static uint32_t key_chord(uint32_t deg, uint32_t mods)
{
    uint32_t r = sc(deg), th = sc(deg + 2u) - r, fi = sc(deg + 4u) - r, sv = sc(deg + 6u) - r, q;
    if (mods & MOD_SWAP) { th = th == 4u ? 3u : 4u; if (fi == 6u) fi = 7u; }
    if (mods & MOD_SUS4) q = mods & MOD_7 ? Q_7SUS4 : Q_SUS4;
    else if (mods & MOD_SUS2) q = Q_SUS2;
    else if (fi == 6u) q = mods & MOD_7 ? (sv == 9u ? Q_DIM7 : Q_M7B5) : Q_DIM;
    else if (fi == 8u) q = Q_AUG;
    else if (th == 3u) q = mods & MOD_7 ? (mods & MOD_9 ? Q_M9 : Q_M7) : (mods & MOD_9 ? Q_MADD9 : Q_MIN);
    else if (mods & MOD_7) q = sv == 11u ? (mods & MOD_9 ? Q_MAJ9 : Q_MAJ7) : (mods & MOD_9 ? Q_9 : Q_7);
    else q = mods & MOD_9 ? Q_ADD9 : Q_MAJ;
    return (r % 12u) << 5 | q;
}
static uint32_t slot_root(uint32_t sl) { return (set.key + (sl >> 5)) % 12u; }
static uint32_t slot_minor(uint32_t sl) { return QUAL[(sl & 31u) % NQ].minor; }

/* a slot -> notes: voiced near the middle (the inversion nearest E4), the bass an octave and more below */
static void chord_build(uint32_t sl, chord_t *c)
{
    uint32_t q = (sl & 31u) % NQ, n = QUAL[q].n, i, inv, best = 0, bd = 0xFFFFFFFFu, root_pc = slot_root(sl), base, k;
    base = 48u + root_pc;                       /* C3..B3 */
    for (inv = 0; inv < 3u; inv++) {
        uint32_t sum = 0, dist;
        for (k = 0; k < n; k++) sum += base + QUAL[q].iv[k] % 12u + (k < inv ? 12u : 0u) + (QUAL[q].iv[k] >= 12u ? 12u : 0u);
        dist = sum > 64u * n ? sum - 64u * n : 64u * n - sum;
        if (dist < bd) { bd = dist; best = inv; }
    }
    c->n = (uint8_t)n;
    for (i = 0; i < n; i++) {
        uint32_t j = (i + best) % n, v = QUAL[q].iv[j];
        c->note[i] = (uint8_t)(base + v + ((i + best) >= n ? 12u : 0u));
    }
    for (i = 1; i < n; i++)                     /* (keep them rising) */
        while (c->note[i] <= c->note[i - 1u]) c->note[i] = (uint8_t)(c->note[i] + 12u);
    while (c->note[n - 1u] > 79u && c->note[0] >= 52u)   /* (not too high) */
        for (i = 0; i < n; i++) c->note[i] = (uint8_t)(c->note[i] - 12u);
    c->bass = (uint8_t)(33u + (root_pc + 3u) % 12u);   /* A1..G#2 */
    c->third = QUAL[q].iv[1] < 5u ? QUAL[q].iv[1] : 4u;
    c->fifth = QUAL[q].iv[2] < 12u ? QUAL[q].iv[2] : 7u;
    c->sev = n > 3u && QUAL[q].iv[3] < 12u ? QUAL[q].iv[3] : 10u;
    if (n <= 3u) {                              /* a triad: the 7th the key gives it, if its root is in the key */
        uint32_t dg;
        for (dg = 0; dg < 7u; dg++)
            if (sc(dg) % 12u == (sl >> 5) % 12u) { c->sev = (uint8_t)(sc(dg + 6u) - sc(dg)); break; }
        if (q == Q_DIM) c->sev = 9;
    }
    c->second = 2; c->sixth = 9; c->fourth = 5;
    {                                           /* the second, the fourth and the sixth the key gives this root (a root outside the key: the plain ones) */
        uint32_t dg;
        for (dg = 0; dg < 7u; dg++)
            if (sc(dg) % 12u == (sl >> 5) % 12u) {
                c->second = (uint8_t)(sc(dg + 1u) - sc(dg)); c->fourth = (uint8_t)(sc(dg + 3u) - sc(dg)); c->sixth = (uint8_t)(sc(dg + 5u) - sc(dg));
                break;
            }
        if (c->second == c->third - 2u + 1u && c->third == 3u && c->second == 1u) c->second = 2;   /* (a minor chord: no flat ninth against its third) */
        if (c->second == 1u) c->second = 2;     /* (never a flat ninth as a colour) */
        if (c->fourth == 6u && c->fifth == 6u) c->fourth = 5;
        if (c->sixth == 8u && c->fifth == 7u && c->third == 4u) c->sixth = 9;   /* (a major chord: the major sixth) */
    }
    c->minor = (uint8_t)QUAL[q].minor;
}

static int32_t clampi(int32_t v, int32_t lo, int32_t hi) { return v < lo ? lo : v > hi ? hi : v; }
static int32_t wrapi(int32_t v, int32_t n) { v %= n; return v < 0 ? v + n : v; }
static uint32_t slen(const char *s) { uint32_t n = 0; while (s[n]) n++; return n; }
static char *put(char *p, const char *a) { while (*a) *p++ = *a++; *p = 0; return p; }
static char *put_u(char *p, uint32_t v)
{
    char b[10];
    uint32_t n = 0;
    do { b[n++] = (char)('0' + v % 10u); v /= 10u; } while (v);
    while (n) *p++ = b[--n];
    *p = 0;
    return p;
}
static void chord_name(uint32_t sl, char *s) { put(put(s, NOTE_NAME[slot_root(sl)]), QUAL[(sl & 31u) % NQ].sfx); }
static void chord_short(uint32_t sl, char *s)   /* for the island's slots: never cut, never misleading */
{
    static const char *const SH[NQ] = {"", "m", "o", "+", "s2", "s4", "7", "M7", "m7", "\x7f", "o7", "+9", "9", "M9", "m9", "6",
                                       "m6", "13", "7", "m11", "7s", "m+9"};
    put(put(s, NOTE_NAME[slot_root(sl)]), SH[(sl & 31u) % NQ]);
}
static void numeral(uint32_t sl, char *s)       /* the roman numeral above the tonic: I bII II bIII ... */
{
    static const char *const RN[12] = {"I", "bII", "II", "bIII", "III", "IV", "#IV", "V", "bVI", "VI", "bVII", "VII"};
    static const char *const rn[12] = {"i", "bii", "ii", "biii", "iii", "iv", "#iv", "v", "bvi", "vi", "bvii", "vii"};
    uint32_t q = (sl & 31u) % NQ;
    char *p = put(s, QUAL[q].minor ? rn[(sl >> 5) % 12u] : RN[(sl >> 5) % 12u]);
    if (q == Q_DIM || q == Q_DIM7) put(p, "o");
    else if (q == Q_M7B5) put(p, "o7");
}
/* ======================================================================== the screen: a sketchbook page */
#define INK RGB(37, 61, 82)
#define INK_SOFT RGB(150, 160, 165)
#define CORAL RGB(238, 147, 121)
#define SAND RGB(249, 223, 172)
#define SAND_D RGB(237, 196, 146)
#define SEA RGB(114, 200, 203)
#define SEA_L RGB(160, 217, 214)
#define SEA_D RGB(67, 157, 169)
#define FOAM RGB(255, 243, 226)
#define PAPER RGB(250, 244, 230)
#define PAPER2 RGB(244, 236, 219)
#define PAPER3 RGB(232, 222, 202)
static uint16_t *const BB = cv_px;              /* the back buffer: 240 x 240, byte-swapped as the panel wants */
static uint16_t scr[80u * 80u] __attribute__((section(".pool")));   /* a small rectangle on its way out */

static uint32_t hash2(uint32_t x, uint32_t y)
{
    uint32_t h = x * 374761393u + y * 668265263u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}
static void px_set(int32_t x, int32_t y, uint16_t c) { if ((uint32_t)x < 240u && (uint32_t)y < 240u) BB[y * 240 + x] = swap16(c); }
static void px_blend(int32_t x, int32_t y, uint16_t c, uint32_t a)   /* a 0..15 */
{
    uint32_t d, r, g, b;
    if ((uint32_t)x >= 240u || (uint32_t)y >= 240u || !a) return;
    if (a >= 15u) { BB[y * 240 + x] = swap16(c); return; }
    d = swap16(BB[y * 240 + x]);
    r = (d >> 11) & 31u; g = (d >> 5) & 63u; b = d & 31u;
    r = (((c >> 11) & 31u) * a + r * (15u - a) + 7u) / 15u;
    g = (((c >> 5) & 63u) * a + g * (15u - a) + 7u) / 15u;
    b = ((c & 31u) * a + b * (15u - a) + 7u) / 15u;
    BB[y * 240 + x] = swap16((r & 31u) << 11 | (g & 63u) << 5 | (b & 31u));
}
static void paper(int32_t x0, int32_t y0, int32_t w, int32_t h)
{
    int32_t x, y;
    for (y = y0; y < y0 + h && y < 240; y++)
        for (x = x0; x < x0 + w && x < 240; x++) {
            uint32_t k = hash2((uint32_t)x, (uint32_t)y);
            uint16_t c = (k & 127u) == 0u ? PAPER3 : (k & 7u) == 1u ? PAPER2 : PAPER;
            BB[y * 240 + x] = swap16(c);
        }
}
static void spr(const cj_sprite_t *s, int32_t x, int32_t y)
{
    uint32_t r, c, rb = (s->w + 1u) >> 1;
    for (r = 0; r < s->h; r++)
        for (c = 0; c < s->w; c++) {
            uint32_t v = s->px[r * rb + (c >> 1)];
            v = c & 1u ? v >> 4 : v & 15u;
            if (v) px_set(x + (int32_t)c, y + (int32_t)r, s->pal[v - 1u]);
        }
}
static int32_t txt(const cj_font_t *f, int32_t x, int32_t y, const char *s, uint16_t col)
{
    for (; *s; s++) {
        uint32_t ch = (uint8_t)*s, g, w, r, c, rb;
        const uint8_t *d;
        if (ch < f->first || ch > f->last) { x += f->h / 4u; continue; }
        g = ch - f->first; w = f->bw[g];
        if (w) {
            d = f->data + f->off[g]; rb = (w + 1u) >> 1;
            for (r = 0; r < f->h; r++)
                for (c = 0; c < w; c++) {
                    uint32_t v = d[r * rb + (c >> 1)];
                    px_blend(x - f->xo[g] + (int32_t)c, y + (int32_t)r, col, c & 1u ? v >> 4 : v & 15u);
                }
        }
        x += f->adv[g];
    }
    return x;
}
static int32_t txt_w(const cj_font_t *f, const char *s)
{
    int32_t w = 0;
    for (; *s; s++) {
        uint32_t ch = (uint8_t)*s;
        w += ch < f->first || ch > f->last ? (int32_t)(f->h / 4u) : f->adv[ch - f->first];
    }
    return w;
}
/* a pen line: two pixels wide, a little unsteady */
static void pen(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint16_t c, uint32_t seed)
{
    int32_t dx = x1 - x0, dy = y1 - y0, n = (dx < 0 ? -dx : dx) > (dy < 0 ? -dy : dy) ? (dx < 0 ? -dx : dx) : (dy < 0 ? -dy : dy), i;
    if (!n) n = 1;
    for (i = 0; i <= n; i++) {
        int32_t x = x0 + dx * i / n, y = y0 + dy * i / n, j = (int32_t)(hash2((uint32_t)i / 5u, seed) % 3u) - 1;
        if (i > 2 && i < n - 2) y += j / 1, x += 0;
        px_blend(x, y, c, 15); px_blend(x, y + 1, c, 8);
    }
}

/* ---- the screen's parts */
#define Y_HEAD 0
#define H_HEAD 34
#define Y_STAGE 34
#define H_STAGE 94
#define Y_ISLE 128
#define H_ISLE 60
#define Y_SEA 188
#define H_SEA 52
#define FRUIT_X 10
#define FRUIT_Y 40
static uint32_t info_on, write_on, cursor, beat_n, shown_sl, shown_sing, shown_next = 0xFFFFu, toast_until;
static int32_t shown_slot = -1;
static char toast[48];
static const cj_sprite_t *toast_ic;             /* the toast's icon (the dice, endless), or none */
static uint32_t page;                           /* the page shown (PG_*: further down), 0 = the jam screen */

static void flush(int32_t x, int32_t y, int32_t w, int32_t h)   /* back buffer -> screen */
{
    int32_t r;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > 240) w = 240 - x;
    if (y + h > 240) h = 240 - y;
    if (w <= 0 || h <= 0) return;
    if (w == 240 || (uint32_t)(w * h) > 80u * 80u) { lcd_blit(0, (uint32_t)y, 240, (uint32_t)h, BB + y * 240); return; }
    lcd_sync();
    for (r = 0; r < h; r++) {
        int32_t i;
        for (i = 0; i < w; i++) scr[r * w + i] = BB[(y + r) * 240 + x + i];
    }
    lcd_blit((uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h, scr);
}

/* ---- colour and motion: each genre's watercolour wash, the fruits' colours, sparkles, floating notes, a boat */
static const uint16_t GENRE_WASH[17] = {
    RGB(255, 214, 220), RGB(222, 214, 242), RGB(212, 230, 250), RGB(255, 222, 186), RGB(236, 222, 198), RGB(208, 240, 218),
    RGB(226, 244, 196), RGB(214, 226, 255), RGB(226, 224, 238), RGB(255, 216, 244), RGB(250, 222, 210), RGB(208, 236, 240),
    RGB(246, 232, 198), RGB(222, 240, 206), RGB(206, 240, 246), RGB(234, 222, 246), RGB(246, 238, 220),
};
static uint16_t mix565(uint16_t a, uint16_t b, uint32_t t)   /* a -> b, t 0..15 */
{
    uint32_t r = (((a >> 11) & 31u) * (15u - t) + ((b >> 11) & 31u) * t) / 15u;
    uint32_t g = (((a >> 5) & 63u) * (15u - t) + ((b >> 5) & 63u) * t) / 15u;
    uint32_t bl = ((a & 31u) * (15u - t) + (b & 31u) * t) / 15u;
    return (uint16_t)(r << 11 | g << 5 | bl);
}
static uint16_t ink_of(uint32_t pc) { return mix565(FRUIT_TINT[pc % 12u], INK, 8); }   /* a fruit's colour, dark enough to read */
static void wash(int32_t cx, int32_t cy, int32_t rx, int32_t ry, uint16_t col, uint32_t seed)
{                                               /* a watercolour blot: soft, a little uneven, darker at its rim */
    int32_t x, y;
    for (y = -ry; y <= ry; y++)
        for (x = -rx; x <= rx; x++) {
            int32_t d = (x * x * 256) / (rx * rx) + (y * y * 256) / (ry * ry);
            int32_t wob = (int32_t)(hash2((uint32_t)(x + 300) / 7u, (uint32_t)(y + 300) / 7u + seed) & 63u) - 32;
            int32_t e = d + wob;
            if (e < 256) px_blend(cx + x, cy + y, col, e > 200 ? 12u : e > 120 ? 9u : 7u);
        }
}
static void spr_tint(const cj_sprite_t *sp, int32_t x, int32_t y, uint16_t col)   /* a sprite inked in another colour */
{
    uint32_t r, c, rb = (sp->w + 1u) >> 1;
    for (r = 0; r < sp->h; r++)
        for (c = 0; c < sp->w; c++) {
            uint32_t v = sp->px[r * rb + (c >> 1)], p, lum;
            v = c & 1u ? v >> 4 : v & 15u;
            if (!v) continue;
            p = sp->pal[v - 1u];
            lum = (((p >> 11) & 31u) * 2u + ((p >> 5) & 63u) + (p & 31u) * 2u) / 10u;   /* 0..18 */
            px_set(x + (int32_t)c, y + (int32_t)r, mix565(col, PAPER, lum > 15u ? 15u : lum));
        }
}
enum { AN_SPARK = 1, AN_NOTE };
#define NAN 20u
static struct { int16_t x, y, vx, vy; uint16_t col; uint8_t kind, age, life; } an[NAN];
static void an_add(uint32_t kind, int32_t x, int32_t y, int32_t vx, int32_t vy, uint16_t col, uint32_t life)
{
    uint32_t i, k = 0;
    for (i = 0; i < NAN; i++) if (!an[i].kind) { k = i; break; } else if (an[i].age > an[k].age) k = i;
    an[k].x = (int16_t)(x << 4); an[k].y = (int16_t)(y << 4); an[k].vx = (int16_t)vx; an[k].vy = (int16_t)vy;
    an[k].col = col; an[k].kind = (uint8_t)kind; an[k].age = 0; an[k].life = (uint8_t)life;
}
static void an_sparks(uint32_t sl)              /* a new chord: a burst around the fruit, in its colour and coral */
{
    static const int8_t DX[8] = {0, 21, 30, 21, 0, -21, -30, -21}, DY[8] = {-30, -21, 0, 21, 30, 21, 0, -21};
    uint32_t i;
    for (i = 0; i < 8u; i++)
        an_add(AN_SPARK, FRUIT_X + 30 + DX[i] * 7 / 8, FRUIT_Y + 30 + DY[i] * 7 / 8, DX[i] / 2, DY[i] / 2,
               (i & 1u) ? CORAL : mix565(FRUIT_TINT[slot_root(sl)], INK, 4), 9);
}
static void an_note(uint32_t pc)                /* a melody note: a note floats up, in the colour of its fruit */
{
    an_add(AN_NOTE, 170 + (int32_t)(xrand() >> 16) % 52, Y_STAGE + 54, (int32_t)((xrand() >> 16) % 9u) - 4, -26,
           mix565(FRUIT_TINT[pc % 12u], INK, 3), 22);
}
static uint32_t an_step(void)                   /* a frame (40 ms); 1 while any lives */
{
    uint32_t i, any = 0;
    for (i = 0; i < NAN; i++) {
        if (!an[i].kind) continue;
        an[i].x = (int16_t)(an[i].x + an[i].vx); an[i].y = (int16_t)(an[i].y + an[i].vy);
        if (an[i].kind == AN_NOTE) an[i].vx = (int16_t)(an[i].vx + ((an[i].age & 4u) ? 2 : -2));   /* (it sways) */
        if (++an[i].age >= an[i].life) an[i].kind = 0; else any = 1;
    }
    return any;
}
static void an_draw(void)
{
    uint32_t i;
    for (i = 0; i < NAN; i++) {
        int32_t x = an[i].x >> 4, y = an[i].y >> 4, a = an[i].age, l = an[i].life;
        if (!an[i].kind || y < Y_STAGE || y > Y_STAGE + H_STAGE - 4) continue;
        if (an[i].kind == AN_SPARK) {           /* a four-point star, growing then gone */
            int32_t r = a < 4 ? 1 + a : 1 + (l - a) / 2;
            uint32_t al = a < l - 3 ? 15u : (uint32_t)(l - a) * 5u;
            int32_t k;
            for (k = -r; k <= r; k++) { px_blend(x + k, y, an[i].col, al); px_blend(x, y + k, an[i].col, al); }
            px_blend(x - 1, y - 1, an[i].col, al / 2u); px_blend(x + 1, y + 1, an[i].col, al / 2u);
            px_blend(x + 1, y - 1, an[i].col, al / 2u); px_blend(x - 1, y + 1, an[i].col, al / 2u);
        } else
            spr_tint(&ic_notes, x - 8, y - 8, a > l - 5 ? mix565(an[i].col, PAPER, (uint32_t)(5 - (l - a)) * 3u) : an[i].col);
    }
}
static void boat(int32_t x, int32_t y)          /* a little paper boat, inked: a coral hull, a white sail */
{
    int32_t i, j;
    for (j = 0; j < 6; j++)                     /* the hull */
        for (i = -11 + j; i <= 11 - j; i++) px_set(x + i, y + j, CORAL);
    pen(x - 12, y - 1, x + 12, y - 1, INK, 41); pen(x - 12, y - 1, x - 6, y + 5, INK, 42); pen(x + 12, y - 1, x + 6, y + 5, INK, 43);
    for (j = 0; j < 14; j++)                    /* the sail */
        for (i = 1; i <= 1 + j * 2 / 3; i++) px_set(x + i, y - 16 + j, FOAM);
    pen(x, y - 17, x, y - 1, INK, 44); pen(x + 1, y - 17, x + 10, y - 3, INK, 45); pen(x + 1, y - 3, x + 10, y - 3, INK, 46);
    px_set(x - 1, y - 18, CORAL); px_set(x - 2, y - 18, CORAL); px_set(x - 1, y - 17, CORAL);   /* a pennant */
}

static const char *const ROLE_NAME[R_N] = {"intro", "verse", "lift", "chorus", "bridge", "break"};
static uint32_t beat_now = ~0u;                 /* the beat in the bar (0..3) while the band plays, for the header's dots */
static void draw_head(void)
{
    char s[40], *p;
    int32_t x;
    paper(0, Y_HEAD, 240, H_HEAD);
    p = put(s, NOTE_NAME[set.key]); p = put(p, " "); put(p, MODE_NAME[set.mode]);
    x = txt(&CAV_M, 10, Y_HEAD + 4, s, INK);
    if (x < 150) {
        x = txt(&CAV_S, x + 8, Y_HEAD + 10, CJ_GENRE[set.genre % CJ_NGENRE].name, mix565(GENRE_WASH[set.genre % 17u], INK, 10));
        if (set.endless && x < 140) spr(&ic_endless, x + 4, Y_HEAD + 12);   /* endless: its sign */
    }
    if (write_on) {
        p = put(s, "writing "); p = put_u(p, cursor + 1u); p = put(p, "/"); put_u(p, set.len);
        txt(&CAV_M, 232 - txt_w(&CAV_M, s), Y_HEAD + 4, s, CORAL);
    } else if (info_on) {
        p = put(s, "dsp "); p = put_u(p, dsp_max); put(p, " us");
        txt(&CAV_S, 232 - txt_w(&CAV_S, s), Y_HEAD + 8, s, INK_SOFT);
    } else {
        int32_t mx, b;
        put_u(s, set.tempo);
        txt(&CAV_M, 232 - txt_w(&CAV_M, s), Y_HEAD + 4, s, INK);
        mx = 232 - txt_w(&CAV_M, s) - 24;
        spr(&ic_metronome, mx, Y_HEAD + 7);
        if (beat_now < 4u)                      /* the beats of the bar: four dots, the one now in coral */
            for (b = 0; b < 4; b++) {
                int32_t cx = mx - 34 + b * 8, cy = Y_HEAD + 18, dx, dy, r = (uint32_t)b == beat_now ? 3 : 2;
                for (dy = -r; dy <= r; dy++)
                    for (dx = -r; dx <= r; dx++)
                        if (dx * dx + dy * dy <= r * r + 1) px_set(cx + dx, cy + dy, (uint32_t)b == beat_now ? CORAL : PAPER3);
            }
    }
    pen(10, Y_HEAD + 31, 230, Y_HEAD + 31, PAPER3, 3);
}

static void draw_fruit(uint32_t sl, uint32_t sing, int32_t lift)
{
    paper(FRUIT_X - 4, FRUIT_Y - 6, 72, 72);
    if (!page) wash(FRUIT_X + 30, FRUIT_Y + 30, 44, 36, GENRE_WASH[set.genre % 17u], set.genre);
    spr(FRUIT_BIG[slot_root(sl)][(slot_minor(sl) ? 2u : 0u) + (sing ? 1u : 0u)], FRUIT_X, FRUIT_Y - lift);
    if (sing) {                                 /* the beat marks, both sides of the head */
        pen(FRUIT_X - 2, FRUIT_Y + 14 - lift, FRUIT_X + 2, FRUIT_Y + 18 - lift, CORAL, 1);
        pen(FRUIT_X + 58, FRUIT_Y + 18 - lift, FRUIT_X + 62, FRUIT_Y + 14 - lift, CORAL, 2);
    }
}

/* the pages (ENV: sound, FX: effects, LFO: mix, GLO: global), drawn where the fruit stands; KNOB 1..4 turn their rows */
enum { PG_HOME, PG_SOUND, PG_FX, PG_MIX, PG_GLOBAL, PG_SOUND2, PG_MIX2, PG_FX2, PG_BAND, PG_FEEL, PG_PAT, PG_KEYS, NPG };
static uint32_t feel_inst;                      /* the FEEL page's player: 0 the whole band, 1 drums, 2 bass, 3 chords */
static uint32_t pat_inst, pat_bar, pat_cur, pat_row[3] = {1, 7, 0}, pat_lvl = 2, pat_len = 2, pat_dirty;
static const uint8_t BROW[10] = {3, 5, 8, 2, 9, 4, 7, 1, 6, 10};   /* the bass page's rows, top down: octave seventh sixth fifth fourth third second root, walk in, low fifth */
static const uint8_t VROW[8] = {1, 2, 3, 4, 8, 7, 6, 5};           /* the chord page's rows: full, shell, power, top notes, then single notes: octave fifth third root */
#define pat_lane (pat_row[0])
#define pat_tone ((uint32_t)BROW[pat_row[1] % 10u])
#define pat_voice ((uint32_t)VROW[pat_row[2] % 8u])

static const char *const PAGE_TITLE[NPG] = {"", "sound 1/2", "effects 1/2", "mix 1/2", "band 2/4", "sound 2/2", "mix 2/2", "master 2/2", "global 4/4", "feel 1/4", "", "keys 3/4"};
static const char *const FLOUR_NAME[4] = {"plain", "slides in", "a third under", "slide + third"};
static const char *const FEEL_WHO[4] = {"the whole band", "drums", "bass", "chords"};
static const char *const VARIETY_NAME[5] = {"1 steady", "2 gentle", "3 varied", "4 genre trips", "5 everything"};
static const char *const TUNE_NAME[3] = {"off", "the groove's hooks", "the band's own"};
static const char *const DTIME_NAME[4] = {"1/8", "1/8 dotted", "1/4", "1/16 dotted"};
static const char *const SWING_NAME[3] = {"the groove's", "straight", "lazy"};
static void page_row(uint32_t pg, uint32_t i, const char **lab, char *val, int32_t *bar)
{
    static const char *const L[NPG][4] = {{0}, {"chords", "pad", "bass", "drums"}, {"reverb", "room", "delay", "delay time"},
                                          {"chords", "pad", "bass", "drums"}, {"arrange", "variety", "tune", "section"},
                                          {"melody", "humanize", "ring", 0}, {"melody", "tune", 0, 0}, {"squash", "low end", "top end", "speaker"},
                                          {"MIDI in", "swing", "click", 0}, {"player", "soft - loud", "simple - busy", "fills"}, {0},
                                          {"chord keys", "change", "hold", "melody"}};
    uint8_t v = 0;
    *lab = L[pg % NPG][i & 3u]; *bar = -1; val[0] = 0;
    switch (pg) {
    case PG_SOUND:
        put(val, i == 0u ? CSND[set.csnd % NCSND].name : i == 1u ? PSND[set.psnd % NPSND].name : i == 2u ? BSND[set.bsnd % NBSND].name : KIT_NAME[set.kit % NKIT]);
        if (i == 3u) put(val + slen(val), " kit");
        break;
    case PG_FX:
        if (i == 3u) { put(val, DTIME_NAME[set.dtime & 3u]); break; }
        v = i == 0u ? set.rev : i == 1u ? set.rsize : set.dly;
        *bar = v; put_u(val, v);
        break;
    case PG_MIX:
    case PG_MIX2:
        v = pg == PG_MIX2 ? (i == 0u ? set.vl : set.vr) : i == 0u ? set.vc : i == 1u ? set.vp : i == 2u ? set.vb : set.vd;
        *bar = v;
        if (v) put_u(val, v); else put(val, "off");
        break;
    case PG_FX2:
        if (i == 0u) { v = (uint8_t)set_squash(); *bar = v; if (v) put_u(val, v); else put(val, "off"); }
        else if (i == 3u) put(val, set.spare ? "flat (phones)" : "bass+");
        else {                                  /* the shelves: in dB, + for the lows, - for the tops */
            static const uint8_t LO_DB10[15] = {0, 8, 15, 21, 27, 33, 38, 43, 48, 52, 56, 61, 64, 68, 72};   /* 20 log10(1 + k 3000/32768), x10 */
            static const uint8_t HI_DB10[11] = {0, 5, 11, 17, 23, 30, 37, 45, 54, 64, 75};   /* -20 log10(1 - k 1900/32768), x10 */
            uint32_t k = i == 1u ? set_low() : set_high(), db10 = i == 1u ? LO_DB10[k % 15u] : HI_DB10[k % 11u];
            *bar = (int32_t)(k * 127u / (i == 1u ? 14u : 10u));
            if (!k) put(val, "flat");
            else { char *q = put(val, i == 1u ? "+" : "-"); q = put_u(q, db10 / 10u); q = put(q, "."); q = put_u(q, db10 % 10u); put(q, " dB"); }
        }
        break;
    case PG_SOUND2:
        if (i == 0u) put(val, LSND[set.lsnd % NLSND].name);
        else if (i == 1u) { *bar = set.hum; if (set.hum) put_u(val, set.hum); else put(val, "off"); }
        else { v = (uint8_t)set_ring(); *bar = v; if (v > 3u) put_u(val, v); else put(val, "as written"); }
        break;
    case PG_GLOBAL:
        if (i == 0u) put(val, set.arr ? "a song" : "the loop");
        else if (i == 1u) put(val, VARIETY_NAME[(set.variety - 1u) % 5u]);
        else if (i == 2u) put(val, TUNE_NAME[set.tune % 3u]);
        else { put(put_u(val, set.rounds), set.rounds == 1u ? " round" : " rounds"); }
        break;
    case PG_FEEL:
        if (i == 0u) put(val, FEEL_WHO[feel_inst & 3u]);
        else if (i == 3u) { *bar = set.fills; if (!set.fills) put(val, "none"); else if (set.fills == 64u) put(val, "as written"); else put_u(val, set.fills); }
        else {
            uint32_t k = (feel_inst ? feel_inst - 1u : 0u) * 2u + (i - 1u);
            v = set.feel[k]; *bar = v;
            if (!feel_inst && (set.feel[i - 1u] != set.feel[2u + i - 1u] || set.feel[i - 1u] != set.feel[4u + i - 1u])) put(val, "each its own");
            else if (v == 64u) put(val, "as written");
            else { char *q = put(val, v > 64u ? "+" : "-"); put_u(q, v > 64u ? v - 64u : 64u - v); }
        }
        break;
    case PG_KEYS:
        put(val, i == 0u ? (set.kplay ? "just the chord" : "the band plays") : i == 1u ? (set.ksnap ? "on the bar" : "at once")
                 : i == 2u ? (set.klatch ? "it stays" : "while pressed") : FLOUR_NAME[set.flour & 3u]);
        break;
    case PG_BAND:
        if (i == 0u) { if (set.midich) put_u(put(val, "channel "), set.midich); else put(val, "any channel"); }
        else if (i == 1u) put(val, SWING_NAME[set.swing % 3u]);
        else if (i == 2u) put(val, set.click ? "on" : "off");
        break;
    }
}
static void box(int32_t x, int32_t y, int32_t w, int32_t h, uint16_t c)
{
    int32_t i, j;
    for (j = 0; j < h; j++) for (i = 0; i < w; i++) px_set(x + i, y + j, c);
}
static void circle(int32_t cx, int32_t cy, int32_t r, uint16_t c, uint32_t a, uint32_t fill)   /* a pencil ring, or a dot */
{
    int32_t x, y;
    for (y = -r; y <= r; y++)
        for (x = -r; x <= r; x++) {
            int32_t d = x * x + y * y;
            if (d <= r * r + 1 && (fill || d >= (r - 1) * (r - 1))) px_blend(cx + x, cy + y, c, a);
        }
}
#define H_PAGE 206                              /* a page: everything under the header (no island, no sea) */
#define Y_ART 172
static void page_art(void)                      /* what makes each page its own: drawn from its values */
{
    uint32_t i;
    switch (page) {
    case PG_SOUND:
    case PG_SOUND2: {                           /* the band: the tonic's fruit and the players' instruments */
        uint32_t en = CSND[set.csnd % NCSND].eng;
        spr(FRUIT_BIG[set.key % 12u][1], 8, Y_ART + 2);
        spr(en == E_WHEEL ? &ic_organ : en == OWN_STRING || (en == E_FM6 && (CSND[set.csnd % NCSND].pre == CJF_NYLON || CSND[set.csnd % NCSND].pre == CJF_STEEL
            || (CSND[set.csnd % NCSND].pre >= CJF_GTR_CLEAN && CSND[set.csnd % NCSND].pre <= CJF_GTR_MUTE))) ? &ic_guitar : &ic_piano, 86, Y_ART + 24);
        spr(&ic_bass, 124, Y_ART + 24); spr(&ic_drums, 162, Y_ART + 24); spr(&ic_notes, 202, Y_ART + 26);
        pen(80, Y_ART + 50, 226, Y_ART + 50, PAPER3, 7);
        break;
    }
    case PG_FX: {                               /* the room: rings around the fruit; the echo: smaller ones walking away */
        uint32_t nr = set.rev / 26u, nd = set.dly / 22u;
        spr(FRUIT_SMALL[set.key % 12u][0], 20, Y_ART + 20);
        for (i = 0; i < nr; i++) circle(34, Y_ART + 34, 20 + (int32_t)i * 6 + (int32_t)set.rsize / 30, SEA_D, 12u - i * 2u, 0);
        for (i = 0; i < nd; i++) circle(96 + (int32_t)i * 26, Y_ART + 36, 9 - (int32_t)i, CORAL, 13u - i * 2u, 1);
        break;
    }
    case PG_FX2: {                              /* the squash: two pencil lines close in on the fruit; the shelves: a tilting line */
        int32_t sq = (int32_t)set_squash() / 12, lo = (int32_t)set_low(), hi = (int32_t)set_high();
        pen(16, Y_ART + 6 + sq, 96, Y_ART + 6 + sq, CORAL, 3); pen(16, Y_ART + 60 - sq, 96, Y_ART + 60 - sq, CORAL, 4);
        spr(FRUIT_SMALL[set.key % 12u][0], 42, Y_ART + 20);
        pen(126, Y_ART + 34 - lo, 150, Y_ART + 34, INK, 5); pen(150, Y_ART + 34, 200, Y_ART + 34, INK, 6); pen(200, Y_ART + 34, 226, Y_ART + 34 + hi * 2, INK, 7);
        if (!set.spare) { circle(176, Y_ART + 54, 7, SEA_D, 12, 0); circle(176, Y_ART + 54, 3, SEA_D, 14, 1); }   /* (the speaker) */
        break;
    }
    case PG_MIX:
    case PG_MIX2: {                             /* a mixer of fruits: each sits as high as its part is loud */
        static const uint8_t PC[4] = {0, 4, 7, 11};
        uint32_t n = page == PG_MIX ? 4u : 2u;
        for (i = 0; i < n; i++) {
            uint32_t v = page == PG_MIX2 ? (i == 0u ? set.vl : set.vr) : i == 0u ? set.vc : i == 1u ? set.vp : i == 2u ? set.vb : set.vd;
            int32_t x = 36 + (int32_t)i * 56, y = Y_ART + 2 + (int32_t)(127u - v) * 34 / 127;
            pen(x, Y_ART + 4, x, Y_ART + 64, PAPER3, 40u + i);
            spr(FRUIT_SMALL[PC[i]][v ? 0 : 1], x - 14, y);
        }
        break;
    }
    case PG_FEEL: {                             /* the band's orb: across simple .. busy, up soft .. loud; a dot a player */
        static const uint16_t COL[3] = {CORAL, SEA_D, RGB(214, 160, 60)};
        int32_t x0 = 18, y0 = Y_ART + 2, sz = 60;
        box(x0, y0, sz + 1, sz + 1, PAPER2);
        pen(x0, y0, x0 + sz, y0, PAPER3, 1); pen(x0, y0 + sz, x0 + sz, y0 + sz, PAPER3, 2); pen(x0, y0, x0, y0 + sz, PAPER3, 3); pen(x0 + sz, y0, x0 + sz, y0 + sz, PAPER3, 4);
        for (i = 0; i < 12u; i++) { px_set(x0 + sz / 2, y0 + 3 + (int32_t)i * 5, PAPER3); px_set(x0 + 3 + (int32_t)i * 5, y0 + sz / 2, PAPER3); }
        for (i = 0; i < 3u; i++) {
            int32_t x = x0 + (int32_t)set.feel[i * 2u + 1u] * sz / 127, y = y0 + sz - (int32_t)set.feel[i * 2u] * sz / 127;
            uint32_t sel = !feel_inst || feel_inst == i + 1u;
            circle(x + (int32_t)i * 2 - 2, y, sel ? 5 : 3, COL[i], 15, 1);
            circle(98, y0 + 12 + (int32_t)i * 18, 4, COL[i], 15, 1);
            txt(&CAV_S, 108, y0 + 4 + (int32_t)i * 18, FEEL_WHO[i + 1u], sel ? INK : INK_SOFT);
        }
        txt(&CAV_S, 176, y0 + 4, "loud", INK_SOFT); txt(&CAV_S, 176, y0 + 22, "busy >", INK_SOFT); txt(&CAV_S, 176, y0 + 40, "soft", INK_SOFT);
        break;
    }
    case PG_GLOBAL:                             /* the song: the island it goes round */
        spr(&sp_island, 20, Y_ART + 10);
        if (set.endless) spr(&ic_endless, 96, Y_ART + 26);
        for (i = 0; i < (set.variety > 5u ? 5u : set.variety); i++) spr(FRUIT_SMALL[(i * 7u) % 12u][0], 124 + (int32_t)i * 22, Y_ART + 22 + (int32_t)(i & 1u) * 8);
        break;
    case PG_KEYS: {                             /* the keyboard: the chord keys on the left (the white ones inked, the black ones borrowed), the melody on the right */
        for (i = 0; i < 27u; i++) {
            static const uint8_t BLK[12] = {0, 1, 0, 1, 0, 1, 0, 0, 1, 0, 1, 0};
            uint32_t blk = BLK[(i + 5u) % 12u];
            int32_t x = 12 + (int32_t)i * 8;
            box(x, Y_ART + (blk ? 2 : 12), 7, blk ? 20 : 28, i < 12u ? (blk ? mix565(CORAL, INK, 6) : CORAL) : (blk ? INK_SOFT : SEA));
        }
        txt(&CAV_S, 12, Y_ART + 44, "chords (black: borrowed)", CORAL); txt(&CAV_S, 176, Y_ART + 44, "melody", SEA_D);
        break;
    }
    default:
        spr(&ic_sunflower, 98, Y_ART + 12);
        break;
    }
}
static void draw_page(void)
{
    uint32_t i;
    char val[32], s[32];
    const char *lab;
    int32_t bar;
    paper(0, Y_STAGE, 240, H_PAGE);
    txt(&CAV_M, 10, Y_STAGE, PAGE_TITLE[page % NPG], CORAL);
    if (page == PG_BAND) {                      /* (the engine's worst block, for testing) */
        *put_u(put(s, "d "), dsp_max) = 0;   /* worst audio block */
        txt(&CAV_S, 232 - txt_w(&CAV_S, s), Y_STAGE + 6, s, INK_SOFT);
    } else {                                    /* where the next half is, and the way back */
        const char *h = page == PG_SOUND ? "ENV: more" : page == PG_FX ? "FX: more" : page == PG_MIX ? "LFO: more" : page == PG_GLOBAL || page == PG_FEEL || page == PG_KEYS ? "GLO: more" : "HOME: back";
        txt(&CAV_S, 232 - txt_w(&CAV_S, h), Y_STAGE + 6, h, INK_SOFT);
    }
    for (i = 0; i < 4u; i++) {
        int32_t y = Y_STAGE + 30 + (int32_t)i * 26;
        page_row(page, i, &lab, val, &bar);
        if (!lab) continue;
        s[0] = (char)('1' + i); s[1] = 0;
        circle(15, y + 8, 8, CORAL, 10, 0);     /* the knob that turns this row */
        txt(&CAV_S, 12, y, s, CORAL);
        txt(&CAV_S, 30, y, lab, INK_SOFT);
        if (bar >= 0) {                         /* a pencil line, inked as far as the value goes */
            pen(30, y + 18, 230, y + 18, PAPER3, 20u + i);
            if (bar) pen(30, y + 18, 30 + 200 * bar / 127, y + 18, CORAL, 30u + i);
        }
        txt(&CAV_S, 232 - txt_w(&CAV_S, val), y, val, INK);
    }
    page_art();
}
static int32_t pat_rows(void);
static uint32_t page_turn(uint32_t i, int32_t e)   /* a knob on a page; 1 = a sound changed (a preview) */
{
    uint8_t *v = 0;
    switch (page) {
    case PG_SOUND:
        if (i == 0u) { set.csnd = (uint8_t)wrapi((int32_t)set.csnd + e, NCSND); return 1; }
        if (i == 1u) { set.psnd = (uint8_t)wrapi((int32_t)set.psnd + e, NPSND); return 1; }
        if (i == 2u) { set.bsnd = (uint8_t)wrapi((int32_t)set.bsnd + e, NBSND); return 2; }
        set.kit = (uint8_t)wrapi((int32_t)set.kit + e, NKIT); return 4;
    case PG_FX2:
        if (i == 0u) { set.squash1 = (uint8_t)(clampi((int32_t)set_squash() + e * 4, 0, 127) + 1); return 0; }
        if (i == 1u) set_tone((uint32_t)clampi((int32_t)set_low() + e, 0, 14), set_high());
        else if (i == 2u) set_tone(set_low(), (uint32_t)clampi((int32_t)set_high() + e, 0, 10));
        else if (i == 3u) set.spare = (uint8_t)(e > 0);
        return 0;
    case PG_SOUND2:
        if (i == 0u) { set.lsnd = (uint8_t)wrapi((int32_t)set.lsnd + e, NLSND); return 3; }
        if (i == 1u) set.hum = (uint8_t)clampi((int32_t)set.hum + e * 4, 0, 127);
        else if (i == 2u) set_ring_to((uint32_t)clampi((int32_t)set_ring() + e * 4, 0, 127));
        return 0;
    case PG_FX:
        if (i == 3u) { set.dtime = (uint8_t)wrapi((int32_t)set.dtime + e, 4); return 0; }
        v = i == 0u ? &set.rev : i == 1u ? &set.rsize : &set.dly;
        break;
    case PG_MIX:
        v = i == 0u ? &set.vc : i == 1u ? &set.vp : i == 2u ? &set.vb : &set.vd;
        break;
    case PG_MIX2:
        v = i == 0u ? &set.vl : i == 1u ? &set.vr : 0;
        break;
    case PG_GLOBAL:
        if (i == 0u) set.arr = (uint8_t)(e > 0);
        else if (i == 1u) set.variety = (uint8_t)clampi((int32_t)set.variety + e, 1, 5);
        else if (i == 2u) set.tune = (uint8_t)clampi((int32_t)set.tune + e, 0, 2);
        else set.rounds = (uint8_t)clampi((int32_t)set.rounds + e, 1, 8);
        return 0;
    case PG_FEEL:
        if (i == 0u) feel_inst = (uint32_t)wrapi((int32_t)feel_inst + e, 4);
        else if (i == 3u) set.fills = (uint8_t)clampi((int32_t)set.fills + e * 4, 0, 127);
        else {
            uint32_t k0 = feel_inst ? feel_inst - 1u : 0u, k1 = feel_inst ? feel_inst - 1u : 2u, k, nv = (uint32_t)clampi((int32_t)set.feel[k0 * 2u + i - 1u] + e * 4, 0, 127);
            if (nv > 60u && nv < 68u) nv = 64;  /* (the middle holds) */
            for (k = k0; k <= k1; k++) set.feel[k * 2u + i - 1u] = (uint8_t)nv;
        }
        return 0;
    case PG_PAT:
        if (i == 3u) { pat_bar = (uint32_t)wrapi((int32_t)pat_bar + e, 4); return 0; }
        {
            uint32_t st = pat_bar * 16u + pat_cur;
            if (pat_inst == 0u) {
                if (i == 0u) pat_lane = (uint32_t)clampi((int32_t)pat_lane + e, 0, (int32_t)NDL - 1);
                else if (i == 1u) {
                    pat_lvl = (uint32_t)clampi((int32_t)pat_lvl + e, 1, 3);
                    if (upat.d[st] >> (2u * pat_lane) & 3u) { upat.d[st] = (upat.d[st] & ~(3u << (2u * pat_lane))) | pat_lvl << (2u * pat_lane); pat_dirty = 1; }
                } else pat_cur = (uint32_t)wrapi((int32_t)pat_cur + e, 16);
            } else {
                uint8_t (*a)[2] = pat_inst == 1u ? upat.b : upat.c;
                if (i == 0u) {
                    pat_row[pat_inst] = (uint32_t)clampi((int32_t)pat_row[pat_inst] + e, 0, pat_inst == 1u ? 9 : 7);
                    if (a[st][0] & 15u) { a[st][0] = (uint8_t)((a[st][0] & 0xF0u) | (pat_inst == 1u ? pat_tone : pat_voice)); pat_dirty = 1; }
                } else if (i == 1u) {
                    pat_lvl = (uint32_t)clampi((int32_t)pat_lvl + e, 1, 3);
                    if (a[st][0] & 15u) { a[st][0] = (uint8_t)((a[st][0] & 15u) | pat_lvl << 4); pat_dirty = 1; }
                } else {
                    pat_len = (uint32_t)clampi((int32_t)pat_len + e, 1, 16);
                    if (a[st][0] & 15u) { a[st][1] = (uint8_t)pat_len; pat_dirty = 1; }
                }
            }
        }
        return 0;
    case PG_KEYS:
        if (i == 0u) set.kplay = (uint8_t)(e > 0);
        else if (i == 1u) set.ksnap = (uint8_t)(e > 0);
        else if (i == 2u) set.klatch = (uint8_t)(e > 0);
        else set.flour = (uint8_t)clampi((int32_t)set.flour + e, 0, 3);
        return 0;
    case PG_BAND:
        if (i == 0u) set.midich = (uint8_t)clampi((int32_t)set.midich + e, 0, 16);
        else if (i == 1u) set.swing = (uint8_t)wrapi((int32_t)set.swing + e, 3);
        else if (i == 2u) set.click = (uint8_t)(e > 0);
        return 0;
    }
    if (v) *v = (uint8_t)clampi((int32_t)*v + e * 4, 0, 127);
    return 0;
}

/* ---- the pattern pages (ARP: drums, bass, chords): the 16 lower keys are the 16ths of the bar shown; a tap writes or
 * clears a step. They start from the groove's own lane (on the 16ths), and are yours from the first change on */
static const char *const DRUM_NAME[NDL] = {"kick", "snare", "clap", "hat", "open hat", "tom", "rim", "cowbell", "crash", "ride", "conga", "shaker", "clave"};
static const char *const TONE_NAME[11] = {"-", "root", "fifth", "octave", "third", "seventh", "walk in", "second", "sixth", "fourth", "low fifth"};
static const char *const VOICE_NAME[9] = {"-", "full chord", "shell", "power", "top notes", "root", "third", "fifth", "octave"};
static void pat_from_groove(uint32_t inst)
{
    const cj_groove_t *g = &CJ_GROOVE[set.grv % CJ_NGROOVE];
    uint32_t l, i, st;
    if (inst == 0u) {
        for (st = 0; st < 64u; st++) upat.d[st] = 0;
        for (l = CL_DRUMS; l <= CL_PERC; l++)
            for (i = 0; i < g->evn[l]; i++) {
                uint32_t w = CJ_EV[g->ev0[l] + i], t = w & 1023u, v = ((w >> 10) & 63u) * 2u, ln = w >> 24 & 15u, lv = v < 56u ? 1u : v < 100u ? 2u : 3u;
                if (t >= 384u) break;
                st = ((t + 3u) / 6u) & 63u;
                if ((upat.d[st] >> (2u * ln) & 3u) < lv) upat.d[st] = (upat.d[st] & ~(3u << (2u * ln))) | lv << (2u * ln);
            }
        return;
    }
    {
        uint8_t (*a)[2] = inst == 1u ? upat.b : upat.c;
        l = inst == 1u ? CL_BASS : CL_COMP;
        for (st = 0; st < 64u; st++) a[st][0] = a[st][1] = 0;
        for (i = 0; i < g->evn[l]; i++) {
            uint32_t w = CJ_EV[g->ev0[l] + i], t = w & 1023u, v = ((w >> 10) & 63u) * 2u, what = w >> 24, len = (w >> 16) & 127u, lv = v < 56u ? 1u : v < 100u ? 2u : 3u, x;
            if (t >= 384u) break;
            if (len >= 96u) len = 96u + (len - 96u) * 24u;
            len = (len + 3u) / 6u; len = len < 1u ? 1u : len > 16u ? 16u : len;
            st = ((t + 3u) / 6u) & 63u;
            if (inst == 1u) x = (what & 15u) ? (what & 15u) : 1u;
            else x = !what ? 1u : !(what & (what - 1u)) ? ((what & 1u) ? 5u : (what & 2u) ? 6u : (what & 4u) ? 7u : 8u) : (what & 8u) ? 2u : !(what & 1u) ? 4u : !(what & 2u) ? 3u : 1u;
            a[st][0] = (uint8_t)(x | lv << 4); a[st][1] = (uint8_t)len;
        }
    }
}
static void pat_enter(uint32_t inst)
{
    pat_inst = inst; pat_cur = 0;
    if (!(upat.on >> inst & 1u)) pat_from_groove(inst);
}
static void pat_keys(uint32_t d)                /* the keys on a pattern page */
{
    uint32_t k, st, bit = 1u << pat_inst, i, base = pat_bar * 16u;
    for (k = 0; k < 27u; k++) {
        if (!(d >> k & 1u)) continue;
        if (k < 16u) {                          /* a step: written, or cleared */
            st = base + k; pat_cur = k;
            if (pat_inst == 0u) {
                if (upat.d[st] >> (2u * pat_lane) & 3u) upat.d[st] &= ~(3u << (2u * pat_lane));
                else upat.d[st] |= pat_lvl << (2u * pat_lane);
            } else {
                uint8_t (*a)[2] = pat_inst == 1u ? upat.b : upat.c;
                if ((a[st][0] & 15u) == (pat_inst == 1u ? pat_tone : pat_voice)) a[st][0] = 0;   /* (on another row: it moves here) */
                else { a[st][0] = (uint8_t)((pat_inst == 1u ? pat_tone : pat_voice) | pat_lvl << 4); a[st][1] = (uint8_t)pat_len; }
            }
            upat.on |= (uint8_t)bit; pat_dirty = 1;
        } else if (k < 20u) pat_bar = k - 16u;  /* the bar shown */
        else if (k == 23u || k == 24u) {        /* this bar into the next one, or into all four */
            for (i = 0; i < 4u; i++) {
                uint32_t to = k == 23u ? (pat_bar + 1u) & 3u : i, j;
                if (to != pat_bar)
                    for (j = 0; j < 16u; j++) {
                        if (pat_inst == 0u) upat.d[to * 16u + j] = (upat.d[to * 16u + j] & ~(3u << (2u * pat_lane))) | (upat.d[base + j] & (3u << (2u * pat_lane)));
                        else if (pat_inst == 1u) { upat.b[to * 16u + j][0] = upat.b[base + j][0]; upat.b[to * 16u + j][1] = upat.b[base + j][1]; }
                        else { upat.c[to * 16u + j][0] = upat.c[base + j][0]; upat.c[to * 16u + j][1] = upat.c[base + j][1]; }
                    }
                if (k == 23u) break;
            }
            upat.on |= (uint8_t)bit; pat_dirty = 1;
        } else if (k == 25u) {                  /* this bar cleared (the drums: the drum shown) */
            for (i = 0; i < 16u; i++) {
                if (pat_inst == 0u) upat.d[base + i] &= ~(3u << (2u * pat_lane));
                else if (pat_inst == 1u) upat.b[base + i][0] = 0;
                else upat.c[base + i][0] = 0;
            }
            upat.on |= (uint8_t)bit; pat_dirty = 1;
        } else if (k == 26u) {                  /* back to the groove's own */
            upat.on &= (uint8_t)~bit; pat_dirty = 1;
            pat_from_groove(pat_inst);
        }
    }
}
#define PAT_X 62
#define PAT_Y (Y_STAGE + 24)
#define PAT_CW 11
static int32_t pat_rows(void) { return pat_inst == 0u ? (int32_t)NDL : pat_inst == 1u ? 10 : 8; }
static int32_t pat_rh(void) { return pat_inst == 0u ? 12 : pat_inst == 1u ? 15 : 19; }
static void pat_playhead(void)                  /* the step the band is on: a coral dash under the grid (drawn alone: 16 times a bar) */
{
    int32_t y = PAT_Y + pat_rows() * pat_rh() + 2, k;
    paper(0, y, 240, 4);
    for (k = 0; k < 16; k += 4) box(PAT_X + k * PAT_CW + 4, y + 1, 2, 2, INK_SOFT);
    if (ui_run && ui_pstep / 16u == pat_bar) box(PAT_X + (int32_t)(ui_pstep & 15u) * PAT_CW, y, PAT_CW - 1, 3, CORAL);
}
static void draw_pat(void)
{
    static const char *const WHO[3] = {"drums", "bass", "chords"};
    char s[40];
    int32_t rows = pat_rows(), rh = pat_rh(), k, r, tx;
    uint32_t base = pat_bar * 16u, mine = upat.on >> pat_inst & 1u;
    paper(0, Y_STAGE, 240, H_PAGE);
    tx = txt(&CAV_M, 10, Y_STAGE, WHO[pat_inst % 3u], CORAL);
    txt(&CAV_S, tx + 8, Y_STAGE + 6, mine ? "yours" : "the groove's", mine ? INK : INK_SOFT);
    for (k = 0; k < 4; k++) {                   /* the four bars: the one shown inked, the one playing dotted */
        int32_t x = 180 + k * 14, y = Y_STAGE + 8;
        box(x, y, 11, 11, (uint32_t)k == pat_bar ? CORAL : PAPER3);
        if (ui_run && ui_pstep / 16u == (uint32_t)k) box(x + 4, y + 4, 3, 3, (uint32_t)k == pat_bar ? FOAM : INK);
    }
    for (k = 0; k < 16; k += 4) box(PAT_X + k * PAT_CW - 1, PAT_Y, PAT_CW, rows * rh, PAPER2);   /* the beats */
    box(2, PAT_Y + (int32_t)pat_row[pat_inst] * rh, 236, rh - 1, PAPER3);   /* the row in hand */
    for (r = 0; r < rows; r++) {
        int32_t y = PAT_Y + r * rh;
        uint32_t sel = (uint32_t)r == pat_row[pat_inst];
        txt(&CAV_S, 4, y + (rh - 14) / 2 - 4, pat_inst == 0u ? DRUM_NAME[r] : pat_inst == 1u ? TONE_NAME[BROW[r]] : VOICE_NAME[VROW[r]], sel ? INK : INK_SOFT);
        for (k = 0; k < 16; k++) {
            int32_t cx = PAT_X + k * PAT_CW + PAT_CW / 2 - 1, cy = y + rh / 2 - 1;
            uint32_t lv = 0, len = 1;
            if (pat_inst == 0u) lv = upat.d[base + (uint32_t)k] >> (2u * (uint32_t)r) & 3u;
            else {
                const uint8_t (*a)[2] = pat_inst == 1u ? upat.b : upat.c;
                if ((a[base + (uint32_t)k][0] & 15u) == (pat_inst == 1u ? BROW[r] : VROW[r])) { lv = a[base + (uint32_t)k][0] >> 4 & 3u; if (!lv) lv = 2; len = a[base + (uint32_t)k][1] ? a[base + (uint32_t)k][1] : 1u; }
            }
            if (!lv) { px_set(cx, cy, sel ? INK_SOFT : PAPER3); continue; }
            if (pat_inst == 0u) { int32_t sz = lv == 1u ? 4 : lv == 2u ? 6 : 8; box(cx - sz / 2 + 1, cy - sz / 2 + 1, sz, sz, sel ? INK : mix565(SEA_D, INK, 5)); }
            else {
                int32_t w = (int32_t)len * PAT_CW - 2, h = lv == 1u ? 5 : lv == 2u ? 8 : 11;
                if (PAT_X + k * PAT_CW + w > PAT_X + 16 * PAT_CW) w = PAT_X + 16 * PAT_CW - (PAT_X + k * PAT_CW) - 1;
                box(PAT_X + k * PAT_CW, cy - h / 2 + 1, w, h, sel ? INK : mix565(SEA_D, INK, 5));
            }
        }
        if (sel) {                              /* the step in hand: a coral frame */
            int32_t x = PAT_X + (int32_t)pat_cur * PAT_CW - 1;
            box(x, y, PAT_CW, 1, CORAL); box(x, y + rh - 2, PAT_CW, 1, CORAL); box(x, y, 1, rh - 1, CORAL); box(x + PAT_CW - 1, y, 1, rh - 1, CORAL);
        }
    }
    pat_playhead();
    put(s, pat_inst == 0u ? "1 drum  2 level  3 step  4 bar" : "1 row  2 level  3 length  4 bar");
    txt(&CAV_S, 10, PAT_Y + rows * rh + 5, s, INK_SOFT);
}

/* HOME on the jam screen: the map of the panel, handwritten; any button: back */
static void draw_help(void)
{
    static const char *const L[15][2] = {
        {"PLAY", "band on / off"}, {"PRESETS", "the genre"}, {"EDIT", "dice: new chords"}, {"SEQ", "endless"},
        {"ALGORITHM", "chord library"}, {"SELECT / SEL", "key / mode"}, {"KNOBS 1-4", "patterns, groove, tempo"},
        {"ENV / FX", "sound / effects"}, {"LFO / GLO", "mix / feel, band"}, {"REC / SAVE", "write / keep"},
        {"ARP", "edit the patterns"}, {"keys", "chords left, melody right"},
        {"ARP: keys 1-16", "the bar's steps"}, {"ARP: 17-20, 24, 25", "bar, copy, all"}, {"ARP: 26, 27", "clear, groove's own"},
    };
    uint32_t i;
    paper(0, 0, 240, 240);
    wash(48, 26, 44, 20, GENRE_WASH[set.genre % 17u], 3);
    spr(&ic_sunflower, 192, 2);
    txt(&CAV_M, 10, 6, "how to play", CORAL);
    for (i = 0; i < 15u; i++) {
        int32_t y = 34 + (int32_t)i * 13;
        txt(&CAV_S, 10, y, L[i][0], INK);
        txt(&CAV_S, 232 - txt_w(&CAV_S, L[i][1]), y, L[i][1], INK_SOFT);
    }
}
static void draw_splash(uint32_t frame)         /* at power-on: the name, the twelve fruits, one hopping after another */
{
    uint32_t i;
    paper(0, 0, 240, 240);
    wash(120, 64, 100, 42, GENRE_WASH[0], 1);
    wash(150, 70, 60, 30, GENRE_WASH[5], 2);
    txt(&CAV_L, 120 - txt_w(&CAV_L, "Chord Jam") / 2, 36, "Chord Jam", INK);
    spr(&ic_sunflower, 16, 14);
    for (i = 0; i < 12u; i++) {
        int32_t x = 6 + (int32_t)(i % 6u) * 38, y = (i < 6u ? 116 : 166) - ((frame / 2u) % 12u == i ? 6 : 0);
        spr(FRUIT_SMALL[(i * 7u) % 12u][0], x, y);
    }
    txt(&CAV_S, 120 - txt_w(&CAV_S, "for the FM-1, v" APP_VER) / 2, 206, "for the FM-1, v" APP_VER, INK_SOFT);
}

static void draw_stage_body(void);
static void draw_stage(void)
{
    if (page == PG_PAT) { draw_pat(); return; }
    if (page) { draw_page(); return; }
    draw_stage_body();
    an_draw();
}
static void draw_stage_body(void)
{
    char s[40], *p;
    uint32_t i;
    int32_t x;
    paper(0, Y_STAGE, 240, H_STAGE);
    wash(FRUIT_X + 30, FRUIT_Y + 30, 44, 36, GENRE_WASH[set.genre % 17u], set.genre);   /* the genre's watercolour */
    draw_fruit(shown_sl, shown_sing, shown_sing ? 3 : 0);
    chord_name(shown_sl, s);
    txt(txt_w(&CAV_L, s) > 150 ? &CAV_M : &CAV_L, 84, Y_STAGE - 2, s, ink_of(slot_root(shown_sl)));
    numeral(shown_sl, s);
    x = txt(&CAV_M, 88, Y_STAGE + 44, s, CORAL);
    if (shown_next != 0xFFFFu) {                /* what comes next: the practice line */
        p = put(s, "next "); chord_name(shown_next, p);
        x = txt(&CAV_S, x + 12, Y_STAGE + 50, s, INK_SOFT);
    }
    if (ui_run && (set.arr || set.endless)) {   /* where the song is: verse, lift, chorus ... */
        const char *r = ROLE_NAME[ui_role % R_N];
        int32_t rx = 232 - txt_w(&CAV_S, r);
        if (rx > x + 6) txt(&CAV_S, rx, Y_STAGE + 50, r, mix565(CORAL, INK, 5));
    }
    if (toast[0] && fm1_ms < toast_until) {     /* a note for a moment, where the band is written */
        int32_t w = txt_w(&CAV_S, toast) + (toast_ic ? 26 : 0), tx = 120 - w / 2;
        if (toast_ic) { spr(toast_ic, tx, Y_STAGE + 70); tx += 26; }
        txt(&CAV_S, tx, Y_STAGE + 70, toast, CORAL);
    } else {                                    /* the band: chords, bass, drums, what they play */
        const char *nm[3];
        const cj_sprite_t *ic[3];
        char g[24];
        const cj_groove_t *gr = &CJ_GROOVE[set.grv % CJ_NGROOVE];
        uint32_t gk;
        for (gk = 0; gk < 15u && gr->name[gk]; gk++) g[gk] = gr->name[gk];   /* the groove's own name */
        g[gk] = 0;
        nm[0] = set.cpat == 5u ? CSND[set.csnd % NCSND].name : CPAT_NAME[set.cpat % NCPAT];
        nm[1] = BPAT_NAME[set.bpat % NBPAT]; nm[2] = g;
        {
            uint32_t en = CSND[set.csnd % NCSND].eng;
            ic[0] = en == E_WHEEL ? &ic_organ : en == OWN_STRING || CSND[set.csnd % NCSND].pre == 8u ? &ic_guitar : &ic_piano;
        }
        ic[1] = &ic_bass; ic[2] = &ic_drums;
        for (i = 0; i < 3u; i++) {
            int32_t xx = 8 + (int32_t)i * 78, on = (mutes >> i) & 1u;
            char t[24];
            uint32_t j;
            for (j = 0; j < 23u && nm[i][j]; j++) t[j] = nm[i][j];
            t[j] = 0;
            while (j > 2u && txt_w(&CAV_S, t) > (i == 2u ? 44 : 52)) t[--j] = 0;   /* (a long name, cut to its room) */
            spr(ic[i], xx, Y_STAGE + 72);
            txt(&CAV_S, xx + 24, Y_STAGE + 70, t, on ? INK : INK_SOFT);
            if (!on) pen(xx - 1, Y_STAGE + 82, xx + 21, Y_STAGE + 76, CORAL, i + 7u);   /* struck out: resting */
        }
    }
}

static void draw_isle(void)
{
    int32_t x, y, i;
    uint32_t playing = ui_run ? ui_slot : ~0u;
    paper(0, Y_ISLE, 240, H_ISLE);
    for (x = 4; x < 236; x++) {                 /* a sand bank, watercolour-ish, inked along the top */
        int32_t e = x < 30 ? 30 - x : x > 210 ? x - 210 : 0;
        int32_t top = Y_ISLE + 30 + (SN((uint32_t)x * 9000000u) >> 14) + (SN((uint32_t)x * 23000000u + 7u) >> 15) + e * e / 40;
        int32_t bot = Y_ISLE + 56 - e * e / 90;
        for (y = top; y < bot; y++)
            px_set(x, y, y > bot - 6 ? SAND_D : (hash2((uint32_t)x, (uint32_t)y) & 15u) == 0u ? SAND_D : SAND);
        if (top < bot) { px_blend(x, top, INK, 11); px_blend(x, top + 1, INK, 4); }
    }
    for (i = 0; i < 8; i++) {
        int32_t pitch = set.len > 4u ? 29 : 228 / (int32_t)(set.len ? set.len : 1u), cx;
        if (pitch > 57) pitch = 57;
        cx = 120 - pitch * (int32_t)(set.len < 8u ? set.len : 8u) / 2 + i * pitch + pitch / 2;
        if (i >= (int32_t)set.len) cx = 4 + i * 29 + 14;
        if (i < (int32_t)set.len) {
            char s[12];
            uint32_t sl = set.slot[i];
            int32_t lift = (uint32_t)i == playing ? 5 : 0;
            spr(FRUIT_SMALL[slot_root(sl)][slot_minor(sl) ? 1u : 0u], cx - 14, Y_ISLE + 6 - lift);
            {                                   /* (many slots: the names on two rows, every other one lower) */
                int32_t stag = set.len > 5u, room = stag ? 2 * pitch - 6 : pitch - 2, ly = Y_ISLE + (stag ? ((i & 1) ? 41 : 29) : 35);
                chord_name(sl, s);
                if (txt_w(&CAV_S, s) > room) chord_short(sl, s);
                txt(&CAV_S, cx - txt_w(&CAV_S, s) / 2, ly, s, write_on && (uint32_t)i == cursor ? CORAL : INK);
            }
            if ((uint32_t)i == playing) {       /* the one playing: lifted, with beat marks, the bar's progress under it */
                int32_t q = beat_now < 4u ? (int32_t)beat_now + 1 : 0;
                pen(cx - 13, Y_ISLE + 10, cx - 10, Y_ISLE + 13, CORAL, 5);
                pen(cx + 10, Y_ISLE + 13, cx + 13, Y_ISLE + 10, CORAL, 6);
                if (q && !write_on) pen(cx - 12, Y_ISLE + 56, cx - 12 + q * 6, Y_ISLE + 56, CORAL, 7);
            }
            if (write_on && (uint32_t)i == cursor) pen(cx - 11, Y_ISLE + 55, cx + 11, Y_ISLE + 54, CORAL, 9);
        } else {                                /* a pebble: a slot not in the loop */
            for (y = -2; y <= 2; y++)
                for (x = -5; x <= 5; x++)
                    if (x * x * 4 + y * y * 25 <= 100) px_set(cx + x, Y_ISLE + 44 + y, (x + y) > 1 ? SAND_D : PAPER3);
        }
    }
}

static void draw_sea(uint32_t phase)
{
    int32_t x, y, w, bx = (int32_t)((fm1_ms / 140u) % 320u) - 40;   /* the boat: across in ~45 s */
    paper(0, Y_SEA, 240, H_SEA);
    for (x = 0; x < 240; x++) {
        int32_t top = Y_SEA + 6 + (SN((uint32_t)x * 15000000u + phase * 40000000u) >> 14);
        for (y = top; y < 240; y++) px_set(x, y, y < top + 10 ? SEA_L : SEA);
        px_set(x, top, FOAM); px_set(x, top + 1, FOAM);
    }
    for (w = 0; w < 3; w++) {                   /* ink waves, dashed, drifting with the beat */
        int32_t y0 = Y_SEA + 20 + w * 11;
        for (x = 0; x < 240; x++) {
            uint32_t u = (uint32_t)(x + (int32_t)phase * (w & 1 ? 3 : -2) + w * 37 + 480);
            if ((u % 26u) < 13u) px_blend(x, y0 + (SN(u * 165191049u) >> 14), SEA_D, 13);
        }
    }
    if (bx > -16 && bx < 256) {                 /* (behind the island: it is drawn after) */
        int32_t by = Y_SEA + 22 + (SN((uint32_t)bx * 15000000u + phase * 40000000u) >> 13);
        boat(bx, by);
    }
    spr(&sp_island, 168, 240 - (int32_t)sp_island.h);
}

/* ======================================================================== the main loop */
static uint32_t idle_ok;
static void midi_poll(uint32_t notes_only);
static void app_idle(void) { if (idle_ok) midi_poll(1); }

static void send_cmd(uint32_t cmd, const uint8_t *notes, uint32_t n, uint32_t a)
{
    cmd_t *c = &cq[cq_w % 32u];
    uint32_t i;
    if (cq_w - cq_r >= 32u) return;
    c->cmd = (uint8_t)cmd; c->n = (uint8_t)n; c->a = (uint8_t)a;
    for (i = 0; i < 6u; i++) c->note[i] = notes ? notes[i] : 0;
    cq_w++;
}
static void live_send_as(uint32_t sl, uint32_t cmd)
{
    chord_t c;
    uint8_t nt[6];
    uint32_t i;
    chord_build(sl, &c);
    for (i = 0; i < 5u; i++) nt[i] = c.note[i];
    nt[5] = c.bass;
    send_cmd(cmd, nt, c.n, c.third | (uint32_t)c.minor << 4);
}
static void live_send(uint32_t sl) { live_send_as(sl, CMD_LIVE_ON); }
static uint32_t mel_slide;                      /* the next melody note slides in from this many half steps below (KEYS: melody) */
static void mel_note(uint32_t on, uint32_t note)
{
    uint8_t nt[6] = {(uint8_t)note, 0, 0, 0, 0, 0};
    send_cmd(on ? CMD_MEL_ON : CMD_MEL_OFF, nt, 1, on ? mel_slide : 0u);
    mel_slide = 0;
}
/* a black chord key alone: a chord the key borrows (semitones above the tonic << 5 | quality), by mode; F#3 G#3 A#3 C#4 D#4 */
static const uint16_t BORROW[4][5] = {
    {3 << 5 | Q_MAJ, 5 << 5 | Q_MIN, 8 << 5 | Q_MAJ, 10 << 5 | Q_MAJ, 4 << 5 | Q_7},   /* major: bIII iv bVI bVII III7 */
    {1 << 5 | Q_MAJ, 5 << 5 | Q_MAJ, 7 << 5 | Q_7, 0 << 5 | Q_MAJ, 2 << 5 | Q_MIN},    /* minor: bII IV V7 I ii */
    {1 << 5 | Q_MAJ, 5 << 5 | Q_MIN, 7 << 5 | Q_7, 0 << 5 | Q_MAJ, 8 << 5 | Q_MAJ},    /* dorian: bII iv V7 I bVI */
    {3 << 5 | Q_MAJ, 5 << 5 | Q_MIN, 8 << 5 | Q_MAJ, 7 << 5 | Q_MAJ, 4 << 5 | Q_7},    /* mixolydian: bIII iv bVI V III7 */
};
/* MIDI in plays the melody voice (kit_midi.h: the channel and the pedal are applied) */
#define MIDI_NOTE(on, note, vel) mel_note((on) && (vel), note)
#define MIDI_PANIC() send_cmd(CMD_PANIC, 0, 0, 0)
#include "kit_midi.h"


static void groove_sounds(void)                 /* the groove's own band */
{
    const cj_groove_t *g = &CJ_GROOVE[set.grv % CJ_NGROOVE];
    set.csnd = g->snd[0]; set.bsnd = g->snd[1]; set.psnd = g->snd[2]; set.lsnd = g->snd[3]; set.kit = g->snd[4];
}
static void set_defaults(void)
{
    static const uint16_t D[4] = {0 << 5 | Q_MAJ, 7 << 5 | Q_MAJ, 9 << 5 | Q_MIN, 5 << 5 | Q_MAJ};   /* I V vi IV */
    uint32_t i;
    set.ver = SET_VER; set.key = 0; set.mode = 0; set.tempo = 102; set.genre = 0; set.grv = CJ_GENRE[0].groove; set.groove_old = 0;
    set.cpat = 5; set.bpat = 3; set.mutes = 7; set_ring_to(100); set.endless = 0; set.oct = 0; set.len = 4; set.squash1 = 0;
    set.prog = 0xFFFFu;
    for (i = 0; i < 8u; i++) set.slot[i] = D[i & 3u];
    set.rev = 50; set.rsize = 60; set.dly = 30; set.dtime = 1; set.vc = 118; set.vb = 100; set.vd = 88; set.vl = 100;
    set.midich = 0; set.swing = 0; set.rounds = 2; set.click = 0; set.vp = 76; set.vr = 86; set.hum = 40; set.tone = 0;
    set.arr = 1; set.variety = 3; set.tune = 2; set.spare = 0;
    for (i = 0; i < 6u; i++) set.feel[i] = 64;
    set.fills = 64; set.spare2 = 0; set.kplay = 0; set.ksnap = 0; set.klatch = 0; set.flour = 0;
    groove_sounds();
    set.tempo = CJ_GROOVE[set.grv].bpm;
}
static void set_from_v4(void)                   /* the earlier settings (already in `set`): the new band's, the rest kept */
{
    set.ver = SET_VER;
    if (set.genre >= CJ_NGENRE) set.genre = 0;
    set.grv = CJ_GENRE[set.genre].groove; set.groove_old = 0; set.prog = 0xFFFFu;   /* (the library is another one: the island stays, its place in the list does not) */
    set.cpat = 5; set.bpat = 3; set.arr = 1; set.variety = 3; set.tune = 2; set.spare = 0; set.vr = 86;
    if (set.vp > 78u) set.vp = 78;
    set.feel[0] = set.feel[1] = set.feel[2] = set.feel[3] = set.feel[4] = set.feel[5] = 64; set.fills = 64; set.spare2 = 0;
    set.kplay = 0; set.ksnap = 0; set.klatch = 0; set.flour = 0;
    set.mutes |= 7u;
    groove_sounds();
}
static void set_check(void)
{
    uint32_t i;
    if (set.key > 11u) set.key = 0;
    if (set.mode > 3u) set.mode = 0;
    if (set.tempo < 40u || set.tempo > 240u) set.tempo = 102;
    if (set.genre >= CJ_NGENRE) set.genre = 0;
    if (set.grv >= CJ_NGROOVE) set.grv = CJ_GENRE[set.genre].groove;
    if (set.variety < 1u || set.variety > 5u) set.variety = 3;
    if (set.tune > 2u) set.tune = 2;
    set.arr &= 1u; set.mutes |= 1u; set.spare &= 1u;
    for (i = 0; i < 6u; i++) if (set.feel[i] > 127u) set.feel[i] = 64;
    if (set.fills > 127u) set.fills = 64;
    set.kplay &= 1u; set.ksnap &= 1u; set.klatch &= 1u; set.flour &= 3u;
    if (set.cpat >= NCPAT) set.cpat = 5;
    if (set.bpat >= NBPAT) set.bpat = 3;
    if (set.csnd >= NCSND) set.csnd = 0;
    if (set.bsnd >= NBSND) set.bsnd = 0;
    if (set.lsnd >= NLSND) set.lsnd = 0;
    if (set.kit >= NKIT) set.kit = 0;
    if (set.psnd >= NPSND) set.psnd = 0;
    if (set.vp > 127u) set.vp = 90;
    if (set.vr > 127u) set.vr = 60;
    if (set.hum > 127u) set.hum = 40;
    set.endless &= 1u; set.click &= 1u;
    if (set.len < 1u || set.len > 8u) set.len = 4;
    if ((int8_t)set.oct < -2 || (int8_t)set.oct > 2) set.oct = 0;
    if (set.rev > 127u) set.rev = 50;
    if (set.rsize > 127u) set.rsize = 60;
    if (set.dly > 127u) set.dly = 30;
    if (set.dtime > 3u) set.dtime = 1;
    if (set.vc > 127u) set.vc = 100;
    if (set.vb > 127u) set.vb = 100;
    if (set.vd > 127u) set.vd = 100;
    if (set.vl > 127u) set.vl = 100;
    if (set.midich > 16u) set.midich = 0;
    if (set.swing > 2u) set.swing = 0;
    if (set.rounds < 1u || set.rounds > 8u) set.rounds = 2;
    for (i = 0; i < 8u; i++) if ((set.slot[i] & 31u) >= NQ || (set.slot[i] >> 5) > 11u) set.slot[i] = 0;
}
static void start_refresh(void);
static void apply_set(void)                     /* the settings -> the ISR's view (not the island: see isle_*) */
{
    static const uint8_t DT[4][2] = {{1, 2}, {3, 4}, {1, 1}, {3, 8}};   /* the delay: 1/8, 1/8 dotted, 1/4, 1/16 dotted */
    uint32_t sw = CJ_GROOVE[set.grv % CJ_NGROOVE].swing, beat = 2646000u / (set.tempo < 40u ? 40u : set.tempo);
    cpat = set.cpat; bpat = set.bpat; groove = set.grv; csnd = set.csnd; bsnd = set.bsnd; lsnd = set.lsnd; kit = set.kit;
    psnd = set.psnd; vol_p = (int32_t)set.vp * 258; vol_r = (int32_t)set.vr * 258; hum = set.hum;
    {                                           /* the master: squash 0..127 (0 = off), low end / top end 0..15 */
        uint32_t sq = set_squash(), lo = set_low(), hi = set_high();
        cmp_thr = sq ? 24000 - (int32_t)sq * 150 : 50000;
        cmp_mk = 16384 + (int32_t)sq * 125;
        eq_lo = (int32_t)lo * 3000;             /* 0 .. +6.6 dB at 14 */
        eq_hi = (int32_t)(hi > 10u ? 10u : hi) * 1900;   /* 0 .. -7.5 dB at 10 */
    }
    mutes = (set.mutes & 1u) | (set.vb ? 2u : 0u) | (set.vd ? 4u : 0u);
    ring = set_ring();
    clk_tempo = set.tempo;
    if (set.swing == 1u) sw = 0;                /* straight */
    else if (set.swing == 2u) sw = sw ? sw + 12u : 24u;   /* lazy */
    swing_fr = sw * frames_per_step() / 100u;
    vol_c = (int32_t)set.vc * 258; vol_b = (int32_t)set.vb * 258; vol_d = (int32_t)set.vd * 258; vol_l = (int32_t)set.vl * 258;
    rev_ret = (int32_t)set.rev * 150; rev_size = 25000 + (int32_t)set.rsize * 50;
    dly_ret = (int32_t)set.dly * 150; dly_fr = beat * DT[set.dtime & 3u][0] / DT[set.dtime & 3u][1];
    click_on = set.click;
    midi_ch = set.midich;
    spk_on = !set.spare;                        /* (stored as "flat": 0, the default, is BASS+) */
    feel_e[0] = set.feel[0]; feel_c[0] = set.feel[1]; feel_e[1] = set.feel[2]; feel_c[1] = set.feel[3]; feel_e[2] = set.feel[4]; feel_c[2] = set.feel[5];
    start_refresh();
}
/* ---- the song. What is queued for the band is kept here as well (nxt), and becomes `set` when the band takes it */
static struct { uint16_t slot[8], grv, prog; uint8_t len, mode, key, genre, csnd, bsnd, psnd, lsnd, kit, tempo, rev, dly, role; char toast[48]; } nxt;
enum { W_V, W_C, W_B };
#define FE(role, which) ((role) | (which) << 4)
static const uint8_t FORMS[6][7] = {            /* a part by its mood: n, then role | whose chords << 4 */
    {4, FE(R_INTRO, W_V), FE(R_BRIDGE, W_B), FE(R_BREAK, W_B), FE(R_INTRO, W_V)},
    {3, FE(R_VERSE, W_V), FE(R_BRIDGE, W_B), FE(R_VERSE, W_V)},
    {3, FE(R_BRIDGE, W_B), FE(R_VERSE, W_V), FE(R_CHORUS, W_C)},
    {4, FE(R_VERSE, W_V), FE(R_CHORUS, W_C), FE(R_VERSE, W_V), FE(R_CHORUS, W_C)},
    {6, FE(R_VERSE, W_V), FE(R_PRE, W_V), FE(R_CHORUS, W_C), FE(R_VERSE, W_V), FE(R_PRE, W_V), FE(R_CHORUS, W_C)},
    {5, FE(R_CHORUS, W_C), FE(R_VERSE, W_V), FE(R_CHORUS, W_C), FE(R_BRIDGE, W_B), FE(R_CHORUS, W_C)},
};
static const uint8_t MOODS[8] = {1, 3, 4, 5, 2, 0, 3, 5};   /* the wave: it climbs to a peak, eases off, a quiet part in eight */
static const char *const MOOD_NAME[6] = {"quiet", "settling in", "easing off", "flowing", "building", "at its peak"};
static const uint8_t LOOPF[8] = {R_CHORUS, R_VERSE, R_PRE, R_CHORUS, R_BRIDGE, R_CHORUS, R_VERSE, R_VERSE};   /* one island as a song */
static struct {
    uint8_t on, mood_i, part, pos, nform, era, sig, home_sig, loop_pos, role, role_q, genre, tempo, rev, dly, snd[5];
    uint8_t form[6];
    uint16_t grv, recent[6];
    uint32_t seed, nrec;
    struct { uint16_t slot[8], prog; uint8_t len, mode, key; } isl[3];
} dir;
static set_t home;                              /* the jam as it was when endless began: it comes back when it stops */
static uint32_t sec_rounds(uint32_t len) { uint32_t r = set.rounds ? set.rounds : 1u; return len <= 4u ? r : (r + 1u) / 2u; }
static void sect_of(sect_t *s, uint32_t role, uint32_t fill)   /* from `nxt` */
{
    s->groove = nxt.grv; s->csnd = nxt.csnd; s->bsnd = nxt.bsnd; s->psnd = nxt.psnd; s->lsnd = nxt.lsnd; s->kit = nxt.kit;
    s->role = (uint8_t)role; s->fill = (uint8_t)fill; s->key = nxt.key; s->mode = nxt.mode; s->rounds = (uint8_t)sec_rounds(nxt.len);
    s->tune = set.tune; s->arr = (uint8_t)(set.arr | set.endless); s->mach = GFAM[nxt.genre % CJ_NGENRE] == 3u; s->seed = dir.seed;
}
static void band_service(void)                  /* (host tests: the synthesised kit, the FM patches alone) */
{
#ifdef DINGHY_HOST
    kit_synth = getenv("CJ_KIT_SYNTH") != 0;
    wave_off = getenv("CJ_WAVE_OFF") != 0;
#endif
}
static void nxt_from_set(void)
{
    uint32_t i;
    for (i = 0; i < 8u; i++) nxt.slot[i] = set.slot[i];
    nxt.grv = set.grv; nxt.prog = set.prog; nxt.len = set.len; nxt.mode = set.mode; nxt.key = set.key; nxt.genre = set.genre;
    nxt.csnd = set.csnd; nxt.bsnd = set.bsnd; nxt.psnd = set.psnd; nxt.lsnd = set.lsnd; nxt.kit = set.kit; nxt.tempo = set.tempo;
    nxt.rev = set.rev; nxt.dly = set.dly; nxt.toast[0] = 0;
}
static void start_refresh(void)                 /* stopped: the band will begin with what `set` says now */
{
    if (ui_run) return;
    nxt_from_set();
    sect_of(&start_sec, R_VERSE, 0);
}
static void requeue(void)                       /* the section waiting takes the band as `set` has it now (a knob was turned) */
{
    uint32_t seen = ui_isle;
    if (pend_flag != 1u) return;
    pend_flag = 0;
    if (ui_isle != seen) return;                /* (taken meanwhile) */
    nxt.grv = set.grv; nxt.csnd = set.csnd; nxt.bsnd = set.bsnd; nxt.psnd = set.psnd; nxt.lsnd = set.lsnd; nxt.kit = set.kit; nxt.tempo = set.tempo;
    nxt.rev = set.rev; nxt.dly = set.dly;
    sect_of(&pend_sec, nxt.role, pend_sec.fill);
    pend_flag = 1;
}
static void nxt_chords(chord_t *to)             /* nxt's island, voiced in its own key and mode */
{
    uint8_t k = set.key, m = set.mode;
    uint32_t i;
    set.key = nxt.key; set.mode = nxt.mode;
    for (i = 0; i < 8u; i++) chord_build(nxt.slot[i], &to[i]);
    set.key = k; set.mode = m;
}
/* the island as it is in `set` -> the band. Stopped: at once. Playing: at the next bar (2: from the top, 3: in place) */
static void isle_commit(uint32_t when)
{
    nxt_from_set();
    nxt.role = dir.role;
    if (!ui_run) {
        nxt_chords(slot_ch);
        loop_len = set.len; pend_flag = 0;
        dir.role = R_VERSE;
        sect_of(&start_sec, R_VERSE, 0);
        return;
    }
    pend_flag = 0;
    nxt_chords(pend_ch);
    pend_len = set.len;
    sect_of(&pend_sec, dir.role, 0);
    dir.role_q = dir.role;
    pend_flag = when;
}
static uint32_t fill_for(uint32_t genre, uint32_t role, uint32_t boundary)   /* how the band gets into a section */
{
    static const uint8_t PICK[6][4] = {{0, 0, 0, 0}, {1, 2, 3, 2}, {4, 7, 1, 4}, {5, 5, 7, 6}, {6, 7, 1, 6}, {3, 3, 2, 3}};
    uint32_t fam = GFAM[genre % CJ_NGENRE], f, fl = set.fills;   /* fills: 0 never .. 64 into every new section .. 127 all the time */
    if (!fam) return (xrand() & 1u) ? 0x40u : 0u;
    if (boundary ? (xrand() & 63u) >= fl : (xrand() & 127u) >= fl / 3u + (fl > 64u ? (fl - 64u) * 3u / 2u : 0u)) return 0;
    if (!boundary && fl <= 64u) return 7u;
    if (role == R_INTRO || role == R_BREAK) return 7u;
    f = PICK[fam][xrand() & 3u];
    return f | 0x80u | ((xrand() & 1u) ? 0x40u : 0u);
}
static void feed(uint32_t role, uint32_t fill)  /* nxt -> the band, at the end of the section playing */
{
    pend_flag = 0;
    nxt_chords(pend_ch);
    pend_len = nxt.len;
    nxt.role = (uint8_t)role;
    sect_of(&pend_sec, role, fill);
    dir.role_q = (uint8_t)role;
    pend_flag = 1;
}
static uint32_t prog_pick(uint32_t genre)       /* a progression of the genre the stream has not played lately */
{
    const cj_genre_t *g = &CJ_GENRE[genre % CJ_NGENRE];
    uint32_t r = g->prog0, t, i;
    if (!g->nprog) return 0;
    for (t = 0; t < 12u; t++) {
        r = g->prog0 + xrand() % g->nprog;
        for (i = 0; i < 6u && dir.recent[i] != r; i++) {}
        if (i >= 6u) break;
    }
    dir.recent[dir.nrec++ % 6u] = (uint16_t)r;
    return r;
}
static void dir_isl(uint32_t w, uint32_t pi)    /* a progression into one of the part's islands, in the part's key */
{
    static const uint8_t SIG[4] = {0, 9, 2, 7};   /* a mode's tonic above the major key with the same notes */
    const cj_prog_t *p = &CJ_PROG[pi % CJ_NPROG];
    uint32_t i, n = p->n ? p->n : 1u;
    dir.isl[w].prog = (uint16_t)(pi % CJ_NPROG); dir.isl[w].len = (uint8_t)n; dir.isl[w].mode = p->mode & 3u;
    dir.isl[w].key = set.variety >= 2u ? (uint8_t)((dir.sig + SIG[p->mode & 3u]) % 12u) : home.key;
    for (i = 0; i < 8u; i++) dir.isl[w].slot[i] = p->slot[i % n];
}
static void dir_begin(void)                     /* endless starts from the jam as it is */
{
    static const uint8_t SIGB[4] = {0, 3, 10, 5};
    uint32_t i;
    home = set;
    dir.on = 1; dir.mood_i = 0; dir.part = 0xFFu; dir.pos = 0; dir.nform = 0; dir.era = 0xFFu; dir.nrec = 0;
    dir.home_sig = dir.sig = (uint8_t)((set.key + SIGB[set.mode & 3u]) % 12u);
    for (i = 0; i < 6u; i++) dir.recent[i] = 0xFFFFu;
    for (i = 0; i < 8u; i++) dir.isl[W_V].slot[i] = set.slot[i];
    dir.isl[W_V].prog = set.prog; dir.isl[W_V].len = set.len; dir.isl[W_V].mode = set.mode; dir.isl[W_V].key = set.key;
    dir.genre = set.genre; dir.grv = set.grv; dir.tempo = set.tempo; dir.rev = set.rev; dir.dly = set.dly;
    dir.snd[0] = set.csnd; dir.snd[1] = set.bsnd; dir.snd[2] = set.psnd; dir.snd[3] = set.lsnd; dir.snd[4] = set.kit;
}
static void dir_part(void)                      /* the next part: its mood and form, and what changes with it */
{
    static const uint8_t GCH[5] = {12, 34, 60, 75, 100}, SCH[5] = {10, 28, 45, 60, 85};
    uint32_t v = set.variety < 1u ? 1u : set.variety > 5u ? 5u : set.variety, mood, i, new_era, g_was = dir.genre, home_era, ht = home.tempo;
    const cj_genre_t *g;
    const cj_groove_t *gr;
    char *q;
    dir.part++;
    mood = MOODS[dir.mood_i++ & 7u];
    if (dir.part == 0u) mood = 1u;              /* (it settles in on the jam's own island) */
    dir.nform = FORMS[mood][0];
    for (i = 0; i < dir.nform; i++) dir.form[i] = FORMS[mood][1u + i];
    dir.pos = 0;
    new_era = v >= 3u || (dir.part & 1u) == 0u;   /* an era: two parts; from "varied" on, one (things move sooner) */
    if (new_era) {
        dir.era++;
        dir.seed = xrand();
        dir.sig = dir.home_sig;
        if (v >= 2u && (dir.era & 1u) && xrand() % 3u) dir.sig = (uint8_t)((dir.home_sig + ((xrand() & 1u) ? 7u : 5u)) % 12u);   /* away: a closest key */
    }
    home_era = (dir.era & 1u) == 0u;
    dir.genre = home.genre;                     /* the genre: the jam's; a trip at 4; anything at 5 */
    if (v == 5u && dir.part) dir.genre = (uint8_t)(xrand() % CJ_NGENRE);
    else if (v == 4u && (dir.era & 3u) == 1u) dir.genre = GREL[home.genre % CJ_NGENRE][dir.era >> 2 & 1u];
    g = &CJ_GENRE[dir.genre % CJ_NGENRE];
    {                                           /* the groove: home at home, another of the genre now and then */
        uint16_t hg = home.grv;
        if (dir.genre != home.genre) dir.grv = (uint16_t)(g->groove + xrand() % g->ngroove);
        else if (dir.part && (!home_era || v >= 3u) && (xrand() % 100u < GCH[v - 1u] || (v >= 3u && dir.era == 1u)) && g->ngroove > 1u) {   /* (varied: the first era away always) */
            uint32_t t, r = dir.grv;
            for (t = 0; t < 8u; t++) {
                r = g->groove + xrand() % g->ngroove;
                if (r != dir.grv && (v >= 4u || (uint32_t)CJ_GROOVE[r].bpm * 100u > ht * 78u) && (v >= 4u || (uint32_t)CJ_GROOVE[r].bpm * 100u < ht * 128u)) break;
            }
            dir.grv = (uint16_t)r;
        } else if (home_era && v < 3u) dir.grv = hg;
        gr = &CJ_GROOVE[dir.grv % CJ_NGROOVE];
        if (dir.grv == hg) { dir.snd[0] = home.csnd; dir.snd[1] = home.bsnd; dir.snd[2] = home.psnd; dir.snd[3] = home.lsnd; dir.snd[4] = home.kit; }
        else for (i = 0; i < 5u; i++) dir.snd[i] = gr->snd[i];
    }
    if (dir.part && xrand() % 100u < SCH[v - 1u]) {   /* one part on the instrument another groove of the genre uses for it */
        static const uint8_t LANE[3] = {0, 2, 3};
        uint32_t ln = LANE[xrand() % 3u];
        dir.snd[ln] = CJ_GROOVE[g->groove + xrand() % g->ngroove].snd[ln];
    }
    dir.tempo = (uint8_t)ht;                    /* the tempo drifts a little; another genre's groove may bring its own */
    if (v >= 2u && dir.part) dir.tempo = (uint8_t)clampi((int32_t)(ht * (97u + xrand() % 7u) / 100u), 40, 240);
    if (dir.genre != home.genre && (v == 5u || (uint32_t)gr->bpm * 100u > ht * 112u || (uint32_t)gr->bpm * 100u < ht * 88u)) dir.tempo = gr->bpm;
    dir.rev = home.rev; dir.dly = home.dly;
    if (v >= 3u && dir.part) {                  /* the room and the echo move */
        dir.rev = (uint8_t)clampi((int32_t)dir.rev + (int32_t)(xrand() % 41u) - 20, 0, 110);
        dir.dly = (uint8_t)clampi((int32_t)dir.dly + (int32_t)(xrand() % 41u) - 20, 0, 90);
    }
    if (dir.part) dir_isl(W_V, prog_pick(dir.genre));   /* new chords: a verse and a bridge a part, a chorus an era */
    dir_isl(W_B, prog_pick(dir.genre));
    if (new_era || dir.genre != g_was) dir_isl(W_C, prog_pick(dir.genre));
    else if (set.variety >= 2u) { static const uint8_t SIG[4] = {0, 9, 2, 7}; dir.isl[W_C].key = (uint8_t)((dir.sig + SIG[dir.isl[W_C].mode & 3u]) % 12u); }
    q = put(nxt.toast, MOOD_NAME[mood]);
    if (dir.genre != home.genre) { q = put(q, ": "); q = put(q, g->name); }
    else if (dir.part) { q = put(q, ": "); for (i = 0; i < 16u && gr->name[i]; i++) *q++ = gr->name[i]; *q = 0; }
}
static void dir_next(void)                      /* the next section of the stream -> the band */
{
    uint32_t e, role, w, i, first = 0;
    char keep[48];
    nxt.toast[0] = 0;
    if (dir.pos >= dir.nform) { dir_part(); first = 1; }
    for (i = 0; i < 48u; i++) keep[i] = nxt.toast[i];
    e = dir.form[dir.pos++]; role = e & 15u; w = e >> 4;
    for (i = 0; i < 8u; i++) nxt.slot[i] = dir.isl[w].slot[i];
    nxt.prog = dir.isl[w].prog; nxt.len = dir.isl[w].len; nxt.mode = dir.isl[w].mode; nxt.key = dir.isl[w].key;
    nxt.genre = dir.genre; nxt.grv = dir.grv; nxt.tempo = dir.tempo; nxt.rev = dir.rev; nxt.dly = dir.dly;
    nxt.csnd = dir.snd[0]; nxt.bsnd = dir.snd[1]; nxt.psnd = dir.snd[2]; nxt.lsnd = dir.snd[3]; nxt.kit = dir.snd[4];
    for (i = 0; i < 48u; i++) nxt.toast[i] = first ? keep[i] : 0;
    feed(role, fill_for(set.genre, role, role != dir.role || first));
}
static void loop_next(void)                     /* one island as a song: the roles go round */
{
    uint32_t role = LOOPF[dir.loop_pos++ & 7u];
#ifdef DINGHY_HOST
    if (getenv("CJ_TRACE")) printf("%6u ms  loop_next pos %u role %u\n", fm1_ms, dir.loop_pos - 1u, role);
#endif
    nxt_from_set();
    feed(role, fill_for(set.genre, role, role != dir.role));
}
static void nxt_take(void)                      /* the band took what was queued: it is the jam now */
{
    uint32_t i;
    for (i = 0; i < 8u; i++) set.slot[i] = nxt.slot[i];
    set.grv = nxt.grv; set.prog = nxt.prog; set.len = nxt.len ? nxt.len : set.len; set.mode = nxt.mode; set.key = nxt.key; set.genre = nxt.genre;
    set.csnd = nxt.csnd; set.bsnd = nxt.bsnd; set.psnd = nxt.psnd; set.lsnd = nxt.lsnd; set.kit = nxt.kit; set.tempo = nxt.tempo;
    set.rev = nxt.rev; set.dly = nxt.dly;
    dir.role = dir.role_q;
}
static void home_into(set_t *t)                 /* what endless moves by itself (the island, its key, the band, the tempo, the room) as the jam had it */
{
    uint32_t i;
    t->key = home.key; t->mode = home.mode; t->tempo = home.tempo; t->genre = home.genre; t->grv = home.grv; t->prog = home.prog; t->len = home.len;
    for (i = 0; i < 8u; i++) t->slot[i] = home.slot[i];
    t->csnd = home.csnd; t->bsnd = home.bsnd; t->psnd = home.psnd; t->lsnd = home.lsnd; t->kit = home.kit; t->rev = home.rev; t->dly = home.dly;
}
static void dir_end(void)                       /* endless stops: the jam as it was (what you set on the pages meanwhile stays) */
{
    if (!dir.on) return;
    dir.on = 0;
    home_into(&set);
}
static void dir_user(void)                      /* a sound or the room set by hand while endless plays: it is the jam's from now on */
{
    if (!dir.on) return;
    home.csnd = set.csnd; home.bsnd = set.bsnd; home.psnd = set.psnd; home.lsnd = set.lsnd; home.kit = set.kit; home.rev = set.rev; home.dly = set.dly;
    dir.snd[0] = set.csnd; dir.snd[1] = set.bsnd; dir.snd[2] = set.psnd; dir.snd[3] = set.lsnd; dir.snd[4] = set.kit; dir.rev = set.rev; dir.dly = set.dly;
    requeue();
}
/* a progression of the library (CJ_PROG) -> the island: its chords and its mode, in our key */
static void isle_from_prog(uint32_t pi)
{
    const cj_prog_t *p = &CJ_PROG[pi % CJ_NPROG];
    uint32_t i;
    dir.seed = xrand();                         /* (new chords, a new tune) */
    set.prog = (uint16_t)(pi % CJ_NPROG);
    set.len = p->n ? p->n : 1u;
    set.mode = p->mode & 3u;
    for (i = 0; i < 8u; i++) set.slot[i] = p->slot[i % set.len];
    p = 0;
}
static uint32_t genre_pick(uint32_t avoid)      /* a progression of the genre, not the one playing */
{
    const cj_genre_t *g = &CJ_GENRE[set.genre % CJ_NGENRE];
    uint32_t r;
    if (!g->nprog) return avoid;
    r = g->prog0 + xrand() % g->nprog;
    if (r == avoid && g->nprog > 1u) r = g->prog0 + (r - g->prog0 + 1u + xrand() % (g->nprog - 1u)) % g->nprog;
    return r;
}
static void show_toast(const char *s)           /* bounded: the library's names run to 43 letters */
{
    uint32_t i;
    toast_ic = 0;
    for (i = 0; i < sizeof toast - 1u && s[i]; i++) toast[i] = s[i];
    toast[i] = 0;
    while (i > 3u && txt_w(&CAV_S, toast) > 226) { toast[--i] = 0; toast[i - 1u] = '.'; toast[i - 2u] = '.'; }
    toast_until = fm1_ms + 3000u;
}

static const int8_t KEY_DEG[12] = {0, -1, 1, -2, 2, -3, 3, 4, -4, 5, -5, 6};   /* lower keys: degree, or -(colour) */
static const uint8_t COLOUR[6] = {0, MOD_7, MOD_SUS4, MOD_9, MOD_SWAP, MOD_SUS2};

static void app_main(void)
{
    char toast_s[24];
    uint32_t prev = 0, k, dirty = 0, t_change = 0, held_deg = 0xFFu, mel_held[27] = {0};
    uint32_t d_head = 1, d_stage = 1, d_isle = 1, d_sea = 1, step_seen = ~0u, slot_seen = ~0u, run_seen = ~0u, live_seen = ~0u;
    uint32_t sea_phase = 0, dsp_seen = 0, t_info = 0, isle_seen = 0, seeded = 0, toast_on = 0, t_busy = 0, prev_off = 0, prev_mel = 0;
    uint32_t splash = 1, splash_f = 0, t_splash = 0, help_on = 0, t_anim = 0, an_live = 0, t_sea = 0, spark_sl = 0xFFFFu, took = 0, stuck = 0, own_key = 0xFFu, auto_run = 0, latched = 0, live_sl = 0xFFFFu, skip_up = 0xFFu, t_bend = 0, t_spring = 0, mel_harm[27] = {0}, pat_prev = 0, pstep_seen = ~0u, d_ph = 0, page_seen = 0;

    for (k = 0; k < (1u << SIN_BITS); k++) {     /* the sine table (a refined parabola, as Dinghy's) */
        int32_t x = (int32_t)(k << (32u - SIN_BITS)) >> 16, ax = x < 0 ? -x : x, y, ay;
        y = (x * (32768 - ax)) >> 13;
        ay = y < 0 ? -y : y;
        y += ((((y * ay) >> 15) - y) * 7373) >> 15;
        SIN[k] = (int16_t)(y > 32767 ? 32767 : y < -32767 ? -32767 : y);
    }
    set_defaults();
    if (settings_load(&set, sizeof set) || set.ver != SET_VER) {   /* (nothing is written at boot) */
        if (!settings_load(&set, SET_V4_SIZE) && set.ver == 4u) set_from_v4();   /* the earlier ones: kept, with the new band */
        else set_defaults();
    }
    set_check();
    apply_set();
    isle_commit(0);
    shown_sl = set.slot[0];
    dir.seed = 0x1234567u;
    if (blob_load(0, &upat, sizeof upat) || upat.magic != 0xA5u) { for (k = 0; k < sizeof upat; k++) ((uint8_t *)&upat)[k] = 0; }   /* your patterns */
    upat.on &= 7u;
    clock_set_sync(0);
    cv_begin(240, 240, PAPER);

    for (;;) {
        uint32_t keys, down, up, b, rel, chg = 0, mods_held = 0, new_isle = 0;
        int32_t e;
        platform_poll();
        clock_poll();
        midi_poll(0);

        /* ---- the keys */
        keys = fm1_in.notes;
        if (fm1_ms < 400u) stuck |= keys;       /* a key read as down at power-on (a stuck key, a matrix settling) plays nothing until it is let go */
        stuck &= keys; keys &= ~stuck;
        if (page == PG_PAT) {                   /* a pattern page: the keys are its steps */
            uint32_t dn = keys & ~pat_prev;
            pat_prev = keys; keys = 0;
            if (dn) { pat_keys(dn); d_stage = 1; }
        } else pat_prev = keys;
        down = keys & ~prev; up = prev & ~keys; prev = keys;
        for (k = 0; k < 12u; k++)               /* the colours held now */
            if ((keys >> k & 1u) && KEY_DEG[k] < 0) mods_held |= COLOUR[-KEY_DEG[k]];
        /* the chord keys. A white key: the key's chord on that step; the black keys held with it colour it; a black key
         * alone: a borrowed chord. KEYS page: with the band stopped a chord key starts the band on its chord for as long
         * as it is down (or just the chord); the change at once or on the bar; while pressed, or it stays until the
         * same key again */
        {
            uint32_t trig = 0xFFu, sl = 0, white_held = 0xFFu, own_was = own_key;
            for (k = 0; k < 12u; k++) if ((keys >> k & 1u) && KEY_DEG[k] >= 0) white_held = k;
            for (k = 0; k < 12u; k++)
                if (down >> k & 1u) {
                    if (KEY_DEG[k] >= 0) trig = k;                         /* a chord key */
                    else if (white_held == 0xFFu) trig = k;                /* a black key alone: borrowed */
                    else if (own_key != 0xFFu && KEY_DEG[own_key] >= 0) trig = own_key;   /* a colour onto the chord held */
                }
            if (trig == 0xFFu && own_key != 0xFFu && KEY_DEG[own_key] >= 0 && (keys >> own_key & 1u) && (up & 0x52Au)) trig = own_key;   /* a colour let go */
            if (trig == 0xFFu && own_key != 0xFFu && !(keys >> own_key & 1u)) {   /* the chord's key let go */
                if (white_held != 0xFFu) trig = white_held;                 /* (another is still down: that one) */
                else {
                    own_key = 0xFFu;
                    if (!set.klatch || write_on) {
                        if (auto_run) { clock_stop(); auto_run = 0; send_cmd(CMD_LIVE_OFF, 0, 0, 0); }
                        else send_cmd(set.ksnap && ui_run ? CMD_LIVE_OFF_BAR : CMD_LIVE_OFF, 0, 0, 0);
                        held_deg = 0xFFu; latched = 0;
                    } else latched = 1;
                    d_stage = 1;
                }
            }
            if (trig != 0xFFu) {
                sl = KEY_DEG[trig] >= 0 ? key_chord((uint32_t)KEY_DEG[trig], mods_held) : BORROW[set.mode & 3u][trig == 1u ? 0u : trig == 3u ? 1u : trig == 5u ? 2u : trig == 8u ? 3u : 4u];
                if (latched && set.klatch && sl == live_sl && (down >> trig & 1u) && own_was == 0xFFu) {   /* the same chord again: it lets go */
                    if (auto_run) { clock_stop(); auto_run = 0; }
                    send_cmd(CMD_LIVE_OFF, 0, 0, 0);
                    latched = 0; held_deg = 0xFFu; own_key = 0xFFu; skip_up = trig; d_stage = 1;
                } else {
                    if (write_on && (down >> trig & 1u)) {   /* writing the island: this chord into the pen's slot, then on */
                        set.slot[cursor] = (uint16_t)sl;
                        cursor = (cursor + 1u) % set.len;
                        chg = 1; new_isle = 3; d_isle = d_head = 1;
                    }
                    own_key = trig; held_deg = trig; latched = 0; live_sl = sl;
                    if (!ui_run && !auto_run && !set.kplay && !write_on) {   /* stopped: the band plays it, for as long as the key is down */
                        live_send_as(sl, CMD_LIVE_START);
                        clock_start(); auto_run = 1;
                    } else live_send_as(sl, set.ksnap && ui_run && !auto_run ? CMD_LIVE_BAR : CMD_LIVE_ON);
                    shown_sl = sl; shown_sing = 1; d_stage = 1;
                }
            }
            if (skip_up != 0xFFu && !(keys >> skip_up & 1u)) skip_up = 0xFFu;
        }
        for (k = 12u; k < 27u; k++) {           /* the melody: every key a step of the scale */
            if (down >> k & 1u) {
                int32_t n = 60 + (int32_t)set.key + (int32_t)sc(k - 12u) + 12 * (int8_t)set.oct, lo1, lo2;
                if (set.key > 4u) n -= 12;
                lo1 = k > 12u ? (int32_t)(sc(k - 12u) - sc(k - 13u)) : (int32_t)(sc(7u) - sc(6u));    /* down to the scale's note below */
                lo2 = k > 13u ? (int32_t)(sc(k - 12u) - sc(k - 14u)) : (int32_t)(sc(7u) - sc(5u));    /* ... and to the third below */
                mel_held[k] = (uint32_t)clampi(n, 24, 108);
                if (set.flour & 1u) mel_slide = (uint32_t)lo1;
                mel_note(1, mel_held[k]);
                mel_harm[k] = 0;
                if (set.flour & 2u) { mel_harm[k] = (uint32_t)clampi(n - lo2, 24, 108); mel_note(1, mel_harm[k]); }   /* a third under, in the scale */
                an_note(mel_held[k] % 12u);
            }
            if (up >> k & 1u) { mel_note(0, mel_held[k]); if (mel_harm[k]) { mel_note(0, mel_harm[k]); mel_harm[k] = 0; } }
        }

        /* ---- buttons and knobs */
        b = fm1_input_edges(&rel);
        if (!seeded && (down || b)) { rnd ^= fm1_ms * 2654435761u; if (!rnd) rnd = 1; seeded = 1; }   /* (the dice: seeded by when you start) */
        if (b & (1u << BTN_PLAY)) { clock_toggle(); if (auto_run) { auto_run = 0; latched = 0; held_deg = own_key = 0xFFu; send_cmd(CMD_LIVE_OFF, 0, 0, 0); } }
        if (b & (1u << BTN_SEL)) { set.mode = (uint8_t)((set.mode + 1u) & 3u); chg = 1; new_isle = 3; d_head = d_stage = d_isle = 1; }
        if (b & (1u << BTN_REC)) {
            write_on ^= 1u; d_head = d_isle = 1;
            if (write_on) cursor = ui_run ? ui_slot % set.len : 0u;
        }
        if (help_on && b) { help_on = 0; b = 0; d_head = d_stage = d_isle = d_sea = 1; }   /* (any button: the map closes) */
        if (splash && (b || keys)) { splash = 0; d_head = d_stage = d_isle = d_sea = 1; }
        if (b & (1u << BTN_HOME)) {
            if (page == PG_HOME && !write_on) help_on = 1;   /* HOME on the jam screen: the map of the panel */
            write_on = 0; page = PG_HOME; d_head = d_isle = d_stage = d_sea = 1;
        }
        if (b & (1u << BTN_ARP)) {              /* the pattern pages: drums, bass, chords, back */
            if (page != PG_PAT) { page = PG_PAT; pat_enter(0); }
            else if (pat_inst < 2u) pat_enter(pat_inst + 1u);
            else page = PG_HOME;
            d_stage = 1;
        }
        if (b & (1u << BTN_ENV)) { page = page == PG_SOUND ? PG_SOUND2 : page == PG_SOUND2 ? PG_HOME : PG_SOUND; d_stage = 1; }
        if (b & (1u << BTN_FX)) { page = page == PG_FX ? PG_FX2 : page == PG_FX2 ? PG_HOME : PG_FX; d_stage = 1; }
        if (b & (1u << BTN_LFO)) { page = page == PG_MIX ? PG_MIX2 : page == PG_MIX2 ? PG_HOME : PG_MIX; d_stage = 1; }
        if (b & (1u << BTN_GLO)) { page = page == PG_FEEL ? PG_GLOBAL : page == PG_GLOBAL ? PG_KEYS : page == PG_KEYS ? PG_BAND : page == PG_BAND ? PG_HOME : PG_FEEL; d_stage = 1; }
        if (b & (1u << BTN_EDIT)) {             /* the dice: a new island from the genre's progressions */
            isle_from_prog(genre_pick(set.prog));
            chg = 1; new_isle = 2; d_head = d_stage = d_isle = 1;
            show_toast(CJ_PROG[set.prog].name); toast_ic = &ic_dice;
        }
        if (b & (1u << BTN_SEQ)) {              /* endless: the band goes on by itself from here; off: the jam as it was */
            set.endless ^= 1u; chg = 1; d_head = d_stage = d_isle = 1;
            show_toast(set.endless ? "endless: the band goes on" : "endless off"); toast_ic = set.endless ? &ic_endless : 0;
            if (set.endless && ui_run) { dir_begin(); if (pend_flag == 1u) pend_flag = 0; }
            else if (!set.endless && dir.on) { dir_end(); new_isle = 2; }
        }
        if (b & (1u << BTN_OCT_DOWN) && (int8_t)set.oct > -2) { set.oct = (uint8_t)((int8_t)set.oct - 1); chg = 1; }
        if (b & (1u << BTN_OCT_UP) && (int8_t)set.oct < 2) { set.oct = (uint8_t)((int8_t)set.oct + 1); chg = 1; }
        if ((e = fm1_enc_take(ENC_SELECT)) != 0) {
            if (write_on) cursor = (uint32_t)wrapi((int32_t)cursor + e, (int32_t)set.len);
            else { set.key = (uint8_t)wrapi((int32_t)set.key + e, 12); chg = 1; new_isle = 3; }
            d_head = d_stage = d_isle = 1;
        }
        if ((e = fm1_enc_take(ENC_ALGORITHM)) != 0) {   /* the library: the genre's progressions, one by one */
            const cj_genre_t *g = &CJ_GENRE[set.genre % CJ_NGENRE];
            uint32_t i = set.prog >= g->prog0 && set.prog < g->prog0 + g->nprog ? set.prog - g->prog0 : 0u;
            if (g->nprog) {
                i = (uint32_t)wrapi((int32_t)i + e, g->nprog);
                isle_from_prog(g->prog0 + i);
                chg = 1; new_isle = 2; d_head = d_stage = d_isle = 1;
                {
                    char s[64], *p = put_u(s, i + 1u);
                    const char *nm = CJ_PROG[set.prog].name;
                    uint32_t j;
                    p = put(p, "/"); p = put_u(p, g->nprog); p = put(p, "  ");
                    for (j = 0; j < 44u && nm[j]; j++) *p++ = nm[j];
                    *p = 0;
                    show_toast(s);
                }
            }
        }
        if (page) {                             /* a page: the four knobs are its rows */
            for (k = 0; k < 4u; k++)
                if ((e = fm1_enc_take(ENC_KNOB1 + k)) != 0) {
                    uint32_t pv = page_turn(k, e);
                    chg = 1; d_stage = 1;
                    if (page == PG_SOUND || page == PG_SOUND2 || page == PG_FX) dir_user();
                    if (pv && !ui_run) {        /* stopped: hear the new sound */
                        set_check(); apply_set();
                        if (pv == 1u) { live_send(shown_sl); prev_off = fm1_ms + 900u; }
                        else if (pv == 3u) { mel_note(1, 72u + set.key); prev_mel = 72u + set.key; prev_off = fm1_ms + 600u; }
                    }
                }
        } else {
        if ((keys >> 12) && !page) {            /* a melody key is down: KNOB 1 bends it (it springs back), KNOB 2 the vibrato */
            if ((e = fm1_enc_take(ENC_KNOB1)) != 0) { bend_to = clampi(bend_to + e * 8, -32, 32); t_bend = fm1_ms; }
            if ((e = fm1_enc_take(ENC_KNOB2)) != 0) { vib_depth = clampi(vib_depth + e * 2, 0, 12); if (vib_depth) put_u(put(toast_s, "vibrato "), (uint32_t)vib_depth); else put(toast_s, "vibrato off"); show_toast(toast_s); d_stage = 1; }
        }
        if (bend_to && fm1_ms - t_bend > 260u && fm1_ms - t_spring >= 20u) { t_spring = fm1_ms; bend_to = bend_to > 0 ? (bend_to > 4 ? bend_to - 4 : 0) : (bend_to < -4 ? bend_to + 4 : 0); }
        if ((e = fm1_enc_take(ENC_KNOB1)) != 0) { set.cpat = (uint8_t)wrapi((int32_t)set.cpat + e, (int32_t)NCPAT); chg = 1; d_stage = 1; show_toast(CPAT_NAME[set.cpat]); }
        if ((e = fm1_enc_take(ENC_KNOB2)) != 0) { set.bpat = (uint8_t)wrapi((int32_t)set.bpat + e, (int32_t)NBPAT); chg = 1; d_stage = 1; show_toast(BPAT_NAME[set.bpat]); }
        if ((e = fm1_enc_take(ENC_KNOB3)) != 0) {   /* the genre's grooves, one by one: each with its own band */
            const cj_genre_t *g = &CJ_GENRE[set.genre % CJ_NGENRE];
            uint32_t i = set.grv >= g->groove && set.grv < g->groove + g->ngroove ? set.grv - g->groove : 0u;
            char s[40], *q;
            i = (uint32_t)wrapi((int32_t)i + e, g->ngroove);
            set.grv = (uint16_t)(g->groove + i);
            groove_sounds();
            chg = 1; d_stage = 1;
            q = put_u(s, i + 1u); q = put(q, "/"); q = put_u(q, g->ngroove); q = put(q, "  "); put(q, CJ_GROOVE[set.grv].name);
            show_toast(s);
            if (dir.on) { home.grv = set.grv; home.csnd = set.csnd; home.bsnd = set.bsnd; home.psnd = set.psnd; home.lsnd = set.lsnd; home.kit = set.kit;
                          dir.grv = set.grv; dir.snd[0] = set.csnd; dir.snd[1] = set.bsnd; dir.snd[2] = set.psnd; dir.snd[3] = set.lsnd; dir.snd[4] = set.kit; requeue(); }
        }
        if ((e = fm1_enc_take(ENC_KNOB4)) != 0) {
            set.tempo = (uint8_t)clampi((int32_t)set.tempo + e, 40, 240); chg = 1; d_head = 1;
            if (dir.on) { home.tempo = set.tempo; dir.tempo = set.tempo; nxt.tempo = set.tempo; }
        }
        }
        if (prev_off && (int32_t)(fm1_ms - prev_off) >= 0) {   /* the preview's end */
            prev_off = 0;
            if (held_deg == 0xFFu) send_cmd(CMD_LIVE_OFF, 0, 0, 0);
            if (prev_mel) { mel_note(0, prev_mel); prev_mel = 0; }
        }
        if ((e = fm1_enc_take(ENC_PRESETS)) != 0) {
            if (write_on) {                     /* writing: how many slots */
                set.len = (uint8_t)clampi((int32_t)set.len + e, 1, 8); new_isle = 3;
                if (cursor >= set.len) cursor = set.len - 1u;
            } else {                            /* the genre: its groove, sound, tempo, and an island of its own */
                const cj_genre_t *g;
                if (dir.on) dir_end();          /* (endless begins again from the new genre) */
                set.genre = (uint8_t)wrapi((int32_t)set.genre + e, CJ_NGENRE);
                g = &CJ_GENRE[set.genre];
                set.grv = g->groove; groove_sounds(); set.cpat = 5; set.bpat = 3;
                set.tempo = CJ_GROOVE[g->groove].bpm;
                isle_from_prog(genre_pick(0xFFFFu));
                new_isle = 2;
                show_toast(CJ_PROG[set.prog].name);
                if (set.endless && ui_run) { set_check(); dir_begin(); }
            }
            chg = 1; d_isle = d_head = d_stage = 1;
        }
        band_service();
        if (ui_isle != isle_seen) {             /* (the band took what was queued, just now: that first) */
            isle_seen = ui_isle; nxt_take(); took = 1;
        }
        if (chg) {
            set_check(); apply_set(); dirty = 1; t_change = fm1_ms;
            if (pend_flag == 1u && !dir.on && !new_isle) { pend_flag = 0; if (ui_isle == isle_seen) dir.loop_pos--; }   /* (queued with the old band: again) */
        }
        if (new_isle) {
            isle_commit(new_isle);
            if (!ui_run) shown_sl = held_deg == 0xFFu ? set.slot[0] : shown_sl;
        }
        if (b & (1u << BTN_SAVE)) {             /* SAVE: now, whatever changed (an erase stalls the sound ~50 ms) */
            set_check();
            if (dir.on) { set_t t = set; home_into(&t); settings_save(&t, sizeof t); }   /* (endless: the jam it started from, with the pages as they are) */
            else settings_save(&set, sizeof set);
            if (pat_dirty) { upat.magic = 0xA5; if (!blob_save(0, &upat, sizeof upat)) pat_dirty = 0; }
            dirty = 0;
            show_toast("saved"); d_stage = 1;
        }
        if (ui_run || keys || held_deg != 0xFFu) t_busy = fm1_ms;
        if (dirty && !ui_run && held_deg == 0xFFu && !keys && fm1_ms - t_change > 3000u && fm1_ms - t_busy > 2500u) {   /* (silent by then: an erase stalls the sound) */
            set_check();
            settings_save(&set, sizeof set);
            dirty = 0;
        }
        if (pat_dirty && !ui_run && !fm1_in.notes && fm1_ms - t_busy > 4000u) {   /* your patterns: kept once the band rests */
            upat.magic = 0xA5; blob_save(0, &upat, sizeof upat); pat_dirty = 0;   /* (once: a store that fails is not hammered) */
        }
        if (page == PG_PAT && ui_run && ui_pstep != pstep_seen) { if ((ui_pstep ^ pstep_seen) >> 4) d_stage = 1; else d_ph = 1; pstep_seen = ui_pstep; }
        if (page != page_seen) { page_seen = page; d_stage = d_isle = d_sea = 1; }

        /* ---- the song: the next section waits for the end of the one playing (endless: the stream's, never saved by
         * itself; else the island again in its next role) */
        if (ui_run && !pend_flag && !write_on && ui_isle == isle_seen) {
            if (set.endless) { if (!dir.on) dir_begin(); dir_next(); }
            else if (set.arr) loop_next();
        }
        if (ui_isle != isle_seen) { isle_seen = ui_isle; nxt_take(); took = 1; }
        if (took) {                             /* the band took what was queued: show it */
            took = 0;
            set_check(); apply_set();
            d_head = d_isle = d_stage = 1;
            if (nxt.toast[0]) { show_toast(nxt.toast); toast_ic = set.endless ? &ic_endless : 0; nxt.toast[0] = 0; }
        }

        /* ---- what the band does -> the screen */
        if (ui_run != run_seen) {
            run_seen = ui_run; d_stage = d_isle = d_head = 1;
            if (!ui_run) {                      /* stopped: endless gives the jam back */
                shown_sing = 0; shown_slot = -1; shown_next = 0xFFFFu; beat_now = ~0u;
                pend_flag = 0; dir.loop_pos = 0; dir.role = R_VERSE;
                if (dir.on) { dir_end(); set_check(); apply_set(); }
                isle_commit(0);
#ifdef DINGHY_HOST
                if (getenv("CJ_TRACE")) printf("%6u ms  STOP csnd %u rev %u feel %u %u key %u grv %u tempo %u\n", fm1_ms, set.csnd, set.rev, set.feel[0], set.feel[1], set.key, set.grv, set.tempo);
#endif
            }
        }
        if (shown_sl != spark_sl && (ui_run || held_deg != 0xFFu)) { spark_sl = shown_sl; an_sparks(shown_sl); }   /* a new chord: sparkles */
        if (!page && !help_on && !splash && fm1_ms - t_anim >= 40u) {   /* the animations: 25 frames a second, while any lives */
            uint32_t live = an_step();
            t_anim = fm1_ms;
            if (live || an_live) d_stage = 1;
            an_live = live;
        }
        if (!help_on && !splash && fm1_ms - t_sea >= 140u) { t_sea = fm1_ms; sea_phase++; d_sea = 1; }   /* the waves, the boat */
        if (ui_live != live_seen) { live_seen = ui_live; d_stage = 1; }
        if (ui_run && (ui_slot != slot_seen || d_isle)) {
            uint32_t L = set.len ? set.len : 1u;
            slot_seen = ui_slot; d_isle = 1;
            if (!ui_live) shown_sl = set.slot[ui_slot % 8u];
            shown_next = (ui_slot + 1u) % L == 0u && pend_flag ? nxt.slot[0] : set.slot[(ui_slot + 1u) % L];
            shown_slot = (int32_t)ui_slot; d_stage = 1;
        }
        if (ui_step != step_seen && ui_step != ~0u) {
            uint32_t st = ui_step;
            step_seen = st;
            if ((st & 3u) == 0u) {              /* a beat: the fruit sings and hops, the dots and the bar's line move */
                beat_n = st >> 2;
                beat_now = beat_n & 3u;
                shown_sing = (beat_n & 1u) == 0u;
                d_head = 1; d_isle = 1;
                if (!d_stage && !page) {
                    lcd_sync();
                    draw_fruit(shown_sl, shown_sing, shown_sing ? 3 : 0);
                    idle_ok = 1; flush(FRUIT_X - 4, FRUIT_Y - 6, 72, 72); idle_ok = 0;
                }
            }
        }
        if (toast[0] && !toast_on && fm1_ms < toast_until) { toast_on = 1; d_stage = 1; }
        if (toast_on && fm1_ms >= toast_until) { toast_on = 0; toast[0] = 0; d_stage = 1; }
        if (page == PG_GLOBAL && fm1_ms - t_info > 500u && dsp_max != dsp_seen) { t_info = fm1_ms; dsp_seen = dsp_max; d_stage = 1; }
        if (!ui_run && !ui_live && held_deg == 0xFFu && shown_sing) { shown_sing = 0; d_stage = 1; }

        if (splash && fm1_ms > 2400u) { splash = 0; d_head = d_stage = d_isle = d_sea = 1; }
        if (splash) {                           /* the splash, a frame each 90 ms */
            if (fm1_ms - t_splash >= 90u) { t_splash = fm1_ms; lcd_sync(); draw_splash(splash_f++); idle_ok = 1; flush(0, 0, 240, 240); idle_ok = 0; }
            continue;
        }
        if (help_on) {                          /* the map: drawn once */
            if (help_on == 1u) { help_on = 2; lcd_sync(); draw_help(); idle_ok = 1; flush(0, 0, 240, 240); idle_ok = 0; }
            continue;
        }
        idle_ok = 1;                            /* (MIDI is read while the screen's DMA runs) */
        if (d_head) { d_head = 0; lcd_sync(); draw_head(); flush(0, Y_HEAD, 240, H_HEAD); }
        if (d_stage) { d_stage = 0; d_ph = 0; lcd_sync(); draw_stage(); flush(0, Y_STAGE, 240, page ? H_PAGE : H_STAGE); }
        if (page) d_isle = d_sea = 0;           /* (a page: no island, no sea under it) */
        if (d_ph && page == PG_PAT) { lcd_sync(); pat_playhead(); flush(0, PAT_Y + pat_rows() * pat_rh() + 2, 240, 4); }
        d_ph = 0;
        if (d_isle) { d_isle = 0; lcd_sync(); draw_isle(); flush(0, Y_ISLE, 240, H_ISLE); }
        if (d_sea) { d_sea = 0; lcd_sync(); draw_sea(sea_phase); flush(0, Y_SEA, 240, H_SEA); }
        idle_ok = 0;

        /* ---- the lights: the chord keys glow, the one whose root sounds is lit; the parts; PLAY on the beat */
        {                                       /* the chord keys glow, the one whose chord sounds is lit (a held or latched one: that key);
                                                 * the melody keys all glow (every one is a note of the scale), the chord's own notes are lit */
            uint32_t sounding = ui_run || held_deg != 0xFFu || latched, cpc = 0;
            if (sounding) {
                static uint32_t led_sl = 0xFFFFFFFFu, led_pc;
                if (led_sl != ((uint32_t)shown_sl | (uint32_t)set.key << 16 | (uint32_t)set.mode << 20)) {
                    chord_t c;
                    chord_build(shown_sl, &c);
                    led_pc = 1u << (c.bass % 12u) | 1u << ((c.bass + c.third) % 12u) | 1u << ((c.bass + c.fifth) % 12u);
                    led_sl = (uint32_t)shown_sl | (uint32_t)set.key << 16 | (uint32_t)set.mode << 20;
                }
                cpc = led_pc;
            }
            for (k = 0; k < 12u; k++) {
                int32_t dg = KEY_DEG[k];
                uint32_t lit = own_key != 0xFFu ? k == own_key : sounding && dg >= 0 && sc((uint32_t)dg) % 12u == (shown_sl >> 5);
                fm1_led_key(KEY_LED(k), lit || (dg < 0 && (keys >> k & 1u)));
                fm1_led_key_glow(KEY_LED(k), dg >= 0);
            }
            for (k = 12u; k < 27u; k++) {
                fm1_led_key(KEY_LED(k), (keys >> k & 1u) || (cpc >> ((set.key + sc(k - 12u)) % 12u) & 1u));
                fm1_led_key_glow(KEY_LED(k), 1);
            }
        }
        fm1_led_key(BTN_ARP, upat.on != 0u); fm1_led_key(BTN_SEQ, set.endless);
        fm1_led_key(BTN_ENV, page == PG_SOUND || page == PG_SOUND2); fm1_led_key(BTN_FX, page == PG_FX || page == PG_FX2);
        fm1_led_key(BTN_LFO, page == PG_MIX || page == PG_MIX2);
        fm1_led_key(BTN_GLO, page == PG_GLOBAL); fm1_led_key(BTN_REC, write_on);
        fm1_led_key(BTN_PLAY, ui_run && (step_seen & 3u) != 0u);
        fm1_led_key(BTN_OCT_DOWN, (int8_t)set.oct < 0); fm1_led_key(BTN_OCT_UP, (int8_t)set.oct > 0);
    }
}
