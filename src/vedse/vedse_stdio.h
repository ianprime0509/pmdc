#ifndef PMDC_VEDSE_STDIO_H
#define PMDC_VEDSE_STDIO_H

#include "vedse.h"

#include <threads.h>

// A complete host backend: the C standard library system functions, plus the
// keyboard and FM-chip state the vedse_hw wrappers need. Its address is the
// user_data passed to every vtable function, so the sys functions that need
// keyboard input, and the hw wrappers, can each reach the state they use.
//
// The terminal and the FM chip are modeled in vedse_terminal and vedse_ymfm;
// this struct only ties them together. The stdio backend always runs on a
// terminal, since the editor reads every keystroke itself and must restore the
// terminal on exit, so both pointers are always present.
struct vedse_terminal;
struct vedse_ymfm;

struct vedse_backend {
    struct vedse_terminal *terminal;
    struct vedse_ymfm *ymfm;
    // The chip's exclusion. The editor's port accesses run on the main thread
    // and the audio thread pulls samples from the same chip, so both have to
    // hold this while they touch it.
    mtx_t chip_lock;
};

extern const struct vedse_sys vedse_sys_stdio;

#endif
