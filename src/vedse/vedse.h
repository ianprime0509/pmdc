#ifndef PMDC_VEDSE_H
#define PMDC_VEDSE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __GNUC__
// The standard C noreturn attribute is not a property of function types and
// can't be used on function pointers, so we can't use it here.
#define PMDC_NORETURN __attribute__((noreturn))
#define PMDC_NONSTRING __attribute__((nonstring))
#else
#define PMDC_NORETURN
#define PMDC_NONSTRING
#endif

struct vedse;

// The vtable for system functions.
// Reference for DOS INT 21 functions: https://www.stanislavs.org/helppc/int_21.html
//
// All system interactions are done via these functions, which mostly correspond
// to DOS system functions. An implementation of this vtable using the C
// standard library I/O functionality is available in vedse_stdio.c, but other
// implementations are possible if desired.
//
// To increase the flexibility of possible system function implementations, all
// vtable functions accept a user_data parameter, which is passed as the
// user_data set in the vedse "global" structure.
struct vedse_sys {
    // DOS INT 21,2
    void (*putc)(char c, void *user_data);
    // DOS INT 21,9
    // As in the original, mes is $-terminated rather than null-terminated: a
    // NUL byte is text to print, because the printed fixed-width fields (e.g.
    // vname) carry NUL padding.
    void (*print)(const char *mes, void *user_data);
    // DOS INT 21,A
    // Buffered line input. On entry buffer[0] holds the maximum number of
    // characters to read; on return buffer[1] holds the number of characters
    // read, and they start at buffer[2], terminated by a carriage return
    // (:355, :433). Like DOS, the implementation echoes the input and erases
    // the last character on a backspace.
    void (*line_input)(char *buffer, void *user_data);
    // DOS INT 21,3C
    void *(*create)(const char *filename, void *user_data);
    // DOS INT 21,3D
    void *(*open)(const char *filename, void *user_data);
    // DOS INT 21,3E
    int (*close)(void *file, void *user_data);
    // DOS INT 21,3F
    int (*read)(void *file, void *dest, uint16_t n, uint16_t *read, void *user_data);
    // DOS INT 21,40
    int (*write)(void *file, void *data, uint16_t n, void *user_data);
    // DOS INT 21,4C
    PMDC_NORETURN void (*exit)(int status, void *user_data);
};

// A keystroke as returned by the keyboard BIOS.
struct vedse_key {
    uint8_t chr;  // register AL
    uint8_t scan; // register AH
};

// The vtable for hardware interaction functions.
//
// The editor accesses the FM chip directly through the ports stored in
// fm_port1/fm_port2, including the 0AAh probe value that port_check writes and
// reads back through the FM data port, the OPNA ID port 0A460h, which it reads
// and switches off and on, and the FM data port mask registers. It also writes
// 5Fh as a settle delay, and reads the keyboard through the BIOS. An
// implementation must model the FM chip and the keyboard; the 5Fh delay port may
// be recorded or ignored.
//
// The original brackets its FM accesses with cli/sti and uses inline `loop $`
// settle delays; the host owns exclusion and chip timing. As in the PMD
// translation, the original's absolute reads of the EPSON machine ID in the ROM
// at 0FD80:0002/0004 (:1213, :1277) are omitted, so an EPSON host is treated
// like any other.
struct vedse_hw {
    // Raw port I/O.
    uint8_t (*inb)(uint16_t port, void *user_data);
    void (*outb)(uint16_t port, uint8_t v, void *user_data);

    // The keyboard BIOS. The editor drives the keyboard through INT 18h.
    // INT 18h, AH=01h: checks whether a keystroke is available without removing
    // it, reporting it in *key. Returns false when the key buffer is empty
    // (:147).
    bool (*check_key)(struct vedse_key *key, void *user_data);
    // INT 18h, AH=00h: reads a keystroke and removes it from the key buffer
    // (:159).
    struct vedse_key (*get_key)(void *user_data);
    // INT 18h, AH=05h: reads a keystroke and removes it if one is available,
    // reporting it in *key. Returns false when the key buffer is empty (:262).
    bool (*get_key_check)(struct vedse_key *key, void *user_data);
    // INT 18h, AH=04h: reads the keystroke bitmap byte selected by index and
    // returns its value (:235).
    uint8_t (*key_bitmap)(uint8_t index, void *user_data);
};

// :1447
// A keyboard-playback entry in sound_buffer. tone is the value written to the
// FM fnum registers, and key and bit are the keyboard group and bit the key is
// read through (INT 18h, AH=04h).
struct vedse_sound {
    // The tone value.
    uint16_t tone;
    // The keyboard group.
    uint8_t key;
    // The bit mask within the group.
    uint8_t bit;
};

// :1596
// An edit parameter entry in table. offset is the byte offset within a voice
// slot (or -1 for the voice number), max is the maximum value, rot is the bit
// rotation (or -1 for the special SSG-EG case), opnadr is the base FM register
// address, and locate is the escape sequence positioning the cursor for it.
struct vedse_param {
    int8_t offset;
    uint8_t max;
    int8_t rot;
    uint8_t opnadr;
    // The original's 9 bytes hold the escape sequence and its "$" terminator,
    // with no room for a NUL, so the array is nonstring: a string literal
    // initializer drops its implicit terminator.
    char locate[9] PMDC_NONSTRING;
};

// struct vedse contains the global state of the VEDSE process. The original
// assembly implementation simply used global variables, but this translation
// moves all global state into this struct to improve its flexibility of use.
//
// The fields follow the original data segment order (:1382-1664). As in the MC
// and PMD translations, the read-only tables (key_table, sound_c_table,
// sound_buffer, and table) stay in the struct alongside the rest of the data
// segment, even though the editor never writes them.
struct vedse {
    // :1382
    uint8_t voice_number;
    // The currently selected edit parameter, a pointer into table.
    struct vedse_param *cursor;

    // :1385
    uint16_t fm_port1;
    uint16_t fm_port2;
    uint8_t board;
    uint8_t octarb;

    // :1390
    uint8_t mml_mes;
    uint8_t mml_vnum;
    // A pointer into table to the parameter currently being written to MML.
    struct vedse_param *mml_param;

    // :1394
    uint8_t notice_flag;

    // :1396
    // The scan codes of the editor command keys, in key_jumptable order.
    uint8_t key_table[21];
    // :1420 key_jumptable
    // Omitted: its entries are code addresses, so, like pmd's int60_jumptable,
    // it is translated as a switch over the key index with the key handlers,
    // not as data.

    // :1443
    // The scan codes that trigger keyboard playback, in sound_buffer order.
    uint8_t sound_c_table[20];
    // :1447
    struct vedse_sound sound_buffer[20];

    // :1577
    // The note name shown at the key push position, printed after keypush_mes.
    // The trailing '$' terminates the string, as in the original.
    char keypush_dat[3];
    // :1582
    // The voice name, printed after vname_mes. The trailing '$' terminates the
    // string; the 7 bytes before it are printed as-is, NUL padding included.
    char vname[8];

    // :1594
    // The edit parameter table. The labels within it are at indices 0 (table),
    // 1 (able_lf), 2 (t_fbl), 11 (able_up), 44 (able_dw), and 54 (able_rg).
    struct vedse_param table[11 * 5];

    // :1657
    // Saved edit parameter values (push, pop, and exchange).
    uint8_t push_buffer[25];

    // :1659
    // Buffered line input (INT 21h, AH=0Ah) scratch buffer.
    char buffer[128];
    char ff_filename[128];
    char mml_filename[128];
    char mml_buffer[512];
    uint8_t ff_buffer[32 * 256];
    uint8_t ff_buffer2[32 * 256];

    const struct vedse_sys *sys;
    const struct vedse_hw *hw;
    void *user_data;
};

// Initializes the global state of the program. The caller must set sys, hw, and
// user_data first; vedse_init preserves them.
void vedse_init(struct vedse *vedse);
// Runs the program.
void vedse_main(struct vedse *vedse, char *cmdline);

#endif
