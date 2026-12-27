// The trace-driven VEDSE test host.
//
// Executes a .RUN script against the translated editor, recording the same
// event stream that test/vedse/repro.py captures from the original VEDSE.EXE
// under Unicorn. The editor is interactive: it blocks on the keyboard and its
// observable output is the terminal, so there is no timer model and no timer
// clock in the trace. The fake board model here is mirrored one-for-one in
// repro.py; keep the two in step.
//
// The editor's keyboard reads are driven by the script's key actions. Each
// keyboard vtable call enacts at most one queued key event, in script order:
// releases are enacted at any call, presses only at a call that needs a
// keystroke. This is deterministic and matches repro.py's INT 18h model.

#include "vedse.h"

#include <ctype.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Every key the editor's tables know, plus the PC-98 keys the terminal backend
// stands in for. A music key carries the keyboard bitmap group and bit its
// sound_buffer entry is read through (:1447); command keys touch no bitmap.
struct key_def {
    const char *name;
    uint8_t scan;
    uint8_t chr;
    uint8_t group;
    uint8_t bit;
    bool music;
};

// The music keys of sound_c_table (:1443) and sound_buffer (:1447), in that
// order, with the PC-98 scan code and the character the key produces. A press
// is matched by either the key's own code or the character it makes, so both
// `;` and `:` name the same key.
static const struct key_def music_keys[] = {
    {"a", 0x1d, 'a', 0x03, 0x20, true}, // A-
    {"z", 0x29, 'z', 0x05, 0x02, true}, // A
    {"s", 0x1e, 's', 0x03, 0x40, true}, // B-
    {"x", 0x2a, 'x', 0x05, 0x04, true}, // B
    {"c", 0x2b, 'c', 0x05, 0x08, true}, // C
    {"f", 0x20, 'f', 0x04, 0x01, true}, // D-
    {"v", 0x2c, 'v', 0x05, 0x10, true}, // D
    {"g", 0x21, 'g', 0x04, 0x02, true}, // E-
    {"b", 0x2d, 'b', 0x05, 0x20, true}, // E
    {"n", 0x2e, 'n', 0x05, 0x40, true}, // F
    {"j", 0x23, 'j', 0x04, 0x08, true}, // G-
    {"m", 0x2f, 'm', 0x05, 0x80, true}, // G
    {"k", 0x24, 'k', 0x04, 0x10, true}, // A-
    {",", 0x30, ',', 0x06, 0x01, true}, // A
    {"l", 0x25, 'l', 0x04, 0x20, true}, // B-
    {".", 0x31, '.', 0x06, 0x02, true}, // B
    {"/", 0x32, '/', 0x06, 0x04, true}, // C
    {";", 0x27, ':', 0x04, 0x80, true}, // D-
    {"-", 0x33, '_', 0x06, 0x08, true}, // D
    {"]", 0x28, ']', 0x05, 0x01, true}, // E-
};

// The editor's command keys, named as VEDSE.DOC and the on-screen help name
// them. The terminal backend maps the same keys (vedse_terminal.c).
static const struct key_def command_keys[] = {
    {"esc", 0x00, 0x1b, 0, 0, false},
    {"rollup", 0x36, 0, 0, 0, false},
    {"rolldown", 0x37, 0, 0, 0, false},
    {"up", 0x3a, 0, 0, 0, false},
    {"down", 0x3d, 0, 0, 0, false},
    {"left", 0x3b, 0, 0, 0, false},
    {"right", 0x3c, 0, 0, 0, false},
    {"cr", 0x1c, '\r', 0, 0, false},
    {"q", 0x10, 'q', 0, 0, false},
    {"ins", 0x38, 0, 0, 0, false},
    {"del", 0x39, 0, 0, 0, false},
    {"f1", 0x62, 0, 0, 0, false},
    {"f2", 0x63, 0, 0, 0, false},
    {"f3", 0x64, 0, 0, 0, false},
    {"f4", 0x65, 0, 0, 0, false},
    {"f6", 0x67, 0, 0, 0, false},
    {"f7", 0x68, 0, 0, 0, false},
    {"f8", 0x69, 0, 0, 0, false},
    {"f9", 0x6a, 0, 0, 0, false},
    {"f10", 0x6b, 0, 0, 0, false},
    {"help", 0x3f, 0, 0, 0, false},
};

enum {
    max_events = 4096,
    keyboard_queue_size = 16,
    keyboard_groups = 16,
};

enum event_kind {
    event_press,
    event_release,
};

struct trace_event {
    enum event_kind kind;
    const struct key_def *key;
};

struct trace_file {
    FILE *fp;
    bool writing;
    char name[256];
    uint8_t *data;
    size_t len;
    size_t capacity;
};

struct board {
    enum {
        board_26k,
        board_86b,
        board_none,
    } kind;
    // The declared chip's base ports, or 0 when no board is declared.
    uint16_t base;
    // True when the declared board has an OPNA ID port (the 86B).
    bool opna;
    // The first chip's register select and last data write. Register FFh is
    // the probe check_86b makes, and the last data byte is what the 0AAh probe
    // reads back.
    uint8_t addr1;
    uint8_t latch1;
    // The second chip's last data write, read by check_86b.
    uint8_t latch2;
    bool opna_on;
};

struct trace {
    FILE *log;
    const char *cases_dir;
    const char *name;

    struct board board;
    // True when the declared chip is the YM2608 (the 86B's OPNA).
    bool chip_ym2608;

    // The script's main command line and its key events, in order.
    char *main_opts;
    struct trace_event events[max_events];
    size_t event_count;
    size_t event_next;

    // The keyboard: keys the editor has not read yet, and the held-key bitmap
    // INT 18h, AH=04h reports.
    struct vedse_key queue[keyboard_queue_size];
    size_t queue_head;
    size_t queue_length;
    uint8_t bitmap[keyboard_groups];

    // A run of consecutive `print` calls is one log line; it is closed by the
    // next non-print event. This makes the event stream independent of where
    // the translation splits a string the original prints in one DOS call.
    bool print_open;

    bool reads;
};

static jmp_buf exit_jmp;
static int exit_status;
static struct trace trace;

static void fail(const char *format, ...) __attribute__((noreturn, format(printf, 1, 2)));
static void fail(const char *format, ...) {
    va_list args;
    va_start(args, format);
    fputs("vedse-trace: ", stderr);
    vfprintf(stderr, format, args);
    fputc('\n', stderr);
    va_end(args);
    exit(EXIT_FAILURE);
}

static void *xmalloc(size_t size) {
    void *memory = malloc(size != 0 ? size : 1);
    if (memory == NULL) fail("out of memory");
    return memory;
}

static char *xstrdup(const char *s) {
    size_t len = strlen(s);
    char *copy = xmalloc(len + 1);
    memcpy(copy, s, len + 1);
    return copy;
}

static char *trim(char *s) {
    while (*s != '\0' && isspace((unsigned char)*s)) s++;
    char *end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1])) end--;
    *end = '\0';
    return s;
}

// -- Console --------------------------------------------------------------

static void close_print(void) {
    if (!trace.print_open) return;
    fputs("\"\n", trace.log);
    trace.print_open = false;
}

static void escape_bytes(FILE *out, const char *bytes, size_t len, char quote) {
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)bytes[i];
        switch (c) {
        case '\\': fputs("\\\\", out); break;
        case '\r': fputs("\\r", out); break;
        case '\n': fputs("\\n", out); break;
        case '\t': fputs("\\t", out); break;
        case 0x1b: fputs("\\e", out); break;
        default:
            if (c == (unsigned char)quote) {
                fputc('\\', out);
                fputc((int)c, out);
            } else if (c < 0x20 || c == 0x7f) {
                fprintf(out, "\\x%02x", c);
            } else {
                fputc((int)c, out);
            }
        }
    }
}

// The editor's print path is $-terminated, as the original's DOS output is, so
// a NUL byte is logged rather than ending the message: the fixed-width vname
// field prints its NUL padding to blank the tail of the previous name.
static void log_print(const char *mes) {
    if (!trace.print_open) {
        fputs("print \"", trace.log);
        trace.print_open = true;
    }
    size_t len = 0;
    while (mes[len] != '$') len++;
    escape_bytes(trace.log, mes, len, '"');
}

static void log_putc(char c) {
    close_print();
    fputs("putc '", trace.log);
    escape_bytes(trace.log, &c, 1, '\'');
    fputs("'\n", trace.log);
}

// -- Files ----------------------------------------------------------------

static bool has_mml_extension(const char *name) {
    size_t len = strlen(name);
    if (len < 4) return false;
    static const char suffix[] = ".MML";
    for (size_t i = 0; i < 4; i++) {
        if (toupper((unsigned char)name[len - 4 + i]) != (unsigned char)suffix[i]) {
            return false;
        }
    }
    return true;
}

// Records a file the editor wrote when it is closed. MML files are text and
// are logged as one escaped string; every other file (the FF banks) is logged
// as bytes, with a trailing zero run compressed because banks are zero-padded
// to their last voice.
static void log_file(const char *name, const uint8_t *data, size_t len) {
    close_print();
    if (has_mml_extension(name)) {
        fprintf(trace.log, "mml %s \"", name);
        escape_bytes(trace.log, (const char *)data, len, '"');
        fputs("\"\n", trace.log);
        return;
    }
    fprintf(trace.log, "ff %s", name);
    size_t keep = len;
    while (keep > 0 && data[keep - 1] == 0) keep--;
    for (size_t i = 0; i < keep; i++) fprintf(trace.log, " %02x", data[i]);
    if (len - keep != 0) fprintf(trace.log, " %zu zero bytes", len - keep);
    fputc('\n', trace.log);
}

// -- Keyboard model -------------------------------------------------------

static bool events_left(void) {
    return trace.event_next < trace.event_count;
}

static void enact_one(void) {
    const struct trace_event *event = &trace.events[trace.event_next++];
    const struct key_def *key = event->key;
    if (event->kind == event_release) {
        if (key->music) trace.bitmap[key->group] &= (uint8_t)~key->bit;
        return;
    }
    if (key->music) trace.bitmap[key->group] |= key->bit;
    if (trace.queue_length == keyboard_queue_size) fail("keyboard buffer overflow");
    size_t index = (trace.queue_head + trace.queue_length) % keyboard_queue_size;
    trace.queue[index] = (struct vedse_key){.chr = key->chr, .scan = key->scan};
    trace.queue_length++;
}

// Releases are enacted at any keyboard call; a press waits for a call that
// needs a keystroke, so a key stays held until its release comes up.
static void pump_releases(void) {
    while (events_left() && trace.events[trace.event_next].kind == event_release) {
        enact_one();
    }
}

static void pump_key(void) {
    pump_releases();
    while (trace.queue_length == 0 && events_left()) enact_one();
    if (trace.queue_length == 0) {
        fail("the editor asked for a key, but the script has no more input");
    }
}

static struct vedse_key keyboard_take(void) {
    pump_key();
    struct vedse_key key = trace.queue[trace.queue_head];
    trace.queue_head = (trace.queue_head + 1) % keyboard_queue_size;
    trace.queue_length--;
    return key;
}

// -- System vtable --------------------------------------------------------

static void sys_putc(char c, void *user_data) {
    (void)user_data;
    log_putc(c);
}

static void sys_print(const char *mes, void *user_data) {
    (void)user_data;
    log_print(mes);
}

static void sys_line_input(char *buffer, void *user_data) {
    (void)user_data;
    // DOS counts the terminating carriage return against the maximum.
    unsigned max = (unsigned char)buffer[0];
    if (max != 0) max--;
    unsigned n = 0;
    while (n < max) {
        struct vedse_key key = keyboard_take();
        if (key.chr == '\r' || key.chr == '\n') break;
        if (key.chr == 0) continue;
        buffer[2 + n++] = (char)key.chr;
        log_putc((char)key.chr);
    }
    buffer[1] = (char)n;
    buffer[2 + n] = '\r';
    log_putc('\r');
    log_putc('\n');
}

static struct trace_file *file_handle(void *file) {
    return file;
}

static void *sys_create(const char *filename, void *user_data) {
    (void)user_data;
    struct trace_file *handle = xmalloc(sizeof(*handle));
    memset(handle, 0, sizeof(*handle));
    handle->fp = fopen(filename, "wb");
    if (handle->fp == NULL) {
        free(handle);
        return NULL;
    }
    handle->writing = true;
    snprintf(handle->name, sizeof(handle->name), "%s", filename);
    return handle;
}

static void *sys_open(const char *filename, void *user_data) {
    (void)user_data;
    struct trace_file *handle = xmalloc(sizeof(*handle));
    memset(handle, 0, sizeof(*handle));
    handle->fp = fopen(filename, "rb");
    if (handle->fp == NULL) {
        free(handle);
        return NULL;
    }
    snprintf(handle->name, sizeof(handle->name), "%s", filename);
    return handle;
}

static int sys_close(void *file, void *user_data) {
    (void)user_data;
    struct trace_file *handle = file_handle(file);
    int result = fclose(handle->fp);
    if (handle->writing) log_file(handle->name, handle->data, handle->len);
    free(handle->data);
    free(handle);
    return result;
}

static int sys_read(void *file, void *dest, uint16_t n, uint16_t *read, void *user_data) {
    (void)user_data;
    *read = (uint16_t)fread(dest, 1, n, file_handle(file)->fp);
    return ferror(file_handle(file)->fp);
}

static int sys_write(void *file, void *data, uint16_t n, void *user_data) {
    (void)user_data;
    struct trace_file *handle = file_handle(file);
    if (ferror(handle->fp) || fwrite(data, 1, n, handle->fp) < n) return 1;
    if (handle->writing && n != 0) {
        if (handle->len + n > handle->capacity) {
            size_t capacity = handle->capacity != 0 ? handle->capacity : 256;
            while (capacity < handle->len + n) capacity *= 2;
            uint8_t *grown = realloc(handle->data, capacity);
            if (grown == NULL) fail("out of memory");
            handle->data = grown;
            handle->capacity = capacity;
        }
        memcpy(handle->data + handle->len, data, n);
        handle->len += n;
    }
    return 0;
}

static PMDC_NORETURN void sys_exit(int status, void *user_data) {
    (void)user_data;
    exit_status = status;
    longjmp(exit_jmp, 1);
}

static const struct vedse_sys trace_sys = {
    .putc = sys_putc,
    .print = sys_print,
    .line_input = sys_line_input,
    .create = sys_create,
    .open = sys_open,
    .close = sys_close,
    .read = sys_read,
    .write = sys_write,
    .exit = sys_exit,
};

// -- Hardware vtable ------------------------------------------------------

static bool candidate_port(uint16_t base, uint16_t port) {
    return port >= base && port < base + 8 && (port - base) % 2 == 0;
}

// The base of the candidate chip a port belongs to, or 0 if it is not one.
static uint16_t candidate_base(uint16_t port) {
    static const uint16_t bases[] = {0x088, 0x188, 0x288, 0x388};
    for (size_t i = 0; i < sizeof(bases) / sizeof(bases[0]); i++) {
        if (candidate_port(bases[i], port)) return bases[i];
    }
    return 0;
}

static uint8_t board_inb(uint16_t port) {
    struct board *board = &trace.board;
    uint16_t base = candidate_base(port);
    if (base != 0) {
        if (base != board->base) return 0xFF;
        if (port == board->base) return 0x00;
        if (port == board->base + 2) {
            // The OPNA answers register FFh with 1, which check_86b probes
            // for; the probe value is echoed by an absent or YM2203 chip.
            if (board->opna && board->addr1 == 0xFF) return 0x01;
            return board->latch1;
        }
        if (port == board->base + 4) return board->opna_on ? 0x00 : 0xFF;
        if (port == board->base + 6) return board->latch2;
        return 0xFF;
    }
    if (port == 0xA460) return board->opna ? 0x00 : 0xFF;
    fail("unmodelled port read %#x", port);
}

static void board_outb(uint16_t port, uint8_t value) {
    struct board *board = &trace.board;
    uint16_t base = candidate_base(port);
    if (base != 0) {
        if (base != board->base) return;
        if (port == board->base) {
            board->addr1 = value;
        } else if (port == board->base + 2) {
            board->latch1 = value;
        } else if (port == board->base + 6) {
            board->latch2 = value;
        }
        return;
    }
    if (port == 0xA460) {
        board->opna_on = (value & 1) != 0;
        return;
    }
    fail("unmodelled port write %#x = %#x", port, value);
}

static uint8_t hw_inb(uint16_t port, void *user_data) {
    (void)user_data;
    uint8_t value = board_inb(port);
    if (trace.reads) {
        close_print();
        fprintf(trace.log, "inb %x\n", port);
    }
    return value;
}

static void hw_outb(uint16_t port, uint8_t value, void *user_data) {
    (void)user_data;
    // 5Fh is the editor's settle-delay port: host-owned, and written up to
    // thousands of times per note, so it is neither recorded nor modelled.
    if (port == 0x5F) return;
    close_print();
    fprintf(trace.log, "outb %x %x\n", port, value);
    board_outb(port, value);
}

static bool hw_check_key(struct vedse_key *key, void *user_data) {
    (void)user_data;
    pump_key();
    *key = trace.queue[trace.queue_head];
    return true;
}

static struct vedse_key hw_get_key(void *user_data) {
    (void)user_data;
    return keyboard_take();
}

static bool hw_get_key_check(struct vedse_key *key, void *user_data) {
    (void)user_data;
    pump_releases();
    if (trace.queue_length == 0) return false;
    *key = trace.queue[trace.queue_head];
    trace.queue_head = (trace.queue_head + 1) % keyboard_queue_size;
    trace.queue_length--;
    return true;
}

static uint8_t hw_key_bitmap(uint8_t index, void *user_data) {
    (void)user_data;
    pump_releases();
    if (index >= keyboard_groups) return 0;
    // A bit that is still held with no further input is a script that forgot
    // the key-release; the editor's note hold loop would never end.
    if (trace.bitmap[index] != 0 && !events_left()) {
        fail("keyboard bitmap %u is still held, but the script has no more input", index);
    }
    return trace.bitmap[index];
}

static const struct vedse_hw trace_hw = {
    .inb = hw_inb,
    .outb = hw_outb,
    .check_key = hw_check_key,
    .get_key = hw_get_key,
    .get_key_check = hw_get_key_check,
    .key_bitmap = hw_key_bitmap,
};

// -- Script ---------------------------------------------------------------

static bool read_file(const char *path, char **data, size_t *len) {
    FILE *file = fopen(path, "rb");
    if (file == NULL) return false;
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return false;
    }
    long size = ftell(file);
    if (size < 0 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return false;
    }
    char *buffer = xmalloc((size_t)size + 1);
    size_t read = fread(buffer, 1, (size_t)size, file);
    fclose(file);
    if (read != (size_t)size) {
        free(buffer);
        return false;
    }
    buffer[read] = '\0';
    *data = buffer;
    *len = read;
    return true;
}

static const struct key_def *find_key(const char *name) {
    for (size_t i = 0; i < sizeof(music_keys) / sizeof(music_keys[0]); i++) {
        if (strcmp(name, music_keys[i].name) == 0) return &music_keys[i];
    }
    for (size_t i = 0; i < sizeof(command_keys) / sizeof(command_keys[0]); i++) {
        if (strcmp(name, command_keys[i].name) == 0) return &command_keys[i];
    }
    // A digit key is read by its character (:150); it has no scan code entry
    // in the editor's tables, as for the terminal backend.
    static const struct key_def digits[10] = {
        {"0", 0xff, '0', 0, 0, false}, {"1", 0xff, '1', 0, 0, false},
        {"2", 0xff, '2', 0, 0, false}, {"3", 0xff, '3', 0, 0, false},
        {"4", 0xff, '4', 0, 0, false}, {"5", 0xff, '5', 0, 0, false},
        {"6", 0xff, '6', 0, 0, false}, {"7", 0xff, '7', 0, 0, false},
        {"8", 0xff, '8', 0, 0, false}, {"9", 0xff, '9', 0, 0, false},
    };
    for (size_t i = 0; i < sizeof(digits) / sizeof(digits[0]); i++) {
        if (strcmp(name, digits[i].name) == 0) return &digits[i];
    }
    return NULL;
}

static void script_header(const char *key, char *value) {
    if (strcmp(key, "board") == 0) {
        if (strcmp(value, "26K") == 0) {
            trace.board.kind = board_26k;
        } else if (strcmp(value, "86B") == 0) {
            trace.board.kind = board_86b;
        } else if (strcmp(value, "none") == 0) {
            trace.board.kind = board_none;
        } else {
            fail("unsupported board '%s'", value);
        }
    } else if (strcmp(key, "chip") == 0) {
        if (strcmp(value, "YM2203") == 0) {
            trace.chip_ym2608 = false;
        } else if (strcmp(value, "YM2608") == 0) {
            trace.chip_ym2608 = true;
        } else {
            fail("unsupported chip '%s'", value);
        }
    } else if (strcmp(key, "files") == 0) {
        // The fixtures the harness copies into the run directory; the trace
        // host opens them by name, so there is nothing to do here.
    } else if (strcmp(key, "reads") == 0) {
        trace.reads = strcmp(value, "on") == 0;
    } else {
        fail("unknown header '%s'", key);
    }
}

static void add_event(enum event_kind kind, const char *name) {
    if (trace.event_count == max_events) fail("too many key events");
    const struct key_def *key = find_key(name);
    if (key == NULL) fail("unknown key '%s'", name);
    trace.events[trace.event_count++] = (struct trace_event){.kind = kind, .key = key};
}

static void parse_script(const char *path) {
    char *data;
    size_t len;
    if (!read_file(path, &data, &len)) fail("cannot read %s", path);

    // Header comments come first; every other line is an action. The key
    // actions are collected, in order, as the editor's input stream, and the
    // main action's command line is remembered. `main` then runs the editor,
    // which consumes the input as it reads the keyboard; the actions are not
    // themselves executed in file order.
    char *line = data;
    bool seen_action = false;
    bool seen_main = false;
    while (line != NULL && *line != '\0') {
        char *next = strchr(line, '\n');
        if (next != NULL) *next++ = '\0';
        char *current = line;
        line = next;
        if (*current == '\r') continue;
        if (current[0] == ';') {
            if (seen_action) continue;
            char *colon = strchr(current + 1, ':');
            if (colon == NULL) continue;
            *colon = '\0';
            char *key = trim(current + 1);
            for (char *p = key; *p != '\0'; p++) *p = (char)tolower((unsigned char)*p);
            script_header(key, trim(colon + 1));
            continue;
        }
        char *text = trim(current);
        if (*text == '\0') continue;
        seen_action = true;
        char *space = strchr(text, ' ');
        char *rest = "";
        if (space != NULL) {
            *space = '\0';
            rest = trim(space + 1);
        }
        if (strcmp(text, "main") == 0) {
            if (seen_main) fail("more than one main action");
            seen_main = true;
            trace.main_opts = xstrdup(rest);
        } else if (strcmp(text, "key-press") == 0) {
            add_event(event_press, rest);
        } else if (strcmp(text, "key-release") == 0) {
            add_event(event_release, rest);
        } else {
            fail("unknown action '%s'", text);
        }
    }
    free(data);
    if (!seen_main) fail("the script has no main action");
}

// -- Setup ----------------------------------------------------------------

static void setup_board(void) {
    // The 26K board is a YM2203 and the 86B an OPNA; a mismatch would make the
    // host answer the install probe differently from the reference.
    if (trace.board.kind == board_86b && !trace.chip_ym2608) {
        fail("Board: 86B needs Chip: YM2608");
    }
    if (trace.board.kind == board_26k && trace.chip_ym2608) {
        fail("Board: 26K needs Chip: YM2203");
    }
    if (trace.board.kind == board_26k) trace.board.base = 0x088;
    else if (trace.board.kind == board_86b) trace.board.base = 0x188;
    else trace.board.base = 0;

    if (trace.board.kind == board_86b) {
        trace.board.opna = true;
    }
    trace.board.addr1 = 0xFF;
    trace.board.latch1 = 0xFF;
    trace.board.latch2 = 0xFF;
}

int main(int argc, char **argv) {
    if (argc != 3) {
        fprintf(stderr, "usage: trace CASES-DIR NAME\n");
        return EXIT_FAILURE;
    }
    trace.cases_dir = argv[1];
    trace.name = argv[2];
    trace.board.kind = board_26k;

    char run_path[1024];
    snprintf(run_path, sizeof(run_path), "%s/%s.RUN", trace.cases_dir, trace.name);
    parse_script(run_path);
    setup_board();

    char log_path[1024];
    snprintf(log_path, sizeof(log_path), "%s.LOG", trace.name);
    trace.log = fopen(log_path, "wb");
    if (trace.log == NULL) fail("cannot create %s", log_path);

    struct vedse vedse = {0};
    vedse.sys = &trace_sys;
    vedse.hw = &trace_hw;
    vedse.user_data = &trace;
    vedse_init(&vedse);

    if (setjmp(exit_jmp) == 0) {
        vedse_main(&vedse, trace.main_opts);
        exit_status = 0;
    }
    close_print();
    fprintf(trace.log, "ret exit %02x\n", exit_status);

    if (fclose(trace.log) != 0) fail("cannot write %s", log_path);
    free(trace.main_opts);
    return EXIT_SUCCESS;
}
