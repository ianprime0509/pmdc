#include "vedse.h"

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#if lang == 256 * 'e' + 'n'
#include "strings_en.h"
#else
#include "strings_jp.h"
#endif

static uint8_t rol8(uint8_t value, unsigned count) {
    count &= 7;
    if (count == 0) return value;
    return (uint8_t)((value << count) | (value >> (8 - count)));
}

static uint8_t ror8(uint8_t value, unsigned count) {
    count &= 7;
    if (count == 0) return value;
    return (uint8_t)((value >> count) | (value << (8 - count)));
}

// The original keeps ff_buffer and ff_buffer2 adjacent, so the byte after the
// last record's name (voice_data + 32) is the first byte of ff_buffer2.
static uint8_t *next_record_byte(struct vedse *vedse, uint8_t *voice_data) {
    static_assert(offsetof(struct vedse, ff_buffer2) == offsetof(struct vedse, ff_buffer) + sizeof(vedse->ff_buffer), "ff_buffer2 must follow ff_buffer");
    size_t offset = (size_t)(voice_data - vedse->ff_buffer) + 32;
    if (offset < sizeof(vedse->ff_buffer)) return vedse->ff_buffer + offset;
    return vedse->ff_buffer2 + (offset - sizeof(vedse->ff_buffer));
}

static uint8_t inb(struct vedse *vedse, uint16_t port) {
    return vedse->hw->inb(port, vedse->user_data);
}

static void outb(struct vedse *vedse, uint16_t port, uint8_t value) {
    vedse->hw->outb(port, value, vedse->user_data);
}

// DOS.INC:12
static void print_mes(struct vedse *vedse, const char *mes) {
    vedse->sys->print(mes, vedse->user_data);
}

// DOS.INC:18
static void print_chr(struct vedse *vedse, char c) {
    vedse->sys->putc(c, vedse->user_data);
}

// DOS.INC:2
PMDC_NORETURN static void msdos_exit(struct vedse *vedse) {
    vedse->sys->exit(0, vedse->user_data);
}

// DOS.INC:7
PMDC_NORETURN static void error_exit(struct vedse *vedse, int status) {
    vedse->sys->exit(status, vedse->user_data);
}

enum {
    // :1418
    key_length = 21,
    // :1445
    sound_length = 20,
};

// :1396
static const uint8_t default_key_table[key_length] = {
    0x00, 0x36, 0x37, 0x3a, 0x3d, 0x3b, 0x3c, 0x1c, 0x10, 0x38,
    0x39, 0x62, 0x63, 0x64, 0x65, 0x67, 0x68, 0x69, 0x6a, 0x6b,
    0x3f,
};

// :1443
static const uint8_t default_sound_c_table[sound_length] = {
    0x1d, 0x29, 0x1e, 0x2a, 0x2b, 0x20, 0x2c, 0x21, 0x2d, 0x2e,
    0x23, 0x2f, 0x24, 0x30, 0x25, 0x31, 0x32, 0x27, 0x33, 0x28,
};

// :1447
static const struct vedse_sound default_sound_buffer[sound_length] = {
    {0x1ea, 0x03, 0x20}, // A-
    {0x208, 0x05, 0x02}, // A
    {0x227, 0x03, 0x40}, // B-
    {0x247, 0x05, 0x04}, // B
    {0x26a, 0x05, 0x08}, // C
    {0x28f, 0x04, 0x01}, // D-
    {0x2b6, 0x05, 0x10}, // D
    {0x2df, 0x04, 0x02}, // E-
    {0x30b, 0x05, 0x20}, // E
    {0x339, 0x05, 0x40}, // F
    {0x36a, 0x04, 0x08}, // G-
    {0x39e, 0x05, 0x80}, // G
    {0x3d5, 0x04, 0x10}, // A-
    {0x410, 0x06, 0x01}, // A
    {0x44e, 0x04, 0x20}, // B-
    {0x48f, 0x06, 0x02}, // B
    {0x4d4, 0x06, 0x04}, // C
    {0x51e, 0x04, 0x80}, // D-
    {0x56c, 0x06, 0x08}, // D
    {0x5be, 0x05, 0x01}, // E-
};

// :1594
// The entry order is: offset, max, rot, opnadr, locate. The offset, max, and
// rot values differ per row because the FM register bit layout differs between
// slots.
static const struct vedse_param default_table[11 * 5] = {
    {-1, 0xff,  0, 0x00, escp "[06;07H$"}, // num
    {24, 0x07,  0, 0xb0, escp "[06;11H$"}, // alg (able_lf)
    {24, 0x07,  3, 0xb0, escp "[06;15H$"}, // fbl (t_fbl)
    { 0, 0x00,  0, 0x00, escp "[00;00H$"}, // dummy
    { 0, 0x00,  0, 0x00, escp "[00;00H$"}, // dummy
    { 0, 0x00,  0, 0x00, escp "[00;00H$"}, // dummy
    { 0, 0x00,  0, 0x00, escp "[00;00H$"}, // dummy
    { 0, 0x00,  0, 0x00, escp "[00;00H$"}, // dummy
    { 0, 0x00,  0, 0x00, escp "[00;00H$"}, // dummy
    { 0, 0x00,  0, 0x00, escp "[00;00H$"}, // dummy
    { 0, 0x00,  0, 0x00, escp "[00;00H$"}, // dummy

    // able_up
    { 8, 0x1f,  0, 0x50, escp "[08;07H$"}, // ar
    {12, 0x1f,  0, 0x60, escp "[08;11H$"}, // dr
    {16, 0x1f,  0, 0x70, escp "[08;15H$"}, // sr
    {20, 0x0f,  0, 0x80, escp "[08;19H$"}, // rr
    {20, 0x0f,  4, 0x80, escp "[08;23H$"}, // sl
    { 4, 0x7f,  0, 0x40, escp "[08;27H$"}, // tl
    { 8, 0x03,  6, 0x50, escp "[08;31H$"}, // ks
    { 0, 0x0f,  0, 0x30, escp "[08;35H$"}, // ml
    { 0, 0x07,  4, 0x30, escp "[08;39H$"}, // dt
    {12, 0x01,  7, 0x60, escp "[08;43H$"}, // ams
    { 0, 0x0f, -1, 0x90, escp "[08;47H$"}, // seg

    {10, 0x1f,  0, 0x58, escp "[09;07H$"}, // ar
    {14, 0x1f,  0, 0x68, escp "[09;11H$"}, // dr
    {18, 0x1f,  0, 0x78, escp "[09;15H$"}, // sr
    {22, 0x0f,  0, 0x88, escp "[09;19H$"}, // rr
    {22, 0x0f,  4, 0x88, escp "[09;23H$"}, // sl
    { 6, 0x7f,  0, 0x48, escp "[09;27H$"}, // tl
    {10, 0x03,  6, 0x58, escp "[09;31H$"}, // ks
    { 2, 0x0f,  0, 0x38, escp "[09;35H$"}, // ml
    { 2, 0x07,  4, 0x38, escp "[09;39H$"}, // dt
    {14, 0x01,  7, 0x68, escp "[09;43H$"}, // ams
    { 2, 0x0f, -1, 0x98, escp "[09;47H$"}, // seg

    { 9, 0x1f,  0, 0x54, escp "[10;07H$"}, // ar
    {13, 0x1f,  0, 0x64, escp "[10;11H$"}, // dr
    {17, 0x1f,  0, 0x74, escp "[10;15H$"}, // sr
    {21, 0x0f,  0, 0x84, escp "[10;19H$"}, // rr
    {21, 0x0f,  4, 0x84, escp "[10;23H$"}, // sl
    { 5, 0x7f,  0, 0x44, escp "[10;27H$"}, // tl
    { 9, 0x03,  6, 0x54, escp "[10;31H$"}, // ks
    { 1, 0x0f,  0, 0x34, escp "[10;35H$"}, // ml
    { 1, 0x07,  4, 0x34, escp "[10;39H$"}, // dt
    {13, 0x01,  7, 0x64, escp "[10;43H$"}, // ams
    { 1, 0x0f, -1, 0x94, escp "[10;47H$"}, // seg

    // able_dw
    {11, 0x1f,  0, 0x5c, escp "[11;07H$"}, // ar
    {15, 0x1f,  0, 0x6c, escp "[11;11H$"}, // dr
    {19, 0x1f,  0, 0x7c, escp "[11;15H$"}, // sr
    {23, 0x0f,  0, 0x8c, escp "[11;19H$"}, // rr
    {23, 0x0f,  4, 0x8c, escp "[11;23H$"}, // sl
    { 7, 0x7f,  0, 0x4c, escp "[11;27H$"}, // tl
    {11, 0x03,  6, 0x5c, escp "[11;31H$"}, // ks
    { 3, 0x0f,  0, 0x3c, escp "[11;35H$"}, // ml
    { 3, 0x07,  4, 0x3c, escp "[11;39H$"}, // dt
    {15, 0x01,  7, 0x6c, escp "[11;43H$"}, // ams
    { 3, 0x0f, -1, 0x9c, escp "[11;47H$"}, // seg (able_rg)
};

// DISKMC.INC:5
static int diskread(struct vedse *vedse, const char *filename, void *dest, uint16_t buffer_size, uint16_t *length);
// DISKMC.INC:30
static int diskwrite(struct vedse *vedse, const char *filename, void *data, uint16_t n);
// DISKMC.INC:51
static void *opnhnd(struct vedse *vedse, const char *filename);
// DISKMC.INC:60
static int redhnd(struct vedse *vedse, void *file, void *dest, uint16_t n, uint16_t *read);
// DISKMC.INC:70
static int clohnd(struct vedse *vedse, void *file);
// DISKMC.INC:78
static void *makhnd(struct vedse *vedse, const char *filename);
// DISKMC.INC:89
static int wrihnd(struct vedse *vedse, void *file, void *data, uint16_t n);

// :177
static bool sound(struct vedse *vedse, uint8_t scan);
// :260
static void key_buffer_clear(struct vedse *vedse);
// :270
static uint8_t *param_oneup(struct vedse *vedse, uint8_t *voice_data, struct vedse_param *param);
// :282
static uint8_t *param_onedown(struct vedse *vedse, uint8_t *voice_data, struct vedse_param *param);
// :294
static void move_up(struct vedse *vedse, uint8_t *voice_data, struct vedse_param *param);
// :306
static void move_down(struct vedse *vedse, uint8_t *voice_data, struct vedse_param *param);
// :318
static void move_left(struct vedse *vedse, uint8_t *voice_data, struct vedse_param *param);
// :330
static void move_right(struct vedse *vedse, uint8_t *voice_data, struct vedse_param *param);
// :346
static uint8_t *param_input(struct vedse *vedse, uint8_t *voice_data, struct vedse_param *param);
// :374
static bool get_number(const char *input, uint8_t *result);
// :415
static void set_vname(struct vedse *vedse, uint8_t *voice_data, struct vedse_param *param);
// :463
static void oct_up(struct vedse *vedse);
// :475
static void oct_down(struct vedse *vedse);
// :487
static void print_octarb(struct vedse *vedse);
// :498
static void push_param(struct vedse *vedse, uint8_t *voice_data);
// :513
static void pop_param(struct vedse *vedse, uint8_t *voice_data);
// :526
static void exchange_param(struct vedse *vedse, uint8_t *voice_data);
// :549
static void pop_param_2(struct vedse *vedse, uint8_t *voice_data);
// :563
PMDC_NORETURN static void main_exit(struct vedse *vedse);
// :592
PMDC_NORETURN static void main_exit2(struct vedse *vedse);
// :602
static uint8_t *set_param(struct vedse *vedse, uint8_t *voice_data, struct vedse_param *param, uint8_t value);
// :667
static uint8_t *print_allparam(struct vedse *vedse);
// :678
static void print_allparam_3(struct vedse *vedse, uint8_t *voice_data);
// :699
static void vname_put(struct vedse *vedse, uint8_t *voice_data);
// :717
static void print_param(struct vedse *vedse, uint8_t *voice_data, struct vedse_param *param);
// :731
static void print_allparam_2(struct vedse *vedse, uint8_t *voice_data);
// :749
static void print_param_2(struct vedse *vedse, uint8_t *voice_data, struct vedse_param *param);
// :766
static uint8_t get_param(struct vedse *vedse, uint8_t *voice_data, struct vedse_param *param);
// :805
static void cursor_move(struct vedse *vedse, struct vedse_param *param);
// :815
static void print_num(struct vedse *vedse, uint8_t value);
// :824
static void oneset(struct vedse *vedse, uint8_t *value, uint8_t divisor);
// :840
static void opnset(struct vedse *vedse, uint8_t address, uint8_t value);
// :869
static void rdychk(struct vedse *vedse);
// :883
static void write_mml1(struct vedse *vedse);
// :887
static void write_mml2(struct vedse *vedse);
// :890
static void write_mml_all(struct vedse *vedse);
// :957
static void write_mml3(struct vedse *vedse, uint8_t *voice_data);
// :961
static void write_mml4(struct vedse *vedse, uint8_t *voice_data);
// :964
static void write_mml_one(struct vedse *vedse, uint8_t *voice_data);
// :1002
static void set_mml(struct vedse *vedse, uint8_t *voice_data, uint8_t **out_end);
// :1097
static void param_set(struct vedse *vedse, uint8_t *voice_data, uint8_t **out);
// :1114
static void mes_set(uint8_t **out, const char *mes);
// :1129
static void num_set(uint8_t **out, uint8_t value);
// :1137
static void n_oneset(uint8_t **out, uint8_t *value, uint8_t divisor);
// :1151
static void notice_put(struct vedse *vedse);
// :1166
static bool port_check(struct vedse *vedse);
// :1209
static bool check_86b(struct vedse *vedse);
// :1273
static bool check_spb(struct vedse *vedse);
// :1326
static bool set_port(struct vedse *vedse, uint16_t port);
// :1337
static bool pc_error(struct vedse *vedse);
// :1347
static char *space_cut(char *s);
// :1358
PMDC_NORETURN static void usage(struct vedse *vedse);
// :1372
PMDC_NORETURN static void diskerror2(struct vedse *vedse);

void vedse_init(struct vedse *vedse) {
#define lengthof(arr) (sizeof((arr)) / sizeof((arr)[0]))

    // :1396
    static_assert(lengthof(vedse->key_table) == lengthof(default_key_table), "key_table length does not match");
    memcpy(vedse->key_table, default_key_table, sizeof(default_key_table));

    // :1443
    static_assert(lengthof(vedse->sound_c_table) == lengthof(default_sound_c_table), "sound_c_table length does not match");
    memcpy(vedse->sound_c_table, default_sound_c_table, sizeof(default_sound_c_table));

    // :1447
    static_assert(lengthof(vedse->sound_buffer) == lengthof(default_sound_buffer), "sound_buffer length does not match");
    memcpy(vedse->sound_buffer, default_sound_buffer, sizeof(default_sound_buffer));

    // :1577
    static_assert(lengthof(vedse->keypush_dat) == lengthof(default_keypush_dat), "keypush_dat length does not match");
    memcpy(vedse->keypush_dat, default_keypush_dat, sizeof(default_keypush_dat));

    // :1582
    static_assert(lengthof(vedse->vname) == lengthof(default_vname), "vname length does not match");
    memcpy(vedse->vname, default_vname, sizeof(default_vname));

    // :1594
    static_assert(lengthof(vedse->table) == lengthof(default_table), "table length does not match");
    memcpy(vedse->table, default_table, sizeof(default_table));

    // :1657
    memset(vedse->push_buffer, 0, sizeof(vedse->push_buffer));

#undef lengthof
}

// DISKMC.INC:5
static int diskread(struct vedse *vedse, const char *filename, void *dest, uint16_t buffer_size, uint16_t *length) {
    // The original passes CX=-1, reading all remaining bytes. The buffer size is
    // passed instead so an oversized file cannot overrun the C struct; valid .FF
    // files are at most 32*256 bytes.
    void *file = opnhnd(vedse, filename);
    if (!file) return 1;
    uint16_t read;
    if (redhnd(vedse, file, dest, buffer_size, &read) != 0) return 1;
    if (clohnd(vedse, file) != 0) return 1;
    *length = read;
    return 0;
}

// DISKMC.INC:30
static int diskwrite(struct vedse *vedse, const char *filename, void *data, uint16_t n) {
    void *file = makhnd(vedse, filename);
    if (!file) return 1;
    // The original's WRIHND result is discarded by the following CLOHND.
    (void)wrihnd(vedse, file, data, n);
    if (clohnd(vedse, file) != 0) return 1;
    return 0;
}

// DISKMC.INC:51
static void *opnhnd(struct vedse *vedse, const char *filename) {
    return vedse->sys->open(filename, vedse->user_data);
}

// DISKMC.INC:60
static int redhnd(struct vedse *vedse, void *file, void *dest, uint16_t n, uint16_t *read) {
    return vedse->sys->read(file, dest, n, read, vedse->user_data);
}

// DISKMC.INC:70
static int clohnd(struct vedse *vedse, void *file) {
    return vedse->sys->close(file, vedse->user_data);
}

// DISKMC.INC:78
static void *makhnd(struct vedse *vedse, const char *filename) {
    return vedse->sys->create(filename, vedse->user_data);
}

// DISKMC.INC:89
static int wrihnd(struct vedse *vedse, void *file, void *data, uint16_t n) {
    return vedse->sys->write(file, data, n, vedse->user_data);
}

void vedse_main(struct vedse *vedse, char *cmdline) {
    // :20
    print_mes(vedse, title_mes);

    // :26
    char *arg = cmdline;
    if (*arg == 0) usage(vedse);
    arg = space_cut(arg);

    // :37
    bool has_ext = false;
    char *filename_out = vedse->ff_filename;
    for (;;) {
        char c = *arg++;
        if (c == ' ' || c == '\r' || c == 0) {
            arg--;
            break;
        }
        if (c == '.') has_ext = true;
        *filename_out++ = c;
    }
    if (!has_ext) {
        // The original stores the word 462Eh ('F' '.' as a MASM string) then
        // 'F', producing ".FF".
        *filename_out++ = '.';
        *filename_out++ = 'F';
        *filename_out++ = 'F';
    }
    *filename_out = 0;

    // :68
    memset(vedse->ff_buffer, 0, sizeof(vedse->ff_buffer));
    uint16_t file_length;
    if (diskread(vedse, vedse->ff_filename, vedse->ff_buffer, (uint16_t)sizeof(vedse->ff_buffer), &file_length) != 0) {
        // :81
        // The original's destination pointer is still at the end of ff_buffer
        // after its rep stosw, so this clears ff_buffer2.
        memset(vedse->ff_buffer2, 0, sizeof(vedse->ff_buffer2));
    }

    // :86
    memcpy(vedse->ff_buffer2, vedse->ff_buffer, sizeof(vedse->ff_buffer));

    // :92
    const char *ff_name = vedse->ff_filename;
    char *mml_name = vedse->mml_filename;
    for (;;) {
        char c = *ff_name++;
        *mml_name++ = c;
        if (c == '.') break;
    }
    *mml_name++ = 'M';
    *mml_name++ = 'M';
    *mml_name++ = 'L';
    *mml_name = 0;

    // :109
    port_check(vedse);

    // :119
    print_mes(vedse, cls);
    print_mes(vedse, screen);
    print_mes(vedse, base);
    print_mes(vedse, notice);
    print_mes(vedse, base);
    vedse->notice_flag = 0;
    vedse->voice_number = 0;
    vedse->octarb = 3;
    print_octarb(vedse);
    uint8_t *voice_data = print_allparam(vedse);

    // :131
    vedse->cursor = &vedse->table[0];

    struct vedse_key key;
    struct vedse_param *cursor;
    uint8_t scan;
    int key_index;

    // :133
    for (;;) {
        cursor = vedse->cursor;
        if (cursor->max == 0) {
            // :137
            cursor = &vedse->table[2]; // t_fbl
            vedse->cursor = cursor;
        }

        // :141
ml_00:
        print_mes(vedse, reverse);
        print_param(vedse, voice_data, cursor);
        print_mes(vedse, normal);

        // :145
        while (!vedse->hw->check_key(&key, vedse->user_data)) ;

        // :151
        if (key.chr >= '0' && key.chr <= '9') {
            voice_data = param_input(vedse, voice_data, cursor);
            continue;
        }

        // :157
        key = vedse->hw->get_key(vedse->user_data);
        scan = key.scan;

        key_index = -1;
        for (int i = key_length - 1; i >= 0; i--) {
            if (vedse->key_table[i] == scan) {
                key_index = i;
                break;
            }
        }
        if (key_index < 0) {
            if (!sound(vedse, scan)) goto ml_00;
            continue;
        }

        switch (key_index) {
        // :1421 key_jumptable
        case 0: main_exit(vedse); break;
        case 1: voice_data = param_oneup(vedse, voice_data, cursor); break;
        case 2: voice_data = param_onedown(vedse, voice_data, cursor); break;
        case 3: move_up(vedse, voice_data, cursor); break;
        case 4: move_down(vedse, voice_data, cursor); break;
        case 5: move_left(vedse, voice_data, cursor); break;
        case 6: move_right(vedse, voice_data, cursor); break;
        case 7: voice_data = param_input(vedse, voice_data, cursor); break;
        case 8: main_exit2(vedse); break;
        case 9: oct_up(vedse); break;
        case 10: oct_down(vedse); break;
        case 11: push_param(vedse, voice_data); break;
        case 12: exchange_param(vedse, voice_data); break;
        case 13: pop_param(vedse, voice_data); break;
        case 14: pop_param_2(vedse, voice_data); break;
        case 15: set_vname(vedse, voice_data, cursor); break;
        case 16: write_mml3(vedse, voice_data); break;
        case 17: write_mml4(vedse, voice_data); break;
        case 18: write_mml1(vedse); break;
        case 19: write_mml2(vedse); break;
        case 20: notice_put(vedse); break;
        }
    }
}

// :177
static bool sound(struct vedse *vedse, uint8_t scan) {
    int index = -1;
    for (int i = sound_length - 1; i >= 0; i--) {
        if (vedse->sound_c_table[i] == scan) {
            index = i;
            break;
        }
    }
    if (index < 0) return false;

    // :191
    memcpy(vedse->keypush_dat, &keydata[index * 2], 2);

    // :200
    struct vedse_sound *entry = &vedse->sound_buffer[index];
    uint16_t tone = entry->tone;

    // :207
    uint8_t value = (uint8_t)(((vedse->octarb & 7) << 3) | ((tone >> 8) & 7));
    opnset(vedse, 0xa4, value);

    // :217
    opnset(vedse, 0xa0, (uint8_t)tone);

    // :221
    opnset(vedse, 0x28, 0xf0);

    // :224
    print_mes(vedse, keypush_mes);
    print_mes(vedse, vedse->keypush_dat);

    // :226
    uint8_t group = entry->key;
    uint8_t bit = entry->bit;

    int remaining;
    // :229
hold_loop0:
    remaining = 3;
hold_loop1:
    key_buffer_clear(vedse);
    uint8_t state = vedse->hw->key_bitmap(group, vedse->user_data);
    if ((state & bit) != 0) goto hold_loop0;

    // :239
    for (uint16_t n = 0; n < 0x400; n++) {
        outb(vedse, 0x5f, group);
    }
    remaining--;
    if (remaining != 0) goto hold_loop1;

    // :248
    opnset(vedse, 0x28, 0x00);

    // :251
    key_buffer_clear(vedse);

    // :253
    vedse->keypush_dat[0] = ' ';
    vedse->keypush_dat[1] = ' ';
    print_mes(vedse, keypush_mes);
    print_mes(vedse, vedse->keypush_dat);
    return true;
}

// :260
static void key_buffer_clear(struct vedse *vedse) {
    struct vedse_key key;
    while (vedse->hw->get_key_check(&key, vedse->user_data)) ;
}

// :270
static uint8_t *param_oneup(struct vedse *vedse, uint8_t *voice_data, struct vedse_param *param) {
    uint8_t value = get_param(vedse, voice_data, param);
    if (value != param->max) value++;
    return set_param(vedse, voice_data, param, value);
}

// :282
static uint8_t *param_onedown(struct vedse *vedse, uint8_t *voice_data, struct vedse_param *param) {
    uint8_t value = get_param(vedse, voice_data, param);
    if (value != 0) value--;
    return set_param(vedse, voice_data, param, value);
}

// :294
static void move_up(struct vedse *vedse, uint8_t *voice_data, struct vedse_param *param) {
    print_mes(vedse, normal);
    print_param(vedse, voice_data, param);
    if (param < &vedse->table[11]) return; // able_up
    param -= 11;
    vedse->cursor = param;
}

// :306
static void move_down(struct vedse *vedse, uint8_t *voice_data, struct vedse_param *param) {
    print_mes(vedse, normal);
    print_param(vedse, voice_data, param);
    if (param >= &vedse->table[44]) return; // able_dw
    param += 11;
    vedse->cursor = param;
}

// :318
static void move_left(struct vedse *vedse, uint8_t *voice_data, struct vedse_param *param) {
    print_mes(vedse, normal);
    print_param(vedse, voice_data, param);
    if (param < &vedse->table[1]) return; // able_lf
    param -= 1;
    vedse->cursor = param;
}

// :330
static void move_right(struct vedse *vedse, uint8_t *voice_data, struct vedse_param *param) {
    print_mes(vedse, normal);
    print_param(vedse, voice_data, param);
    if (param >= &vedse->table[54]) return; // able_rg
    param += 1;
    vedse->cursor = param;
    if (param->max == 0) {
        // :339
        param = &vedse->table[11]; // able_up
        vedse->cursor = param;
    }
}

// :346
static uint8_t *param_input(struct vedse *vedse, uint8_t *voice_data, struct vedse_param *param) {
    cursor_move(vedse, param);
    print_mes(vedse, reverse);
    print_mes(vedse, space);
    cursor_move(vedse, param);
    print_mes(vedse, cursor_on);
    vedse->buffer[0] = 4;
    vedse->sys->line_input(vedse->buffer, vedse->user_data);
    print_mes(vedse, cursor_off);
    print_mes(vedse, normal);

    uint8_t value;
    if (!get_number(vedse->buffer, &value)) return voice_data;
    if (value >= param->max) value = param->max;
    return set_param(vedse, voice_data, param, value);
}

// :374
static bool get_number(const char *input, uint8_t *result) {
    const uint8_t *p = (const uint8_t *)input;
    uint8_t number = 0;
    bool seen_digit = false;

    // :378
    if (p[1] == 0) return false;
    p += 2;

    for (;;) {
        // :384
        uint8_t c = *p++;
        if (c == 13) break;
        if (c >= '9' + 1) continue;
        if (c < '0') continue;
        c -= '0';
        number = (uint8_t)(number * 10);
        number = (uint8_t)(number + c);
        seen_digit = true;
    }

    // :402
    if (!seen_digit) return false;
    *result = number;
    return true;
}

// :415
static void set_vname(struct vedse *vedse, uint8_t *voice_data, struct vedse_param *param) {
    print_mes(vedse, normal);
    print_param(vedse, voice_data, param);

    // :419
    memset(vedse->vname, ' ', 7);

    print_mes(vedse, reverse);
    print_mes(vedse, vname_cursor);
    print_mes(vedse, vedse->vname);
    print_mes(vedse, vname_cursor);

    print_mes(vedse, cursor_on);
    vedse->buffer[0] = 8;
    vedse->sys->line_input(vedse->buffer, vedse->user_data);
    print_mes(vedse, cursor_off);
    print_mes(vedse, normal);

    // :437
    if (vedse->buffer[1] != 0) {
        const uint8_t *src = (const uint8_t *)vedse->buffer + 2;
        uint8_t *dst = voice_data + 25;
        for (int i = 0; i < 7; i++) {
            uint8_t c = 0;
            if (*src != 13) c = *src++;
            *dst++ = c;
        }
    }

    vname_put(vedse, voice_data);
}

// :463
static void oct_up(struct vedse *vedse) {
    uint8_t octave = vedse->octarb;
    if (octave == 7) return;
    octave++;
    vedse->octarb = octave;
    print_octarb(vedse);
}

// :475
static void oct_down(struct vedse *vedse) {
    uint8_t octave = vedse->octarb;
    if (octave == 0) return;
    octave--;
    vedse->octarb = octave;
    print_octarb(vedse);
}

// :487
static void print_octarb(struct vedse *vedse) {
    print_mes(vedse, normal);
    print_mes(vedse, octarb_mes);
    uint8_t octave = (uint8_t)(vedse->octarb + 1);
    print_num(vedse, octave);
}

// :498
static void push_param(struct vedse *vedse, uint8_t *voice_data) {
    memcpy(vedse->push_buffer, voice_data, 25);
    print_allparam_2(vedse, vedse->push_buffer);
}

// :513
static void pop_param(struct vedse *vedse, uint8_t *voice_data) {
    memcpy(voice_data, vedse->push_buffer, 25);
    print_allparam_3(vedse, voice_data);
}

// :526
static void exchange_param(struct vedse *vedse, uint8_t *voice_data) {
    for (int i = 0; i < 25; i++) {
        uint8_t tmp = voice_data[i];
        voice_data[i] = vedse->push_buffer[i];
        vedse->push_buffer[i] = tmp;
    }
    print_allparam_2(vedse, vedse->push_buffer);
    print_allparam_3(vedse, voice_data);
}

// :549
static void pop_param_2(struct vedse *vedse, uint8_t *voice_data) {
    size_t offset = (size_t)(voice_data - vedse->ff_buffer);
    memcpy(voice_data, vedse->ff_buffer2 + offset, 32);
    print_allparam_3(vedse, voice_data);
}

// :563
PMDC_NORETURN static void main_exit(struct vedse *vedse) {
    // :564
    uint16_t remaining = 32 * 256;
    int index = 32 * 256 - 1;
    while (remaining != 0) {
        uint8_t value = vedse->ff_buffer[index];
        remaining--;
        if (value != 0) break;
        index--;
    }
    // :571
    remaining--;
    remaining &= 0xffe0;
    remaining = (uint16_t)(remaining + 0x20);

    // :575
    if (diskwrite(vedse, vedse->ff_filename, vedse->ff_buffer, remaining) != 0) diskerror2(vedse);

    // :585
    print_mes(vedse, crt_return);
    print_mes(vedse, complete_mes);
    msdos_exit(vedse);
}

// :592
PMDC_NORETURN static void main_exit2(struct vedse *vedse) {
    print_mes(vedse, crt_return);
    print_mes(vedse, exit_mes);
    msdos_exit(vedse);
}

// :602
static uint8_t *set_param(struct vedse *vedse, uint8_t *voice_data, struct vedse_param *param, uint8_t value) {
    if (param->offset == -1) {
        // :605
        vedse->voice_number = value;
        return print_allparam(vedse);
    }

    // :609 sp_00
    size_t offset = (size_t)(uint8_t)param->offset;
    uint8_t mask = param->max;
    value &= mask;
    int8_t rot = param->rot;
    if (rot != 0) {
        if (rot < 0) {
            // :633 sp_03: special SSG-EG handling
            uint8_t rotated = rol8(value, 4);
            voice_data[offset] = (uint8_t)((rotated & 0x80) | (voice_data[offset] & 0x7f));
            rotated = rol8(rotated, 1);
            voice_data[offset + 4] = (uint8_t)((rotated & 0x80) | (voice_data[offset + 4] & 0x7f));
            voice_data[offset + 12] = (uint8_t)((rotated & 0x60) | (voice_data[offset + 12] & 0x9f));
            // :661 -> :626
            opnset(vedse, param->opnadr, value);
            return voice_data;
        }
        // :618
        value = rol8(value, (unsigned)rot);
        mask = rol8(mask, (unsigned)rot);
    }

    // :620 sp_01
    uint8_t current = voice_data[offset];
    current &= (uint8_t)~mask;
    value |= current;
    voice_data[offset] = value;

    // :626 sp_02
    opnset(vedse, param->opnadr, value);
    return voice_data;
}

// :667
static uint8_t *print_allparam(struct vedse *vedse) {
    uint8_t *voice_data = vedse->ff_buffer + (size_t)vedse->voice_number * 32;
    print_allparam_3(vedse, voice_data);
    return voice_data;
}

// :678
static void print_allparam_3(struct vedse *vedse, uint8_t *voice_data) {
    struct vedse_param *param = &vedse->table[0];

    int remaining = 11 * 5;
    do {
        print_param(vedse, voice_data, param);

        // :687
        uint8_t max = param->max;
        if (max != 0 && (int8_t)max >= 0) {
            // The original calls get_param/set_param past their voice-number
            // checks; the entries processed here never have offset -1 anyway.
            uint8_t value = get_param(vedse, voice_data, param);
            voice_data = set_param(vedse, voice_data, param, value);
        }

        // :694
        param++;
        remaining--;
    } while (remaining != 0);

    // :699
    vname_put(vedse, voice_data);
}

// :699
static void vname_put(struct vedse *vedse, uint8_t *voice_data) {
    const uint8_t *src = voice_data + 25;
    if (*src == 0) src = (const uint8_t *)nothing;
    memcpy(vedse->vname, src, 7);
    print_mes(vedse, vname_mes);
    print_mes(vedse, vedse->vname);
}

// :717
static void print_param(struct vedse *vedse, uint8_t *voice_data, struct vedse_param *param) {
    if (param->max == 0) return;
    cursor_move(vedse, param);
    uint8_t value = get_param(vedse, voice_data, param);
    print_num(vedse, value);
}

// :731
static void print_allparam_2(struct vedse *vedse, uint8_t *voice_data) {
    struct vedse_param *param = &vedse->table[0];

    int remaining = 11 * 5;
    do {
        print_param_2(vedse, voice_data, param);
        param++;
        remaining--;
    } while (remaining != 0);
}

// :749
static void print_param_2(struct vedse *vedse, uint8_t *voice_data, struct vedse_param *param) {
    if (param->max == 0) return;
    cursor_move(vedse, param);
    print_mes(vedse, cursor_down);
    uint8_t value = get_param(vedse, voice_data, param);
    print_num(vedse, value);
}

// :766
static uint8_t get_param(struct vedse *vedse, uint8_t *voice_data, struct vedse_param *param) {
    uint8_t value;
    size_t offset = 0;
    if (param->offset == -1) {
        // :769
        value = vedse->voice_number;
    } else {
        // :771 pp_00
        offset = (size_t)(uint8_t)param->offset;
        value = voice_data[offset];
    }

    // :776
    int8_t rot = param->rot;
    if (rot != 0) {
        if (rot < 0) {
            // :786 pp_03: special SSG-EG handling
            uint8_t byte0 = voice_data[offset];
            uint8_t byte4 = voice_data[offset + 4];
            uint8_t byte12 = voice_data[offset + 12];
            value = (uint8_t)((((byte0 >> 7) & 1) << 3) |
                           (((byte4 >> 7) & 1) << 2) |
                           (((byte12 >> 6) & 1) << 1) |
                           ((byte12 >> 5) & 1));
        } else {
            // :780
            value = ror8(value, (unsigned)rot);
        }
    }

    // :782 pp_02
    return (uint8_t)(value & param->max);
}

// :805
static void cursor_move(struct vedse *vedse, struct vedse_param *param) {
    print_mes(vedse, param->locate);
}

// :815
static void print_num(struct vedse *vedse, uint8_t value) {
    oneset(vedse, &value, 100);
    oneset(vedse, &value, 10);
    print_chr(vedse, (char)(value + '0'));
}

// :824
static void oneset(struct vedse *vedse, uint8_t *value, uint8_t divisor) {
    uint8_t digit = '0';
    while (*value >= divisor) {
        *value = (uint8_t)(*value - divisor);
        digit++;
    }
    print_chr(vedse, (char)digit);
}

// :840
static void opnset(struct vedse *vedse, uint8_t address, uint8_t value) {
    if (vedse->board == 0) return;
    rdychk(vedse);
    outb(vedse, vedse->fm_port1, address);
    // The original's 100-iteration settle loop and cli/sti are omitted; the
    // host owns chip timing and exclusion.
    outb(vedse, vedse->fm_port2, value);
}

// :869
static void rdychk(struct vedse *vedse) {
    (void)inb(vedse, vedse->fm_port1);
    while ((inb(vedse, vedse->fm_port1) & 0x80) != 0) ;
}

// :883
static void write_mml1(struct vedse *vedse) {
    vedse->mml_mes = 0;
    write_mml_all(vedse);
}

// :887
static void write_mml2(struct vedse *vedse) {
    vedse->mml_mes = 1;
    write_mml_all(vedse);
}

// :890 wm_00
static void write_mml_all(struct vedse *vedse) {
    print_mes(vedse, reverse);
    print_mes(vedse, mes_start);
    print_mes(vedse, normal);

    // :895
    void *file = makhnd(vedse, vedse->mml_filename);
    if (!file) diskerror2(vedse);

    // :901
    uint16_t remaining = 32 * 256;
    int index = 32 * 256 - 1;
    bool all_zero = true;
    while (remaining != 0) {
        uint8_t value = vedse->ff_buffer[index];
        remaining--;
        if (value != 0) {
            all_zero = false;
            break;
        }
        index--;
    }
    if (all_zero) {
        // :907 -> :948
        // The original leaves the newly created file open on this path.
        print_mes(vedse, mes_fin);
        return;
    }

    // :909
    remaining--;
    remaining &= 0xffe0;
    remaining >>= 5;
    remaining++;
    uint16_t count = remaining;

    // :919
    vedse->mml_vnum = 0;
    uint8_t *voice_data = vedse->ff_buffer;

    for (uint16_t n = count; n != 0; n--) {
        uint8_t *out;
        set_mml(vedse, voice_data, &out);

        // :929
        uint16_t len = (uint16_t)(out - (uint8_t *)vedse->mml_buffer);
        if (wrihnd(vedse, file, vedse->mml_buffer, len) != 0) diskerror2(vedse);

        // :937
        vedse->mml_vnum++;
        voice_data += 0x20;
    }

    // :943
    if (clohnd(vedse, file) != 0) diskerror2(vedse);

    // :948
    print_mes(vedse, mes_fin);
}

// :957
static void write_mml3(struct vedse *vedse, uint8_t *voice_data) {
    vedse->mml_mes = 0;
    write_mml_one(vedse, voice_data);
}

// :961
static void write_mml4(struct vedse *vedse, uint8_t *voice_data) {
    vedse->mml_mes = 1;
    write_mml_one(vedse, voice_data);
}

// :964 wm3_00
static void write_mml_one(struct vedse *vedse, uint8_t *voice_data) {
    print_mes(vedse, reverse);
    print_mes(vedse, mes_start);
    print_mes(vedse, normal);

    // :969
    void *file = makhnd(vedse, vedse->mml_filename);
    if (!file) diskerror2(vedse);

    // :975
    vedse->mml_vnum = vedse->voice_number;

    // :978
    uint8_t *out;
    set_mml(vedse, voice_data, &out);

    // :980
    uint16_t len = (uint16_t)(out - (uint8_t *)vedse->mml_buffer);
    if (wrihnd(vedse, file, vedse->mml_buffer, len) != 0) diskerror2(vedse);

    // :988
    if (clohnd(vedse, file) != 0) diskerror2(vedse);

    // :992
    print_mes(vedse, mes_fin);
}

// :1002
static void set_mml(struct vedse *vedse, uint8_t *voice_data, uint8_t **out_end) {
    uint8_t *out = (uint8_t *)vedse->mml_buffer;

    // :1005
    mes_set(&out, mes_1);

    // :1008
    *out++ = '@';

    // :1011
    num_set(&out, vedse->mml_vnum);

    // :1014
    vedse->mml_param = &vedse->table[1]; // able_lf

    // :1017
    for (int i = 0; i < 2; i++) {
        param_set(vedse, voice_data, &out);
    }

    // :1024
    if (voice_data[25] != 0) {
        // :1027
        *out++ = 0x09;
        *out++ = 0x09;
        *out++ = 0x09;
        *out++ = 0x09;
        *out++ = '=';
        *out++ = 0x09;

        // :1034
        uint8_t *name_end = next_record_byte(vedse, voice_data);
        uint8_t saved = *name_end;
        *name_end = 0;
        mes_set(&out, (const char *)(voice_data + 25));
        *name_end = saved;
    }

    // :1043
    *out++ = 0x0d;
    *out++ = 0x0a;

    // :1046
    vedse->mml_param = &vedse->table[11]; // able_up

    // :1049
    mes_set(&out, vedse->mml_mes == 1 ? mes_2b : mes_2a);

    // :1056
    *out++ = 0x0d;
    *out++ = 0x0a;

    // :1059
    for (int slot = 0; slot < 4; slot++) {
        // :1063
        for (int n = 11; n != 0; n--) {
            if (n == 1) {
                // :1066
                if (vedse->mml_mes == 1) {
                    vedse->mml_param++;
                    continue;
                }
                // :1075 wm_02a: ";" and " " assemble to the bytes ' ', ';'
                *out++ = ' ';
                *out++ = ';';
            }
            // :1078
            param_set(vedse, voice_data, &out);
        }

        // :1083
        *out++ = 0x0d;
        *out++ = 0x0a;
    }

    // :1089
    *out++ = 0x0d;
    *out++ = 0x0a;

    *out_end = out;
}

// :1097
static void param_set(struct vedse *vedse, uint8_t *voice_data, uint8_t **out) {
    *(*out)++ = ' ';
    uint8_t value = get_param(vedse, voice_data, vedse->mml_param);
    vedse->mml_param++;
    num_set(out, value);
}

// :1114
static void mes_set(uint8_t **out, const char *mes) {
    while (*mes != 0) {
        *(*out)++ = (uint8_t)*mes++;
    }
}

// :1129
static void num_set(uint8_t **out, uint8_t value) {
    n_oneset(out, &value, 100);
    n_oneset(out, &value, 10);
    *(*out)++ = (uint8_t)(value + '0');
}

// :1137
static void n_oneset(uint8_t **out, uint8_t *value, uint8_t divisor) {
    uint8_t digit = '0';
    while (*value >= divisor) {
        *value = (uint8_t)(*value - divisor);
        digit++;
    }
    *(*out)++ = digit;
}

// :1151
static void notice_put(struct vedse *vedse) {
    vedse->notice_flag ^= 1;
    if (vedse->notice_flag == 1) {
        print_mes(vedse, notice2);
    } else {
        print_mes(vedse, notice);
    }
}

// :1166
static bool port_check(struct vedse *vedse) {
    // :1170
    if (check_spb(vedse)) return true;
    if (check_86b(vedse)) return true;

    // :1175
    uint8_t remaining = 4;
    uint16_t port = 0x088;

    // :1178
    for (;;) {
        // The original's cli/sti and 100-iteration settle loops are omitted; the
        // host owns exclusion and chip timing.
        outb(vedse, port, 0x0b);
        port = (uint16_t)(port + 2);
        outb(vedse, port, 0xaa);
        uint8_t value = inb(vedse, port);
        port = (uint16_t)(port - 2);
        if (value == 0xaa) return set_port(vedse, port);

        // :1197
        remaining--;
        if (remaining == 0) return pc_error(vedse);
        port = (uint16_t)(port + 0x100);
    }
}

// :1209
static bool check_86b(struct vedse *vedse) {
    // :1211 EPSON machine ID check omitted (see vedse.h)
    uint16_t port = 0xa460;
    uint8_t value = inb(vedse, port);
    if (value == 0xff) return pc_error(vedse);
    outb(vedse, 0x5f, value);
    value &= 0xfc;
    outb(vedse, port, value);

    // :1226
    uint8_t remaining = 2;
    port = 0x188;

    // :1229
    for (;;) {
        outb(vedse, port, 0xff);
        port = (uint16_t)(port + 2);
        value = inb(vedse, port);
        port = (uint16_t)(port - 2);
        value--;
        if (value != 0) goto checkexit_86b;

        // :1243
        port = (uint16_t)(port + 4);
        value = inb(vedse, port);
        uint8_t first = value;
        port = (uint16_t)(port + 2);
        value = inb(vedse, port);
        port = (uint16_t)(port - 6);
        value &= first;
        value++;
        if (value != 0) goto checkexit_86b;

        // :1253
        uint16_t saved_port = port;
        port = 0xa460;
        value = inb(vedse, port);
        outb(vedse, 0x5f, value);
        value &= 0xfc;
        value |= 1;
        outb(vedse, port, value);
        port = saved_port;

        return set_port(vedse, port);

checkexit_86b:
        // :1264
        remaining--;
        if (remaining == 0) return pc_error(vedse);
        port = (uint16_t)(port + 0x100);
    }
}

// :1273
static bool check_spb(struct vedse *vedse) {
    // :1274 EPSON machine ID check omitted (see vedse.h)
    uint16_t port = 0xa460;
    uint8_t value = inb(vedse, port);
    if (value != 0xff) {
        outb(vedse, 0x5f, value);
        value &= 0xfc;
        outb(vedse, port, value);
    }

    // :1290
    uint8_t remaining = 4;
    port = 0x088;

    // :1293
    for (;;) {
        outb(vedse, port, 0xff);
        port = (uint16_t)(port + 2);
        value = inb(vedse, port);
        port = (uint16_t)(port - 2);
        value--;
        if (value == 0) {
            // :1307
            port = (uint16_t)(port + 4);
            value = inb(vedse, port);
            uint8_t first = value;
            port = (uint16_t)(port + 2);
            value = inb(vedse, port);
            port = (uint16_t)(port - 6);
            value &= first;
            value++;
            if (value != 0) return set_port(vedse, port);
        }
        // :1317
        remaining--;
        if (remaining == 0) return pc_error(vedse);
        port = (uint16_t)(port + 0x100);
    }
}

// :1326
static bool set_port(struct vedse *vedse, uint16_t port) {
    vedse->fm_port1 = port;
    port = (uint16_t)(port + 2);
    vedse->fm_port2 = port;
    vedse->board = 1;
    return true;
}

// :1337
static bool pc_error(struct vedse *vedse) {
    vedse->board = 0;
    return false;
}

// :1347
static char *space_cut(char *s) {
    while (*s == ' ') s++;
    return s;
}

// :1358
PMDC_NORETURN static void usage(struct vedse *vedse) {
    print_mes(vedse, usage_mes);
    error_exit(vedse, 1);
}

// :1368 diskerror is defined but never called in the original, so it is omitted.

// :1372
PMDC_NORETURN static void diskerror2(struct vedse *vedse) {
    print_mes(vedse, cls);
    print_mes(vedse, crt_return);
    print_mes(vedse, disk_errmes);
    error_exit(vedse, 1);
}
