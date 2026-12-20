/* SPDX-License-Identifier: GPL-3.0-only */
/* Chord Jam FM-1: render FM6 patches on the computer exactly as the firmware does (Felucca's fm6_core.c, the host of
 * chordjam.c fp_render: blocks of 32, the LFO a block, the DC blocker, VOICE_FS). For tools/fmfit/fm_fit.py.
 *   stdin, a line each:  HEX(155-byte patch) NOTE VEL HOLD_FRAMES TOTAL_FRAMES
 *   stdout:              TOTAL_FRAMES int16 samples (mono), binary */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fe_tables.h"
#define NVOICE 6
#define NPART 1
#include "../../firmware/engines/felucca_engine.h"
enum { P_ATK, P_REL, P_FTYPE, P_E0, P_E1, P_E2, P_E3, P_E4, P_E5, P_E6, P_E7, P_COUNT };
typedef struct track { int16_t p[P_COUNT]; voice_t v[NVOICE]; } track_t;
static track_t trk[NPART];
#include "../../firmware/engines/dsp.c"
#include "cj_fm6_tables.h"
#include "../../firmware/felucca/fm6_core.c"
static const int32_t DT0[6];

int main(void)
{
    static char line[2048];
    static uint8_t p[FP_SIZE + 1];
    static int16_t out[44100 * 8];
    while (fgets(line, sizeof line, stdin)) {
        char *s = line;
        unsigned note, vel, hold, total, i, k;
        fm6_note_t n;
        fm6_lfo_t lfo;
        int32_t dc = 0, bus[CTL];
        for (i = 0; i < FP_SIZE; i++) { unsigned b; if (sscanf(s + 2 * i, "%2x", &b) != 1) return 1; p[i] = (uint8_t)b; }
        p[FP_SIZE] = 0;
        if (sscanf(s + 2 * FP_SIZE, "%u %u %u %u", &note, &vel, &hold, &total) != 4 || total > sizeof out / 2) return 1;
        memset(&n, 0, sizeof n); memset(&lfo, 0, sizeof lfo);
        fm6_lfo_reset(&lfo, p);
        fm6_note_init(&n, p, (int32_t)note + p[FP_TRNSP] - 24, (int32_t)vel, 1);
        fm6_lfo_key(&lfo);
        for (k = 0; k < total; k += CTL) {
            int32_t lv = fm6_lfo_sample(&lfo), ld = fm6_lfo_delay(&lfo);
            if (k >= hold && n.down) fm6_note_key(&n, p, 0);
            if (!fm6_note_compute(&n, p, bus, lv, ld, fm6_note_logfreq((int32_t)note * 16 + (p[FP_TRNSP] - 24) * 16, 0), p[FP_ALG], p[FP_FB], DT0, 0))
                for (i = 0; i < CTL; i++) bus[i] = 0;
            for (i = 0; i < CTL && k + i < total; i++) {
                int32_t x = bus[i] - dc, y;
                dc += x >> 10;
                y = (int32_t)(((int64_t)x * VOICE_FS) >> 26);
                out[k + i] = (int16_t)(y > 32767 ? 32767 : y < -32767 ? -32767 : y);
            }
        }
        fwrite(out, 2, total, stdout);
        fflush(stdout);
    }
    return 0;
}
