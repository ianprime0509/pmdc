// The terminal header needs the POSIX termios declarations that -std=c11
// hides without a feature macro.
#define _DEFAULT_SOURCE

#include "vedse_stdio.h"
#include "vedse_terminal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The messages hold the escape sequences of the PC-98's console, which a
// terminal emulator either reads as something else or ignores. This maps the
// sequences the editor uses to their modern equivalents; every other byte is
// printed unchanged. The PC-98 meanings are the ones in the escape sequence
// reference at http://www.246.ne.jp/~sim/v6prf05.htm:
//
// - ESC* clears the whole screen and homes the cursor, which a terminal
//   emulator does not implement at all. The editor's screen (:1508) is printed
//   right after it and starts with the title bar, which expects the home
//   position, so it landed wherever the cursor happened to be.
// - ESC[47m and ESC[37m are whole-attribute codes, "reverse white" and
//   "white", so the editor's reverse/normal pair (:1586) is reverse video on
//   and off. A terminal's SGR codes set the foreground and background
//   separately, so 47m left the background set behind it, and every field the
//   editor highlighted afterwards painted over what followed.
// - ESC[>5h and ESC[>5l hide and show the cursor, the opposite way round from
//   the terminal's DEC private mode (:1589-1590).
// - ESC[>1h and ESC[>1l say whether the bottom line of the screen belongs to
//   the program or to the system (:1588), which has no equivalent.
struct vedse_pc98_sequence {
    const char *sequence;
    const char *replacement;
};

static const struct vedse_pc98_sequence pc98_sequences[] = {
    {"\033*", "\033[2J\033[H"},  // clear the screen and home the cursor
    {"\033[47m", "\033[7m"},     // reverse white: reverse video on
    {"\033[37m", "\033[27m"},    // white: the default attribute
    {"\033[>5h", "\033[?25l"},   // hide the cursor
    {"\033[>5l", "\033[?25h"},   // show the cursor
    {"\033[>1h", ""},            // the bottom line is the program's
    {"\033[>1l", ""},            // the bottom line is the system's
};

// The PC-98 console sequence at the front of `mes`, or NULL.
static const struct vedse_pc98_sequence *pc98_sequence(const char *mes) {
    for (size_t i = 0; i < sizeof(pc98_sequences) / sizeof(pc98_sequences[0]); i++) {
        size_t length = strlen(pc98_sequences[i].sequence);
        if (strncmp(mes, pc98_sequences[i].sequence, length) == 0) return &pc98_sequences[i];
    }
    return NULL;
}

// The console holds no output of its own: the original's DOS output calls went
// straight to the screen, so a terminal backend has to flush what it prints.
static void vedse_stdio_putc(char c, void *user_data) {
    (void)user_data;
    fputc(c, stdout);
    fflush(stdout);
}

// DOS INT 21h,9. The string is "$"-terminated as in the original, so a NUL byte
// is not a terminator: the fixed-width fields (vname) print their NUL padding
// to blank the tail of the previous name. The PC-98 console renders a NUL as a
// blank cell, which a terminal ignores, so it is printed as a space, just as
// the escape sequences above become their modern equivalents. A byte-wise "$"
// test is safe for UTF-8, whose continuation bytes are never 0x24.
static void vedse_stdio_print(const char *mes, void *user_data) {
    (void)user_data;
    while (*mes != '$') {
        const struct vedse_pc98_sequence *sequence = *mes == '\033' ? pc98_sequence(mes) : NULL;
        if (sequence != NULL) {
            fputs(sequence->replacement, stdout);
            mes += strlen(sequence->sequence);
        } else if (*mes == 0) {
            fputc(' ', stdout);
            mes++;
        } else {
            fputc(*mes++, stdout);
        }
    }
    fflush(stdout);
}

// DOS INT 21,A driven by the keyboard backend. The terminal runs in raw mode
// and reports every key as an escape code, echoing nothing, so the keystrokes
// come from the terminal's decoded queue and are echoed here (see
// vedse_terminal.h). A functional key carries no character and is skipped.
static void vedse_stdio_line_input(char *buffer, void *user_data) {
    struct vedse_backend *backend = user_data;
    struct vedse_terminal *terminal = backend->terminal;
    uint8_t max = (uint8_t)buffer[0];
    uint8_t n = 0;
    // DOS counts the terminating carriage return against the maximum.
    if (max != 0) max--;
    while (n < max) {
        struct vedse_key key = vedse_terminal_get_key(terminal);
        if (key.chr == '\r' || key.chr == '\n') break;
        if (key.chr == '\b') {
            // DOS erases the last character and echoes the erase as a
            // backspace, space, backspace so the character leaves the screen.
            if (n != 0) {
                n--;
                fputs("\b \b", stdout);
                fflush(stdout);
            }
            continue;
        }
        if (key.chr == 0) continue;
        buffer[2 + n++] = (char)key.chr;
        fputc(key.chr, stdout);
        fflush(stdout);
    }
    buffer[1] = (char)n;
    buffer[2 + n] = '\r';
    fputs("\r\n", stdout);
    fflush(stdout);
}

static void *vedse_stdio_create(const char *filename, void *user_data) {
    (void)user_data;
    return fopen(filename, "wb");
}

static void *vedse_stdio_open(const char *filename, void *user_data) {
    (void)user_data;
    return fopen(filename, "rb");
}

static int vedse_stdio_close(void *file, void *user_data) {
    (void)user_data;
    return fclose(file);
}

static int vedse_stdio_read(void *file, void *dest, uint16_t n, uint16_t *read, void *user_data) {
    (void)user_data;
    *read = fread(dest, 1, n, file);
    return ferror(file);
}

static int vedse_stdio_write(void *file, void *data, uint16_t n, void *user_data) {
    (void)user_data;
    return fwrite(data, 1, n, file) < n;
}

// DOS INT 21,4C. Restores the terminal settings before leaving, so the shell
// is usable again after an exit through the sys vtable.
PMDC_NORETURN static void vedse_stdio_exit(int status, void *user_data) {
    struct vedse_backend *backend = user_data;
    vedse_terminal_destroy(backend->terminal);
    exit(status);
}

const struct vedse_sys vedse_sys_stdio = (struct vedse_sys){
    .putc = vedse_stdio_putc,
    .print = vedse_stdio_print,
    .line_input = vedse_stdio_line_input,
    .create = vedse_stdio_create,
    .open = vedse_stdio_open,
    .close = vedse_stdio_close,
    .read = vedse_stdio_read,
    .write = vedse_stdio_write,
    .exit = vedse_stdio_exit,
};
