#ifndef PMDC_VEDSE_TERMINAL_H
#define PMDC_VEDSE_TERMINAL_H

#include "vedse.h"

#include <stdbool.h>
#include <stdint.h>
#include <termios.h>

// The keyboard half of a vedse_hw implementation on a terminal emulator. The
// other half, the FM chip, is modeled separately, so this file provides the
// keyboard vtable functions only.
//
// The keys come from the Kitty keyboard protocol, whose "report event types"
// and "report all keys as escape codes" enhancements give the backend what the
// original read from the PC-98's BIOS through INT 18h (:144-265): presses and
// repeats as keystrokes, and the keyboard bitmap of held keys that the note
// hold loop scans (:235). The backend asks for those two enhancements, plus
// "report associated text" and "disambiguate escape codes", when it starts, and
// pops them when it stops. Other terminals are not approximated yet: without
// the enhancements a note would never be released, and Escape would not be
// decoded at all, since it is indistinguishable from the start of a longer
// sequence.
//
// The editor's tables are written for the PC-98 keyboard, and this backend must
// produce the scan codes they contain or the editor would not recognise a key:
//
// - The keys a terminal lacks: PageUp stands in for ROLLUP and PageDown for
//   ROLLDOWN, and F11 for the HELP key, which the PC-98 has and terminals do
//   not. The F1-F4 and F6-F10 keys the editor names in its instructions
//   (:1533-1544) match the terminal's F-keys directly.
// - A key with no entry in the editor's tables is still reported to it, with a
//   scan code no entry uses, so that the editor ignores it exactly as it
//   ignored a BIOS scan code it had no entry for (:177-185).
// - With every key reported as an escape code, the terminal sends no text, so
//   the line input DOS provides for the numeric input (:355) must read the
//   keystroke queue below instead of reading the terminal.
//
// The backend runs the terminal in raw mode, so the terminal does not echo
// keys or line-buffer them. The editor is expected to be the only user of the
// input; the caller gives up the terminal again with vedse_terminal_destroy.

enum {
    // Longer than any key event the protocol defines.
    vedse_terminal_input_size = 64,
    // The original's DOS keyboard buffer held 15 keys.
    vedse_terminal_queue_size = 16,
    // The keyboard bitmap has one byte per group, as INT 18h, AH=04h has.
    vedse_terminal_group_count = 16,
};

struct vedse_terminal {
    // Key events read from the terminal but not yet decoded. A key event is one
    // short escape sequence, which the terminal sends as one write, so this
    // holds part of an event only when the terminal's output was split.
    uint8_t input[vedse_terminal_input_size];
    uint8_t input_length;

    // Decoded keys, oldest first. These are presses and repeats, which are the
    // keystrokes the BIOS reported; releases only clear the bitmap. The buffer
    // that DOS line input reads from is the same one check_key peeks at
    // (:151-160), so the line input has to take its input from here too.
    struct vedse_key queue[vedse_terminal_queue_size];
    uint8_t queue_head;
    uint8_t queue_length;

    // The keyboard bitmap that INT 18h, AH=04h reports (:235): one byte per
    // group, with a bit set for each key that is down.
    uint8_t bitmap[vedse_terminal_group_count];

    // The terminal settings and descriptor flags to restore on the way out.
    struct termios saved_termios;
    int saved_flags;
    bool started;
};

// Takes over the terminal: raw input, and the keyboard protocol enhancements
// the backend needs. Returns false, leaving the terminal untouched, when the
// input is not a terminal or the settings cannot be changed.
bool vedse_terminal_init(struct vedse_terminal *terminal);
// Restores the terminal settings and pops the protocol enhancements. Safe to
// call when init failed.
void vedse_terminal_destroy(struct vedse_terminal *terminal);

// The keyboard vtable functions of struct vedse_hw. user_data must be the
// struct vedse_terminal.
bool vedse_terminal_check_key(struct vedse_key *key, void *user_data);
struct vedse_key vedse_terminal_get_key(void *user_data);
bool vedse_terminal_get_key_check(struct vedse_key *key, void *user_data);
uint8_t vedse_terminal_key_bitmap(uint8_t index, void *user_data);

#endif
