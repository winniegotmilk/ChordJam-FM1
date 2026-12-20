/* SPDX-License-Identifier: GPL-3.0-only
 * Chord Jam FM-1: the sampled instruments' voice (an engine beside Felucca's: the same voices, envelopes, bends and
 * slurs). A note plays its zone's real attack once and then loops one real cycle of the instrument (cj_waves.h).
 * A zone is stored with a whole number of samples a cycle, so the place in it advances by the voice's own phase
 * increment times that number: no tuning table, and a bend or a slur moves it like any other voice. A struck or
 * plucked note fades and darkens by itself at its instrument's rate; a blown or bowed one holds. */
#ifndef CJ_WAVE_H
#define CJ_WAVE_H
#include "cj_waves.h"
static void wave_note_on(track_t *t, voice_t *v)
{
    const cj_winst_t *I = &CJ_WINST[(uint32_t)t->p[P_E0] % CJ_NWAVE];
    uint32_t k, best = I->z0, bd = 999;
    for (k = 0; k < I->nz; k++) { uint32_t r = CJ_WZONE[I->z0 + k].root, d = r > v->note ? r - v->note : v->note - r; if (d < bd) { bd = d; best = I->z0 + k; } }
    v->s[0] = (int32_t)best; v->s[1] = 32767 << 8; v->s[2] = 0; v->s[3] = 32767 << 8; v->s[4] = 0;
    v->ph[0] = 0; v->ph[1] = 0;
}
static void wave_render(track_t *t, voice_t *v, int32_t *out, uint32_t n, const vmod_t *m)
{
    const cj_wzone_t *z = &CJ_WZONE[(uint32_t)v->s[0] % (sizeof CJ_WZONE / sizeof CJ_WZONE[0])];
    const uint8_t *d = &CJ_WAVE_PCM[z->at];
    uint32_t i, pos = v->ph[0], frac = v->ph[1], end = (uint32_t)z->natt + z->nloop;
    uint64_t step = (uint64_t)m->inc * z->cyc;   /* samples of the zone an output sample, << 32 */
    uint32_t si = (uint32_t)(step >> 32), sf = (uint32_t)step;
    int32_t g = v->s[1] >> 8, k = v->s[3] >> 8, lp = v->s[2], a = m->amp0 << 5, da = m->amp1 - m->amp0;
    (void)t;
    if (n > CTL) n = CTL;
    for (i = 0; i < n; i++) {
        uint32_t q = pos + 1u >= end ? pos + 1u - z->nloop : pos + 1u;
        int32_t s0 = CJ_MULAW[d[pos]], s1 = CJ_MULAW[d[q]], x = s0 + (int32_t)(((int64_t)(s1 - s0) * (frac >> 16)) >> 16);
        lp += ((x - lp) * k) >> 15;
        a += da;
        out[i] += ((((lp * (int32_t)z->gain) >> 7) * g >> 15) * (a >> 5)) >> 15;
        frac += sf; pos += si + (frac < sf);
        while (pos >= end) pos -= z->nloop;
    }
    v->ph[0] = pos; v->ph[1] = frac; v->s[2] = lp;
    if (z->tau) {                               /* struck, plucked: it fades and loses its top (a block is CTL samples) */
        int32_t c = (int32_t)((uint32_t)CTL * 1000u * 256u / (44100u / 100u) / z->tau);   /* (1 - e^(-block / tau)) << 15, nearly: block / tau */
        c = c * 128 / 100;
        v->s[1] -= (int32_t)(((int64_t)v->s[1] * c) >> 15);
        if ((v->s[3] >> 8) > 9000) v->s[3] -= (int32_t)(((int64_t)(v->s[3] - (9000 << 8)) * c) >> 14);
    }
}
static const preset_t WAVE_PRESETS[CJ_NWAVE] = {   /* the envelope around it: ATK DEC SUS REL */
    {"piano", {CJW_PIANO}, {0, 0, 127, 46}, 0, 0, {0}, 0}, {"clean gtr", {CJW_GTR_CLEAN}, {0, 0, 127, 40}, 0, 0, {0}, 0}, {"nylon", {CJW_NYLON}, {0, 0, 127, 38}, 0, 0, {0}, 0},
    {"steel gtr", {CJW_STEEL}, {0, 0, 127, 42}, 0, 0, {0}, 0}, {"harp", {CJW_HARP}, {0, 0, 127, 60}, 0, 0, {0}, 0},
    {"upright bass", {CJW_BASS_ACOUSTIC}, {0, 0, 127, 34}, 0, 1, {0}, 0}, {"finger bass", {CJW_BASS_FINGER}, {0, 0, 127, 30}, 0, 1, {0}, 0},
    {"strings", {CJW_STRINGS}, {12, 0, 127, 58}, 0, 0, {0}, 0}, {"flute", {CJW_FLUTE}, {4, 0, 127, 36}, 0, 1, {0}, 0}, {"trumpet", {CJW_TRUMPET}, {2, 0, 127, 34}, 0, 1, {0}, 0},
    {"sax", {CJW_SAX}, {3, 0, 127, 36}, 0, 1, {0}, 0}, {"brass", {CJW_BRASS}, {4, 0, 127, 40}, 0, 0, {0}, 0},
};
static const engine_t ENG_WAVE = {.name = "WAVE", .presets = WAVE_PRESETS, .npresets = CJ_NWAVE, .note_on = wave_note_on, .render = wave_render};
#endif
