#ifndef PMDC_MC_H
#define PMDC_MC_H

#include <stdbool.h>
#include <stdint.h>

// The standard C noreturn attribute is not a property of function types and
// can't be used on function pointers, so we can't use it here.
#ifdef __GNUC__
#define PMDC_NORETURN __attribute__((noreturn))
#else
#define PMDC_NORETURN
#endif

struct mc;

// The vtable for system functions.
// Reference for DOS INT 21 functions: https://www.stanislavs.org/helppc/int_21.html
//
// All system interactions are done via these functions, which mostly correspond
// to DOS system functions. An implementation of this vtable using the C
// standard library I/O functionality is available in mc_stdio.c, but other
// implementations are possible if desired.
//
// To increase the flexibility of possible system function implementations, all
// vtable functions accept a user_data parameter, which is passed as the
// user_data set in the mc "global" structure.
struct mc_sys {
    // DOS INT 21,2
    void (*putc)(char c, void *user_data);
    // DOS INT 21,9
    // But mes is expected to be null-terminated, not $-terminated.
    void (*print)(const char *mes, void *user_data);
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
    // Takes a null-terminated environment variable name and returns its
    // null-terminated value, or NULL. The returned pointer must be stable
    // across multiple calls to this function.
    // Replaces kankyo_seg (:8000).
    char *(*getenv)(const char *name, void *user_data);
};

// The vtable for hardware interaction functions.
struct mc_hw {
    // Raw port I/O. PCMLOAD.INC uses the second FM chip's address and data
    // ports (taken from PMD's open_work fm2_port1/2), plus the master mask
    // port to temporarily block FM interrupts during ADPCM transfers.
    uint8_t (*inb)(uint16_t port, void *user_data);
    void (*outb)(uint16_t port, uint8_t v, void *user_data);
};

// A command definition within comtbl (:3493).
struct mc_com {
    // The command letter.
    char cmd;
    // The implementation of the command. The second argument (command letter)
    // is used by some command implementations, notably the length setting
    // commands, where the same command implementation function is used across
    // multiple commands, and the letter is used for correct error reporting.
    void (*impl)(struct mc *mc, char cmd);
};

// Indicates the location the RSS command should jump back to.
// This is not actually handled as a jump in this implementation, but determines
// the processing done after the command.
enum mc_rcom_ret {
    // Original jump: ret. Corresponds to olc0 processing (:3331).
    MC_RCOM_NORMAL,
    // Original jump: jmp olc02. Corresponds to olc02 processing (:3333).
    MC_RCOM_OLC02,
    // Original jump: jmp olc03. Corresponds to no additional processing before
    // starting the next command (:3336).
    MC_RCOM_OLC03,
};

// A command definition within rcomtbl (:7261).
struct mc_rcom {
    // The command letter.
    char cmd;
    // The implementation of the command.
    enum mc_rcom_ret (*impl)(struct mc *mc);
};

// A named macro definition.
struct mc_hs3 {
    // Pointer within mml_buf to the start of the macro implementation.
    char *ptr;
    // The name of the macro. If the name is fewer than 30 characters, there
    // will be a NUL indicating the end of the name.
    char name[30];
};

// A PPSDRV (INT 64h) PCM data area.
struct mc_pps_buffer {
    // The data area base.
    uint8_t *data;
    // The capacity of the area in bytes.
    uint16_t size;
};

// The vtable for PPSDRV resident functionality (INT 64h).
//
// PPSDRV is an external resident program; this project does not implement it.
// A NULL mc->pps means PPSDRV is unavailable.
struct mc_drv_pps {
    // INT 64h, AH=04h: returns the PPS data area and its capacity.
    struct mc_pps_buffer (*get_buffer)(void *user_data);
};

// PPZ8 file load result codes (PCMLOAD.INC:26-31).
enum mc_ppz8_load_result {
    MC_PPZ8_LOAD_OK = 0,
    // File could not be read.
    MC_PPZ8_LOAD_READ_ERROR = 1,
    // Data format is wrong.
    MC_PPZ8_LOAD_BAD_FORMAT = 2,
    // Memory could not be allocated.
    MC_PPZ8_LOAD_NO_MEMORY = 3,
    // EMS handle could not be mapped.
    MC_PPZ8_LOAD_EMS_ERROR = 4,
    // PPZ8 is not resident.
    MC_PPZ8_LOAD_NOT_RESIDENT = 5,
};

// The vtable for PPZ8 resident functionality (INT 7Fh).
//
// PPZ8 is an external resident program; this project does not implement it.
// A NULL mc->ppz8 means PPZ8 is unavailable.
struct mc_drv_ppz8 {
    // INT 7Fh, AH=03h, CH=format (0=PVI, 1=PZI), CL=bank, DX=filename.
    // Returns 0 on success or an error code in AL.
    uint8_t (*load)(uint8_t format, uint8_t bank, const char *filename, void *user_data);
};

// The vtable for P86DRV resident functionality (INT 65h).
//
// P86DRV is an external resident program; this project does not implement it.
// A NULL mc->p86 means P86DRV is unavailable.
struct mc_drv_p86 {
    // INT 65h, AH=FEh: returns nonzero when the driver is in use.
    uint8_t (*is_busy)(void *user_data);
    // INT 65h, AH=FFh: returns the driver version.
    uint8_t (*get_version)(void *user_data);
    // INT 65h, AH=06h, DX=filename: reads a PCM file. Returns 0 on success or
    // the driver's error code (PCMLOAD.INC:724-735).
    uint8_t (*read_file)(const char *filename, void *user_data);
};

// A YM2608 ADPCM voice table entry (PCMLOAD.INC:233-235): start and stop
// offsets relative to the start of the PCM data area.
struct mc_pmd_pcm_voice {
    uint16_t start;
    uint16_t stop;
};

// The PMD resident PCM ADPCM work area (PCMLOAD.INC:230-236, PMD.ASM:8353).
struct mc_pmd_pcm {
    // The next free start address.
    uint16_t pcmends;
    struct mc_pmd_pcm_voice pcmadrs[256];
    // The loaded PCM file name.
    char pcmfilename[128];
};

// The PMD resident open_work fields and part data needed by PCMLOAD.INC.
struct mc_pmd_work {
    // open_work: FM2 port 1.
    uint16_t fm2_port1;
    // open_work: FM2 port 2.
    uint16_t fm2_port2;
    // open_work:ESC/GRPH key check flag.
    uint8_t key_check;
    // open_work:PCM effect playing flag.
    uint8_t pcmflag;
    // open_work:Playing PCM effect number.
    uint8_t pcm_effec_num;
    // open_work:ADPCM use permission flag (0 permits use).
    uint8_t pcm_gs_flag;
    // open_work:FM address/data wait loop count.
    uint16_t wait_clock;
    // open_work:PCM setting in progress flag.
    uint8_t pcm_access;
    // open_work:ADPCM definition speed.
    uint8_t adpcm_wait;
    // Whether PMD was built for the 88VA (the original checks "VA" at DS:84h).
    bool va;
    // The partmask field of the part at part_data_table[12] (offset 18h).
    uint8_t *partmask;
};

// The vtable for PMD resident functionality (INT 60h).
struct mc_pmd {
    // INT 60h, AH=00h: starts playback.
    bool (*mstart_f)(void *user_data);
    // INT 60h, AH=01h: stops playback.
    bool (*mstop_f)(void *user_data);
    // INT 60h, AH=06h: returns the module data area.
    uint8_t *(*get_musdat_adr)(void *user_data);
    // INT 60h, AH=07h: returns the voice data area.
    uint8_t *(*get_tondat_adr)(void *user_data);
    // INT 60h, AH=09h: returns the board type.
    uint8_t (*get_board)(void *user_data);
    // INT 60h, AH=0Eh: returns the PCM work area.
    struct mc_pmd_pcm *(*get_pcm_adr)(void *user_data);
    // INT 60h, AH=10h: returns the work area.
    struct mc_pmd_work *(*get_workadr)(void *user_data);
    // INT 60h, AH=1Ch: fast-forwards to the given bar.
    uint8_t (*ff_music)(uint16_t bar, void *user_data);
    // INT 60h, AH=21h: returns the module file name buffer.
    char *(*get_mus_name)(void *user_data);
};

// struct mc contains the global state of the MC process. The original
// assembly implementation simply used global variables, but this translation
// moves all global state into this struct to improve its flexibility of use.
struct mc {
    // :3493
    // A table associating command letters with their implementations.
    // This is kept within this struct because it is actually mutable: the
    // octave reverse setting (§2.12, §4.6) is implemented by switching the
    // command letters associated with the octave change commands.
    struct mc_com comtbl[76];
    // :7261
    // A table associating RSS command letters (§14) with their implementations.
    // Unlike comtbl, this table is never mutated, but it is kept here
    // alongside comtbl for consistency.
    struct mc_rcom rcomtbl[12];

    // :8217
    uint8_t tempo;
    uint8_t timerb;
    uint8_t octave;
    uint8_t leng;
    uint8_t zenlen;
    uint8_t deflng;
    uint8_t deflng_k;
    uint8_t calflg;
    uint8_t hsflag;
    uint8_t lopcnt;
    int8_t volss;
    int8_t volss2;
    int8_t octss;
    uint8_t nowvol;
    // The current line number.
    // Only set during error reporting.
    uint16_t line;
    // Pointer within mml_buf to the start of the current line.
    // Only set during the first pass and during error reporting.
    char *linehead;
    uint8_t length_check1;
    uint8_t length_check2;
    uint8_t allloop_flag;
    uint16_t qcommand;
    // Pointer within m_buf right after a preceding )^ or (^ command (§5.5).
    // Used to remove the accent command when the note right after it is
    // skipped.
    uint8_t *acc_adr;
    // Start position for playback (§2.24).
    uint16_t jump_flag;

    // :8242
    // Per-part, per-note transposition (§4.15).
    // The value of these variables is always -1, 0, or 1.
    int8_t def_a;
    int8_t def_b;
    int8_t def_c;
    int8_t def_d;
    int8_t def_e;
    int8_t def_f;
    int8_t def_g;

    // :8250
    uint16_t master_detune;
    uint16_t detune;
    uint16_t alldet;
    uint8_t bend;
    int16_t pitch;

    // :8256
    uint8_t bend1;
    uint8_t bend2;
    uint8_t bend3;

    // :8260
    // Global transposition setting (§2.27).
    uint8_t transpose;

    // :8262
    uint8_t fm_voldown;
    uint8_t ssg_voldown;
    uint8_t pcm_voldown;
    uint8_t rhythm_voldown;
    uint8_t ppz_voldown;

    // :8268
    uint8_t fm_voldown_flag;
    uint8_t ssg_voldown_flag;
    uint8_t pcm_voldown_flag;
    uint8_t rhythm_voldown_flag;
    uint8_t ppz_voldown_flag;

    // :8294
    uint8_t pcm_vol_ext;

    // :8326
    // The current part being processed, starting at 1 for part A.
    uint8_t part;
    // The sound source associated with the current part being processed. See
    // the constants at :8310.
    uint8_t ongen;
    // The current pass being performed over the input.
    //
    // 0: first pass (p1cloop, :533): handles headers and instrument definitions
    // 1: second pass (cmloop, :610): handles all parts except R
    // 2: rhythm pass (rt, :1007): handles R part (rhythm patterns)
    //
    // This variable is not actually read in this implementation. In the
    // original, it is used to control the return location after processing
    // macro definitions.
    uint8_t pass;

    // :8330
    // Keeps track of the highest instrument number (plus one) used in the
    // current part.
    uint8_t maxprg;
    // Set to maxprg before processing rhythm pattern definitions, to keep track
    // of how many more patterns need to be processed. Rhythm patterns defined
    // beyond the maximum one actually used will not be included in the output.
    uint8_t kpart_maxprg;
    // Stores the current SSG rhythm "instrument" number (see MML manual
    // §6.1.3). The high bit (8000h) is always set when this is populated by
    // the @ command.
    uint16_t lastprg;

    // :8334
    // Flags describing the previous content processed, mainly for deciding when
    // to make decisions about compressing tied notes and rests (see the press
    // function, :5348). For example, the sequence c2&c2 can be compressed into
    // c1 to save space in the output.
    //
    // Format: R000PTKL
    // L: previous content was a note length
    // K: previous content was an adjustment of a previous note length
    // T: previous content was a tie command (FBh)
    // P: previous content was a portamento
    // R: previous content was a RSS shot/dump command
    uint8_t prsok;

    // :8341
    // Flags describing how to store instrument data.
    //
    // Bit 0: if set, includes instrument data in the M file (/V option)
    // Bit 1: if set, saves instrument data to an FF file (/VW option)
    uint8_t prg_flg;
    // Whether an FF file has been read (#FFFile header, §2.4).
    uint8_t ff_flg;
    // Whether the module is being compiled for the X68000 system (/M option).
    uint8_t x68_flg;
    // Whether the module is being compiled for the FM-TOWNS system (/T option).
    uint8_t towns_flg;
    // Whether the DT2 parameter is included in instrument definitions
    // (#DT2Flag header, §2.14).
    uint8_t dt2_flg;
    // Whether the module is being compiled for the IBM PC system (/L option).
    uint8_t opl_flg;
    // Whether to play the module after compilation (/P or /S option).
    uint8_t play_flg;
    // Whether to save the module data after compilation (disabled using /S).
    uint8_t save_flg;
    // Whether PMD is resident.
    uint8_t pmd_flg;
    // Whether the SSG detune/LFO is set to extended (#Detune Extend header,
    // §2.16).
    uint8_t ext_detune;
    // Whether the LFO speed is set to extended (#LFOSpeed Extend header,
    // §2.17).
    uint8_t ext_lfo;
    // Whether the SSG/PCM envelope speed is set to extended (#EnvelopeSpeed
    // Extend header, §2.18).
    uint8_t ext_env;
    // Whether to print the module memo data when playing (disabled using /O).
    uint8_t memo_flg;
    // Whether PCM data should be loaded when playing (disabled using /A).
    uint8_t pcm_flg;
    // Whether to display part length information after compilation (/C option).
    uint8_t lc_flag;
    // Default loop count (#LoopDefault header, §2.13).
    uint8_t loop_def;

    // :8358
    uint8_t adpcm_flag;

    // :8362
    uint8_t ss_speed;
    int8_t ss_depth;
    uint8_t ss_length;
    uint8_t ss_tie;

    // :8367
    uint8_t ge_delay;
    int8_t ge_depth;
    int8_t ge_depth2;
    uint8_t ge_tie;
    uint8_t ge_flag1;
    uint8_t ge_flag2;
    uint8_t ge_dep_flag;

    // :8375
    uint8_t skip_flag;
    uint8_t tie_flag;
    uint8_t porta_flag;

    // :8379
    // The part letters of FM3Extend parts (§2.20), or 0 if not set.
    char fm3_partchr[3];
    // The address where the FM3Extend part offsets will be written (following
    // the C6h command).
    uint8_t *fm3_ofsadr;
    // The part letters of PPZExtend parts (§2.25), or 0 if not set.
    char pcm_partchr[8];
    // The address where the PPZExtend part offsets will be written (following
    // the B4h command).
    uint8_t *pcm_ofsadr;

    // :8422
    // Points just past the 1Ah end-of-file marker that terminates the MML
    // content in mml_buf.
    // Used when processing #Include headers (§2.21).
    char *mml_endadr;

    // :8424
    uint16_t loptbl[32];
    uint8_t *lextbl[32];

    // :8429
    uint8_t *bunsan_start;
    uint8_t bunsan_count;
    uint8_t bunsan_work[16];
    uint8_t bunsan_length;
    uint8_t bunsan_1cnt;
    uint8_t bunsan_tieflag;
    uint8_t bunsan_1loop;
    uint8_t bunsan_gate;
    uint8_t bunsan_vol;

    // :8441
    uint8_t newprg_num;
    uint8_t alg_fb;
    uint8_t slot_1[6];
    uint8_t slot_2[6];
    uint8_t slot_3[6];
    uint8_t slot_4[6];
    char prg_name[8];

    // :8449
    uint8_t oplbuf[16];

    // :8451
    uint8_t prg_num[256];

    // :8453
    char mml_filename[128];
    char mml_filename2[128];
    char *ppzfile_adr;
    char *ppsfile_adr;
    char *pcmfile_adr;
    char *title_adr;
    char *composer_adr;
    char *arranger_adr;
    char *memo_adr[128];
    // composer_seg and arranger_seg are not needed in this version.

    // :8465
    // The source MML file.
    // When #Include (§2.21) is processed, the contents of the included MML file
    // are added within this buffer at the correct location, along with a header
    // and trailer used by error handling to report the included file name.
    //
    // Included file structure:
    // [01h] [null-terminated filename] [LF]
    // [included file contents, followed by CRLF if necessary]
    // [02h] [LF]
    //
    // The MML content as a whole is terminated by CRLF and a 1Ah end-of-file
    // marker; the compilation loops treat the 1Ah as the end of the input.
    char mml_buf[61 * 1024];

    // :8472
    // Pointers within mml_buf to the start of numbered macro definitions.
    char *hsbuf2[256];
    // Named macro definitions.
    struct mc_hs3 hsbuf3[256];

    // :8480
    // The output filename. null-terminated.
    char m_filename[128];
    // Pointer within m_filename to the first character of the file extension
    // (after the "."). Used for format 2 of the #Filename header (§2.1).
    char *file_ext_adr;
    // The output M file.
    uint8_t m_buf[63 * 1024];

    // :8495
    // Name of the external instrument file (#FFFile header, §2.4).
    // null-terminated.
    char v_filename[128];
    // Instrument data, stored in the format of an FF instrument bank file.
    uint8_t voice_buf[8192];

    // LC.INC:583
    // Message printed to display the part length when the /C option is used.
    // This is mutable: the part letter is written to this string when
    // processing the part so that the entire message can be printed at once.
    char part_mes[17];

    // LC.INC:590
    // Whether part length printing is enabled.
    uint8_t print_flag;
    // The total length of the current part.
    uint32_t all_length;
    // The total length of the current part at the time the L command (§10.2) is
    // used.
    // This means this is actually the length of the part _before_ the loop, not
    // the loop length printed when using the /C option.
    uint32_t loop_length;
    // The total length of the song (maximum length among all parts).
    uint32_t max_all;
    // The total length of the global loop section of the song.
    // Unlike loop_length, this is actually the length of the loop itself, not
    // the part before it.
    uint32_t max_loop;
    // The offsets of FM3Extend (§2.20) parts.
    uint16_t fm3_adr[3];
    // The offsets of PPZExtend (§2.25) parts.
    uint16_t pcm_adr[8];
    // Whether there is an infinite local loop (§10.1) in the current part.
    uint8_t loop_flag;
    // The underscore-prefixed versions of fm3_partchr and pcm_partchr are not
    // needed in this translation, since we don't overwrite the values of the
    // original fields to 0 during compilation. See the note on cmloop in mc.c.

    // PCMLOAD.INC:1478
    uint8_t retry_flag;
    uint8_t key_check_push;
    uint16_t wait_clock;
    uint8_t adpcm_wait;
    uint16_t mmask_port;
    uint8_t mmask_push;
    char filename_buf[128];
    // The segment fields are omitted; pointers are used instead.
    char *filename_ofs;
    char *filename_ofs2;
    uint8_t *pcmdata_ofs;
    uint8_t pcmdata_size_s;
    uint16_t pcmdata_size;
    uint8_t *pcmwork_ofs;
    uint16_t port46;
    uint16_t port47;
    uint16_t pcmstop;
    uint16_t pcmstart;
    uint16_t fhand2;
    uint8_t ppz_bank;

    // The si and di x86 registers are used heavily for input and output logic
    // in the original assembly implementation, and they are replicated here as
    // part of the global state of the program. Not all uses of si and di in the
    // original use these fields in this translation, but most do, because it
    // provides a very convenient way to track the current location in the MML
    // source file (si) and M output file (di).
    //
    // This implementation uses char consistently for printable text, such as
    // the MML source file, and uint8_t for binary data, such as the M output
    // file. There are contexts where si and di need to point to a data type
    // they are not normally associated with: C11's anonymous unions make this
    // simple, by allowing sib and dic to alias the si and di fields for their
    // secondary data types.
    union {
        char *si;
        uint8_t *sib;
    };
    union {
        uint8_t *di;
        char *dic;
    };

    const struct mc_sys *sys;
    const struct mc_hw *hw;
    // Checks for PMD resident (e.g. :384) check whether this is non-null.
    const struct mc_pmd *pmd;
    // A NULL pps, ppz8, or p86 means that resident driver is unavailable.
    const struct mc_drv_pps *pps;
    const struct mc_drv_ppz8 *ppz8;
    const struct mc_drv_p86 *p86;
    void *user_data;
};

// Initializes the global state of the program.
void mc_init(struct mc *mc);
// Runs the program.
void mc_main(struct mc *mc, char *cmdline);

#endif
