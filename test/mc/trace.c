// Runs the MC logic with an instrumented PMD resident vtable. Every call the
// compiler makes into the resident PMD is appended to the trace log, which
// lets the MC harness compare the sequence of external interactions.

#include "mc.h"
#include "mc_stdio.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct trace {
    FILE *log;
    uint8_t musdat[64 * 1024];
    uint8_t tondat[8192];
    char mus_name[13];
};

static void log_line(struct trace *trace, const char *line) {
    if (trace->log != NULL) fputs(line, trace->log);
}

static bool trace_mstart_f(void *user_data) {
    struct trace *trace = user_data;
    log_line(trace, "mstart\n");
    return true;
}

static bool trace_mstop_f(void *user_data) {
    struct trace *trace = user_data;
    log_line(trace, "mstop\n");
    return true;
}

static uint8_t *trace_get_musdat_adr(void *user_data) {
    struct trace *trace = user_data;
    log_line(trace, "musdat\n");
    return trace->musdat;
}

static uint8_t *trace_get_tondat_adr(void *user_data) {
    struct trace *trace = user_data;
    log_line(trace, "tondat\n");
    return trace->tondat;
}

static uint8_t trace_ff_music(uint16_t bar, void *user_data) {
    struct trace *trace = user_data;
    if (trace->log != NULL) fprintf(trace->log, "ff %u\n", (unsigned)bar);
    return 0;
}

static char *trace_get_mus_name(void *user_data) {
    struct trace *trace = user_data;
    log_line(trace, "musname\n");
    return trace->mus_name;
}

static const struct mc_pmd trace_pmd = {
    .mstart_f = trace_mstart_f,
    .mstop_f = trace_mstop_f,
    .get_musdat_adr = trace_get_musdat_adr,
    .get_tondat_adr = trace_get_tondat_adr,
    .ff_music = trace_ff_music,
    .get_mus_name = trace_get_mus_name,
};

int main(int argc, char **argv) {
    bool resident = false;
    const char *log_path = NULL;
    int arg = 1;
    while (arg < argc && strncmp(argv[arg], "--", 2) == 0) {
        if (strcmp(argv[arg], "--pmd-resident") == 0) {
            resident = true;
            arg++;
        } else if (strcmp(argv[arg], "--log") == 0) {
            if (arg + 1 >= argc) {
                fprintf(stderr, "--log requires a file name\n");
                return 1;
            }
            log_path = argv[arg + 1];
            arg += 2;
        } else {
            fprintf(stderr, "unknown option %s\n", argv[arg]);
            return 1;
        }
    }

    char cmdline[128];
    size_t cmdline_len = 0;
    for (int i = arg; i < argc; i++) {
        size_t arglen = strlen(argv[i]);
        size_t separator_len = cmdline_len != 0 ? 1 : 0;
        if (cmdline_len + separator_len + arglen + 1 > sizeof(cmdline)) {
            fprintf(stderr, "command line too long\n");
            return 1;
        }
        if (separator_len != 0) cmdline[cmdline_len++] = ' ';
        memcpy(cmdline + cmdline_len, argv[i], arglen);
        cmdline_len += arglen;
    }
    cmdline[cmdline_len] = 0;

    struct trace trace = {0};
    for (size_t i = 0; i < sizeof(trace.tondat); i++) {
        trace.tondat[i] = (uint8_t)i;
    }
    if (log_path != NULL) {
        trace.log = fopen(log_path, "wb");
        if (trace.log == NULL) {
            perror(log_path);
            return 1;
        }
    }

    struct mc mc = {0};
    mc.sys = &mc_sys_stdio;
    mc.pmd = resident ? &trace_pmd : NULL;
    mc.user_data = &trace;
    mc_init(&mc);
    mc_main(&mc, cmdline);

    if (trace.log != NULL && fclose(trace.log) != 0) {
        perror(log_path);
        return 1;
    }
    return 0;
}
