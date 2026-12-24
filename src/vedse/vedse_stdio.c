// The terminal header needs the POSIX termios declarations that -std=c11
// hides without a feature macro.
#define _DEFAULT_SOURCE

#include "vedse_stdio.h"
#include "vedse_terminal.h"

#include <stdio.h>
#include <stdlib.h>

static void vedse_stdio_putc(char c, void *user_data) {
    (void)user_data;
    fputc(c, stdout);
}

static void vedse_stdio_print(const char *mes, void *user_data) {
    (void)user_data;
    fprintf(stdout, "%s", mes);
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
