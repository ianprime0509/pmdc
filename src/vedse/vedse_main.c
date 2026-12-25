#include "vedse.h"
#include "vedse_stdio.h"
#include "vedse_terminal.h"
#include "vedse_ymfm.h"

#include "miniaudio.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <threads.h>

// The vedse_hw wrappers. The backend is the user_data, and each wrapper passes
// the half of it that the matching vedse_terminal or vedse_ymfm function
// expects. This is the only place the two halves are combined into one vtable.
static uint8_t backend_inb(uint16_t port, void *user_data) {
    struct vedse_backend *backend = user_data;
    mtx_lock(&backend->chip_lock);
    uint8_t value = vedse_ymfm_inb(backend->ymfm, port);
    mtx_unlock(&backend->chip_lock);
    return value;
}

static void backend_outb(uint16_t port, uint8_t value, void *user_data) {
    struct vedse_backend *backend = user_data;
    mtx_lock(&backend->chip_lock);
    vedse_ymfm_outb(backend->ymfm, port, value);
    mtx_unlock(&backend->chip_lock);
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

// The audio output, which plays whatever the chip produces: the editor's port
// accesses program the chip on the main thread, and the audio thread pulls the
// samples the chip produces at its own pace. The editor does not wait for
// audio, so samples it produces faster than that queue up in the backend.
enum {
    playback_frames = 512,
};

struct playback {
    struct vedse_backend *backend;
    int32_t samples[2 * playback_frames];
};

static int16_t to_pcm16(int32_t sample) {
    if (sample > INT16_MAX) return INT16_MAX;
    if (sample < INT16_MIN) return INT16_MIN;
    return (int16_t)sample;
}

static void playback_callback(ma_device *device, void *output, const void *input,
                              ma_uint32 frame_count) {
    (void)input;
    struct playback *playback = device->pUserData;
    struct vedse_backend *backend = playback->backend;
    int16_t *out = output;

    while (frame_count != 0) {
        ma_uint32 frames =
            frame_count < (ma_uint32)playback_frames ? frame_count : (ma_uint32)playback_frames;
        mtx_lock(&backend->chip_lock);
        vedse_ymfm_generate(backend->ymfm, frames, playback->samples);
        mtx_unlock(&backend->chip_lock);
        for (ma_uint32 i = 0; i < 2 * frames; i++) {
            out[i] = to_pcm16(playback->samples[i]);
        }
        out += 2 * frames;
        frame_count -= frames;
    }
}

// Opens the audio device and starts pulling samples from the chip. A host with
// no audio output only reports a failure: sound is feedback, not the editor's
// job, so the editor runs without it.
static bool start_playback(struct playback *playback, ma_device *device) {
    ma_device_config config = ma_device_config_init(ma_device_type_playback);
    config.playback.format = ma_format_s16;
    config.playback.channels = 2;
    config.sampleRate = vedse_ymfm_sample_rate(playback->backend->ymfm);
    config.dataCallback = playback_callback;
    config.pUserData = playback;

    if (ma_device_init(NULL, &config, device) != MA_SUCCESS) return false;
    if (ma_device_start(device) != MA_SUCCESS) {
        ma_device_uninit(device);
        return false;
    }
    return true;
}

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
    if (mtx_init(&backend.chip_lock, mtx_plain) != thrd_success) {
        fprintf(stderr, "%s: failed to initialize the chip lock\n", program);
        vedse_terminal_destroy(&terminal);
        vedse_ymfm_destroy(ymfm);
        return 1;
    }

    struct playback playback = {.backend = &backend};
    ma_device device;
    bool playing = start_playback(&playback, &device);
    if (!playing) {
        fprintf(stderr, "%s: no audio output; playing silently\n", program);
    }

    struct vedse vedse = {0};
    vedse.sys = &vedse_sys_stdio;
    vedse.hw = &vedse_hw_backend;
    vedse.user_data = &backend;
    vedse_init(&vedse);
    vedse_main(&vedse, cmdline);

    if (playing) ma_device_uninit(&device);
    mtx_destroy(&backend.chip_lock);
    vedse_terminal_destroy(&terminal);
    vedse_ymfm_destroy(ymfm);

    return 0;
}
