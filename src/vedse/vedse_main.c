#include "vedse.h"
#include "vedse_stdio.h"
#include "vedse_terminal.h"
#include "vedse_ymfm.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The vedse_hw wrappers. The backend is the user_data, and each wrapper passes
// the half of it that the matching vedse_terminal or vedse_ymfm function
// expects. This is the only place the two halves are combined into one vtable.
static uint8_t backend_inb(uint16_t port, void *user_data) {
    struct vedse_backend *backend = user_data;
    return vedse_ymfm_inb(backend->ymfm, port);
}

static void backend_outb(uint16_t port, uint8_t value, void *user_data) {
    struct vedse_backend *backend = user_data;
    vedse_ymfm_outb(backend->ymfm, port, value);
}

static bool backend_check_key(struct vedse_key *key, void *user_data) {
    struct vedse_backend *backend = user_data;
    return vedse_terminal_check_key(key, backend->terminal);
}

static struct vedse_key backend_get_key(void *user_data) {
    struct vedse_backend *backend = user_data;
    return vedse_terminal_get_key(backend->terminal);
}

static bool backend_get_key_check(struct vedse_key *key, void *user_data) {
    struct vedse_backend *backend = user_data;
    return vedse_terminal_get_key_check(key, backend->terminal);
}

static uint8_t backend_key_bitmap(uint8_t index, void *user_data) {
    struct vedse_backend *backend = user_data;
    return vedse_terminal_key_bitmap(index, backend->terminal);
}

static const struct vedse_hw vedse_hw_backend = {
    .inb = backend_inb,
    .outb = backend_outb,
    .check_key = backend_check_key,
    .get_key = backend_get_key,
    .get_key_check = backend_get_key_check,
    .key_bitmap = backend_key_bitmap,
};

// The PMD_CHIP and PMD_BOARD values are the ones pmd_play.c accepts on its
// command line. The editor needs its whole command line for the file name, so
// the chip and board are selected through the environment instead.
static bool parse_chip(const char *name, enum vedse_ymfm_chip *chip) {
    if (strcmp(name, "ym2203") == 0 || strcmp(name, "2203") == 0) {
        *chip = VEDSE_YMFM_YM2203;
    } else if (strcmp(name, "ym2608") == 0 || strcmp(name, "2608") == 0) {
        *chip = VEDSE_YMFM_YM2608;
    } else if (strcmp(name, "ymf288") == 0 || strcmp(name, "f288") == 0) {
        *chip = VEDSE_YMFM_YMF288;
    } else {
        return false;
    }
    return true;
}

static bool parse_board(const char *name, enum vedse_ymfm_board *board) {
    if (strcmp(name, "pc98") == 0 || strcmp(name, "pc-98") == 0) {
        *board = VEDSE_YMFM_BOARD_PC98;
    } else if (strcmp(name, "pc98-86b") == 0 || strcmp(name, "86b") == 0) {
        *board = VEDSE_YMFM_BOARD_PC98_86B;
    } else if (strcmp(name, "va") == 0) {
        *board = VEDSE_YMFM_BOARD_VA;
    } else {
        return false;
    }
    return true;
}

static uint16_t board_base_port(enum vedse_ymfm_board board) {
    switch (board) {
    case VEDSE_YMFM_BOARD_VA:
        return 0x44;
    case VEDSE_YMFM_BOARD_PC98_86B:
        return 0x188;
    case VEDSE_YMFM_BOARD_PC98:
        break;
    }
    return 0x88;
}

// Reads the chip and board selection out of the environment into `config`.
// Returns false, after reporting the offending value, when one is unknown.
static bool read_hw_config(const char *program, struct vedse_ymfm_config *config) {
    const char *chip_name = getenv("PMD_CHIP");
    if (chip_name != NULL && !parse_chip(chip_name, &config->chip)) {
        fprintf(stderr, "%s: invalid PMD_CHIP '%s'\n", program, chip_name);
        return false;
    }

    const char *board_name = getenv("PMD_BOARD");
    if (board_name != NULL) {
        if (!parse_board(board_name, &config->board)) {
            fprintf(stderr, "%s: invalid PMD_BOARD '%s'\n", program, board_name);
            return false;
        }
        config->base_port = board_base_port(config->board);
    }
    return true;
}

int main(int argc, char **argv) {
    (void)argc;

    const char *program = argv[0];

    char cmdline[128];
    size_t cmdline_len = 0;
    while (*++argv != NULL) {
        size_t arglen = strlen(*argv);
        size_t separator_len = cmdline_len != 0 ? 1 : 0;
        if (cmdline_len + separator_len + arglen + 1 > sizeof(cmdline)) {
            fprintf(stderr, "command line too long\n");
            return 1;
        }
        if (separator_len != 0) cmdline[cmdline_len++] = ' ';
        memcpy(cmdline + cmdline_len, *argv, arglen);
        cmdline_len += arglen;
    }
    cmdline[cmdline_len] = 0;

    struct vedse_ymfm_config config;
    vedse_ymfm_default_config(&config);
    if (!read_hw_config(program, &config)) return 1;

    struct vedse_ymfm *ymfm = vedse_ymfm_create(&config);
    if (ymfm == NULL) {
        fprintf(stderr, "%s: failed to create the FM chip\n", program);
        return 1;
    }

    struct vedse_terminal terminal;
    if (!vedse_terminal_init(&terminal)) {
        fprintf(stderr, "%s: failed to initialize the terminal\n", program);
        vedse_ymfm_destroy(ymfm);
        return 1;
    }

    struct vedse_backend backend = {
        .terminal = &terminal,
        .ymfm = ymfm,
    };

    struct vedse vedse = {0};
    vedse.sys = &vedse_sys_stdio;
    vedse.hw = &vedse_hw_backend;
    vedse.user_data = &backend;
    vedse_init(&vedse);
    vedse_main(&vedse, cmdline);

    vedse_terminal_destroy(&terminal);
    vedse_ymfm_destroy(ymfm);

    return 0;
}
