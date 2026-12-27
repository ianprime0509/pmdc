// Runs the MC logic with an instrumented set of resident drivers. Every call
// the compiler makes into a resident PMD or an external driver is appended to
// the trace log, which lets the MC harness compare the sequence of external
// interactions.

#define _POSIX_C_SOURCE 200809L

#include "mc.h"
#include "mc_stdio.h"

#include <dirent.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

enum { pps_buffer_size = 0x8000 };

struct trace {
    FILE *log;
    uint8_t musdat[64 * 1024];
    uint8_t tondat[8192];
    char mus_name[13];
    struct mc_pmd_pcm pcm;
    struct mc_pmd_work work;
    uint8_t partmask;
    uint8_t pps_buffer[pps_buffer_size];
    uint8_t board_type;

    // The small YM2608 ADPCM model behind the hardware vtable.
    uint16_t fm2_port1;
    uint16_t fm2_port2;
    uint16_t mmask_port;
    uint8_t mmask_value;
    uint8_t addr;
    uint8_t adpcm_regs[0x20];
    uint8_t adpcm_mem[0x10000];
    uint16_t adpcm_addr;
    uint8_t adpcm_dummy;
    bool adpcm_external;
    bool adpcm_record;
};

static void log_line(struct trace *trace, const char *line) {
    if (trace->log != NULL) fputs(line, trace->log);
}

static FILE *open_ci(const char *filename) {
    FILE *file = fopen(filename, "rb");
    if (file != NULL) return file;
    if (strchr(filename, '/') != NULL || strchr(filename, '\\') != NULL) return NULL;
    DIR *dir = opendir(".");
    if (dir == NULL) return NULL;
    FILE *found = NULL;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strcasecmp(entry->d_name, filename) != 0) continue;
        found = fopen(entry->d_name, "rb");
        if (found != NULL) break;
    }
    closedir(dir);
    return found;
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

static uint8_t trace_get_board(void *user_data) {
    struct trace *trace = user_data;
    if (trace->log != NULL) fprintf(trace->log, "drvchk %u\n", (unsigned)trace->board_type);
    return trace->board_type;
}

static struct mc_pmd_pcm *trace_get_pcm_adr(void *user_data) {
    struct trace *trace = user_data;
    log_line(trace, "pcm\n");
    return &trace->pcm;
}

static struct mc_pmd_work *trace_get_workadr(void *user_data) {
    struct trace *trace = user_data;
    log_line(trace, "workadr\n");
    return &trace->work;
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
    .get_board = trace_get_board,
    .get_pcm_adr = trace_get_pcm_adr,
    .get_workadr = trace_get_workadr,
    .ff_music = trace_ff_music,
    .get_mus_name = trace_get_mus_name,
};

static struct mc_pps_buffer trace_get_pps_buffer(void *user_data) {
    struct trace *trace = user_data;
    if (trace->log != NULL) {
        fprintf(trace->log, "pps mem %u\n", (unsigned)pps_buffer_size);
    }
    struct mc_pps_buffer buffer = {
        .data = trace->pps_buffer,
        .size = pps_buffer_size,
    };
    return buffer;
}

static const struct mc_drv_pps trace_pps = {
    .get_buffer = trace_get_pps_buffer,
};

static uint8_t trace_ppz8_load(uint8_t format, uint8_t bank, const char *filename, void *user_data) {
    struct trace *trace = user_data;
    FILE *file = open_ci(filename);
    uint8_t result = MC_PPZ8_LOAD_READ_ERROR;
    if (file != NULL) {
        fclose(file);
        result = MC_PPZ8_LOAD_OK;
    }
    if (trace->log != NULL) {
        fprintf(trace->log, "ppz8 load %u %u %s %u\n", (unsigned)format, (unsigned)bank,
                filename, (unsigned)result);
    }
    return result;
}

static const struct mc_drv_ppz8 trace_ppz8 = {
    .load = trace_ppz8_load,
};

static uint8_t trace_p86_is_busy(void *user_data) {
    struct trace *trace = user_data;
    if (trace->log != NULL) fprintf(trace->log, "p86 busy 0\n");
    return 0;
}

static uint8_t trace_p86_get_version(void *user_data) {
    struct trace *trace = user_data;
    log_line(trace, "p86 version 10\n");
    return 0x10;
}

static uint8_t trace_p86_read_file(const char *filename, void *user_data) {
    struct trace *trace = user_data;
    uint8_t result = 2;
    FILE *file = open_ci(filename);
    if (file != NULL) {
        uint8_t header[30];
        size_t header_len = fread(header, 1, sizeof(header), file);
        if (ferror(file)) {
            result = 5;
        } else {
            if (fseek(file, 0, SEEK_END) != 0) {
                result = 5;
            } else {
                long size = ftell(file);
                if (size < 0) {
                    result = 5;
                } else if (size > 0x10000) {
                    result = 3;
                } else if ((header_len >= 12 &&
                            memcmp(header, "PCM86 DATA\n\0", 12) == 0) ||
                           (header_len >= 30 &&
                            memcmp(header, "ADPCM DATA for  PMD ver.4.4-  ", 30) == 0)) {
                    result = 0;
                } else {
                    result = 4;
                }
            }
        }
        fclose(file);
    }
    if (trace->log != NULL) {
        fprintf(trace->log, "p86 read %s %u\n", filename, (unsigned)result);
    }
    return result;
}

static const struct mc_drv_p86 trace_p86 = {
    .is_busy = trace_p86_is_busy,
    .get_version = trace_p86_get_version,
    .read_file = trace_p86_read_file,
};

static uint16_t adpcm_address(const struct trace *trace) {
    unsigned shift = (trace->adpcm_regs[0x01] & 0x03) != 0 ? 5 : 2;
    unsigned address = trace->adpcm_regs[0x02] | ((unsigned)trace->adpcm_regs[0x03] << 8);
    return (uint16_t)((address << shift) & 0xFFFF);
}

static void adpcm_write_register(struct trace *trace, uint8_t reg, uint8_t value) {
    if (reg >= sizeof(trace->adpcm_regs)) return;
    trace->adpcm_regs[reg] = value;
    switch (reg) {
    case 0x00:
        trace->adpcm_external = (value & 0x20) != 0;
        trace->adpcm_record = (value & 0x40) != 0;
        trace->adpcm_dummy = trace->adpcm_external && !trace->adpcm_record ? 2 : 0;
        break;
    case 0x03:
        trace->adpcm_addr = adpcm_address(trace);
        break;
    case 0x08:
        if (trace->adpcm_record && trace->adpcm_external) {
            if (trace->adpcm_dummy != 0) {
                trace->adpcm_dummy = 0;
                trace->adpcm_addr = adpcm_address(trace);
            }
            trace->adpcm_mem[trace->adpcm_addr++] = value;
        }
        break;
    default:
        break;
    }
}

static uint8_t adpcm_read_data(struct trace *trace) {
    if (!trace->adpcm_external || trace->adpcm_record) return 0xFF;
    if (trace->adpcm_dummy != 0) {
        trace->adpcm_dummy--;
        trace->adpcm_addr = adpcm_address(trace);
        return 0;
    }
    return trace->adpcm_mem[trace->adpcm_addr++];
}

static uint8_t trace_hw_inb(uint16_t port, void *user_data) {
    struct trace *trace = user_data;
    if (port == trace->fm2_port1) return 0x08;
    if (port == trace->fm2_port2) return adpcm_read_data(trace);
    if (port == trace->mmask_port) return trace->mmask_value;
    return 0x08;
}

static void trace_hw_outb(uint16_t port, uint8_t value, void *user_data) {
    struct trace *trace = user_data;
    if (port == trace->fm2_port1) {
        trace->addr = value;
    } else if (port == trace->fm2_port2) {
        if (trace->addr < 0x20) adpcm_write_register(trace, trace->addr, value);
    } else if (port == trace->mmask_port) {
        trace->mmask_value = value;
    }
}

static const struct mc_hw trace_hw = {
    .inb = trace_hw_inb,
    .outb = trace_hw_outb,
};

static bool parse_board(const char *name, uint8_t *board) {
    if (strcmp(name, "pmd") == 0) {
        *board = 0;
    } else if (strcmp(name, "pmdb2") == 0) {
        *board = 1;
    } else if (strcmp(name, "pmd86") == 0) {
        *board = 2;
    } else if (strcmp(name, "pmdppz") == 0) {
        *board = 4;
    } else if (strcmp(name, "pmdppze") == 0) {
        *board = 5;
    } else {
        return false;
    }
    return true;
}

int main(int argc, char **argv) {
    bool resident = false;
    bool pps = false;
    bool ppz8 = false;
    bool p86 = false;
    const char *board = "pmdb2";
    const char *log_path = NULL;
    int arg = 1;
    while (arg < argc && strncmp(argv[arg], "--", 2) == 0) {
        if (strcmp(argv[arg], "--pmd-resident") == 0) {
            resident = true;
            arg++;
        } else if (strcmp(argv[arg], "--driver") == 0) {
            if (arg + 1 >= argc) {
                fprintf(stderr, "--driver requires a file name\n");
                return 1;
            }
            const char *driver = argv[arg + 1];
            if (strcmp(driver, "pps") == 0) {
                pps = true;
            } else if (strcmp(driver, "ppz8") == 0) {
                ppz8 = true;
            } else if (strcmp(driver, "p86") == 0) {
                p86 = true;
            } else {
                fprintf(stderr, "unknown driver %s\n", driver);
                return 1;
            }
            arg += 2;
        } else if (strcmp(argv[arg], "--board") == 0) {
            if (arg + 1 >= argc) {
                fprintf(stderr, "--board requires a board name\n");
                return 1;
            }
            board = argv[arg + 1];
            arg += 2;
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
    trace.pcm.pcmends = 0x26;
    trace.work.fm2_port1 = 0x18c;
    trace.work.fm2_port2 = 0x18e;
    trace.work.key_check = 1;
    trace.work.pcm_gs_flag = 0;
    trace.work.wait_clock = 1;
    trace.work.pcm_access = 0;
    trace.work.adpcm_wait = 0;
    trace.work.partmask = &trace.partmask;
    trace.fm2_port1 = trace.work.fm2_port1;
    trace.fm2_port2 = trace.work.fm2_port2;
    if (!parse_board(board, &trace.board_type)) {
        fprintf(stderr, "unknown board %s\n", board);
        return 1;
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
    mc.hw = &trace_hw;
    mc.pmd = resident ? &trace_pmd : NULL;
    mc.pps = pps ? &trace_pps : NULL;
    mc.ppz8 = ppz8 ? &trace_ppz8 : NULL;
    mc.p86 = p86 ? &trace_p86 : NULL;
    mc.user_data = &trace;
    mc_init(&mc);
    mc_main(&mc, cmdline);

    if (trace.log != NULL && fclose(trace.log) != 0) {
        perror(log_path);
        return 1;
    }
    return 0;
}
