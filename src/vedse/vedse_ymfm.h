#ifndef PMDC_VEDSE_YMFM_H
#define PMDC_VEDSE_YMFM_H

// The FM-chip half of a vedse_hw implementation on top of YMFM. It models one
// OPN-family chip and the board it sits on, so the editor can probe and drive
// real emulated hardware. The keyboard half of vedse_hw is modeled separately
// (vedse_terminal), so this file provides the port access only.
//
// This is a host backend: the core translation in vedse.c does not depend on
// it, and vedse_stdio stays independent of it.

#include "vedse.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum vedse_ymfm_chip {
    VEDSE_YMFM_YM2203,
    VEDSE_YMFM_YM2608,
    VEDSE_YMFM_YMF288,
};

// The wiring between the chip and the board. It decides which ports belong to
// the chip and which board-control ports the editor's probes touch; it does not
// tell the editor which chip to expect. The editor only ever probes the PC-98
// boards (:1166), but the VA board is modeled too so the board set matches the
// PMD backend.
enum vedse_ymfm_board {
    // 088h-style PC-98 board: the chip's four ports are base+0/2/4/6, with the
    // NEC OPNA ID port. Ports at any other probed base port are absent.
    VEDSE_YMFM_BOARD_PC98,
    // The 86B: the chip is at 188h, but its extended ports (base+4/6) answer
    // only once the editor has enabled the OPNA through the ID port. Before
    // that, and during check_86b's probe, they read as an open bus (:1209).
    VEDSE_YMFM_BOARD_PC98_86B,
    // The VA board: 44h..47h, one port per chip register offset.
    VEDSE_YMFM_BOARD_VA,
};

struct vedse_ymfm;

// PMDWin's SSG mix level
// (SetVolumePSG(-18) -> 65536 * 10^(db / 40) / 65536 max FM level)
#define VEDSE_YMFM_SSG_GAIN_PMDWIN     0.355
// 98fmplayer's SSG mix level
#define VEDSE_YMFM_SSG_GAIN_98FMPLAYER 0.1875
#define VEDSE_YMFM_SSG_GAIN_DEFAULT    VEDSE_YMFM_SSG_GAIN_PMDWIN

struct vedse_ymfm_config {
    enum vedse_ymfm_chip chip;
    enum vedse_ymfm_board board;
    // The board's chip address port, e.g. 088h.
    uint16_t base_port;
    // The chip's input clock in Hz. 0 selects the chip's PC-98 clock.
    uint32_t input_clock;
    // Mix level of the board's AC-coupled SSG output, before it joins the FM
    // outputs. 1.0 is the chip's own level, 0 silences the SSG, and the
    // VEDSE_YMFM_SSG_GAIN constants give values for popular PMD players. As in
    // the PMD backend, this value depends heavily on the actual sound board and
    // its mixer.
    double ssg_gain;
};

// Fills in the chip, board, base port, and SSG mix level of the editor's
// default PC-98 board (:1166). The caller may override any field.
void vedse_ymfm_default_config(struct vedse_ymfm_config *config);

// Returns NULL when `config` is NULL, names an unknown chip type, or cannot be
// allocated.
struct vedse_ymfm *vedse_ymfm_create(const struct vedse_ymfm_config *config);
void vedse_ymfm_destroy(struct vedse_ymfm *ymfm);

// Raw port access. Unknown ports read as an open bus (0FFh) and ignore writes,
// which is what the editor's port scan expects (:1166-1340). Each access
// advances the emulated clock by one sample period and clocks the chip, so the
// editor's BUSY handshake in rdychk (:869) completes without host pacing. The
// audio those accesses produce is queued for vedse_ymfm_generate.
uint8_t vedse_ymfm_inb(struct vedse_ymfm *ymfm, uint16_t port);
void vedse_ymfm_outb(struct vedse_ymfm *ymfm, uint16_t port, uint8_t value);

// Generates `samples` samples at the chip's sample rate. Interleaved stereo
// output is written to `out` when it is not NULL. Samples the chip produced
// while the editor was programming it are returned first.
void vedse_ymfm_generate(struct vedse_ymfm *ymfm, uint32_t samples, int32_t *out);

// The chip's sample rate for the configured clock, i.e. the rate
// vedse_ymfm_generate advances at.
uint32_t vedse_ymfm_sample_rate(const struct vedse_ymfm *ymfm);

#ifdef __cplusplus
}
#endif

#endif
