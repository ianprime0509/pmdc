#include "vedse.h"

#include <assert.h>
#include <string.h>

#if lang == 256 * 'e' + 'n'
#include "strings_en.h"
#else
#include "strings_jp.h"
#endif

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
    {-1, 0xff, 0, 0x00, escp "[06;07H"},  // num
    {24, 0x07, 0, 0xb0, escp "[06;11H"},  // alg (able_lf)
    {24, 0x07, 3, 0xb0, escp "[06;15H"},  // fbl (t_fbl)
    {0, 0x00, 0, 0x00, escp "[00;00H"},   // dummy
    {0, 0x00, 0, 0x00, escp "[00;00H"},   // dummy
    {0, 0x00, 0, 0x00, escp "[00;00H"},   // dummy
    {0, 0x00, 0, 0x00, escp "[00;00H"},   // dummy
    {0, 0x00, 0, 0x00, escp "[00;00H"},   // dummy
    {0, 0x00, 0, 0x00, escp "[00;00H"},   // dummy
    {0, 0x00, 0, 0x00, escp "[00;00H"},   // dummy
    {0, 0x00, 0, 0x00, escp "[00;00H"},   // dummy

    // able_up
    {8, 0x1f, 0, 0x50, escp "[08;07H"},   // ar
    {12, 0x1f, 0, 0x60, escp "[08;11H"},  // dr
    {16, 0x1f, 0, 0x70, escp "[08;15H"},  // sr
    {20, 0x0f, 0, 0x80, escp "[08;19H"},  // rr
    {20, 0x0f, 4, 0x80, escp "[08;23H"},  // sl
    {4, 0x7f, 0, 0x40, escp "[08;27H"},   // tl
    {8, 0x03, 6, 0x50, escp "[08;31H"},   // ks
    {0, 0x0f, 0, 0x30, escp "[08;35H"},   // ml
    {0, 0x07, 4, 0x30, escp "[08;39H"},   // dt
    {12, 0x01, 7, 0x60, escp "[08;43H"},  // ams
    {0, 0x0f, -1, 0x90, escp "[08;47H"},  // seg

    {10, 0x1f, 0, 0x58, escp "[09;07H"},  // ar
    {14, 0x1f, 0, 0x68, escp "[09;11H"},  // dr
    {18, 0x1f, 0, 0x78, escp "[09;15H"},  // sr
    {22, 0x0f, 0, 0x88, escp "[09;19H"},  // rr
    {22, 0x0f, 4, 0x88, escp "[09;23H"},  // sl
    {6, 0x7f, 0, 0x48, escp "[09;27H"},   // tl
    {10, 0x03, 6, 0x58, escp "[09;31H"},  // ks
    {2, 0x0f, 0, 0x38, escp "[09;35H"},   // ml
    {2, 0x07, 4, 0x38, escp "[09;39H"},   // dt
    {14, 0x01, 7, 0x68, escp "[09;43H"},  // ams
    {2, 0x0f, -1, 0x98, escp "[09;47H"},  // seg

    {9, 0x1f, 0, 0x54, escp "[10;07H"},   // ar
    {13, 0x1f, 0, 0x64, escp "[10;11H"},  // dr
    {17, 0x1f, 0, 0x74, escp "[10;15H"},  // sr
    {21, 0x0f, 0, 0x84, escp "[10;19H"},  // rr
    {21, 0x0f, 4, 0x84, escp "[10;23H"},  // sl
    {5, 0x7f, 0, 0x44, escp "[10;27H"},   // tl
    {9, 0x03, 6, 0x54, escp "[10;31H"},   // ks
    {1, 0x0f, 0, 0x34, escp "[10;35H"},   // ml
    {1, 0x07, 4, 0x34, escp "[10;39H"},   // dt
    {13, 0x01, 7, 0x64, escp "[10;43H"},  // ams
    {1, 0x0f, -1, 0x94, escp "[10;47H"},  // seg

    // able_dw
    {11, 0x1f, 0, 0x5c, escp "[11;07H"},  // ar
    {15, 0x1f, 0, 0x6c, escp "[11;11H"},  // dr
    {19, 0x1f, 0, 0x7c, escp "[11;15H"},  // sr
    {23, 0x0f, 0, 0x8c, escp "[11;19H"},  // rr
    {23, 0x0f, 4, 0x8c, escp "[11;23H"},  // sl
    {7, 0x7f, 0, 0x4c, escp "[11;27H"},   // tl
    {11, 0x03, 6, 0x5c, escp "[11;31H"},  // ks
    {3, 0x0f, 0, 0x3c, escp "[11;35H"},   // ml
    {3, 0x07, 4, 0x3c, escp "[11;39H"},   // dt
    {15, 0x01, 7, 0x6c, escp "[11;43H"},  // ams
    {3, 0x0f, -1, 0x9c, escp "[11;47H"},  // seg (able_rg)
};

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

void vedse_main(struct vedse *vedse, char *cmdline) {
    (void)vedse;
    (void)cmdline;
}
