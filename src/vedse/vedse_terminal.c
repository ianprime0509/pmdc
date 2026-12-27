// cfmakeraw is a BSD extension that glibc only exposes when a feature macro
// asks for it, and the build's -std=c11 hides it otherwise.
#define _DEFAULT_SOURCE

#include "vedse_terminal.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

// The kitty progressive enhancement flags this backend asks for. The bits are
// the protocol's: disambiguate escape codes, report event types, report all
// keys as escape codes, and report associated text. Reporting all keys is what
// makes text keys, and so their releases, arrive as escape codes at all, and
// the associated text keeps the character each key produces available.
enum {
    terminal_flag_disambiguate = 0x01,
    terminal_flag_event_types = 0x02,
    terminal_flag_all_keys = 0x08,
    terminal_flag_associated_text = 0x10,
};

// The key event types the protocol reports. Releases only clear the key
// bitmap: the BIOS reported a held key through INT 18h, AH=04h, not as a
// keystroke.
enum {
    terminal_event_press = 1,
    terminal_event_repeat = 2,
    terminal_event_release = 3,
};

// The kitty codes of the keys the editor's tables know. Escape, Enter, Tab and
// Backspace keep their C0 codes; the protocol assigns the functional keys
// codes in the Private Use Area.
enum {
    terminal_key_tab = 9,
    terminal_key_enter = 13,
    terminal_key_escape = 27,
    terminal_key_backspace = 127,
    terminal_key_private = 57344,
    terminal_key_insert = 57348,
    terminal_key_delete = 57349,
    terminal_key_left = 57350,
    terminal_key_right = 57351,
    terminal_key_up = 57352,
    terminal_key_down = 57353,
    terminal_key_page_up = 57354,
    terminal_key_page_down = 57355,
    terminal_key_home = 57356,
    terminal_key_end = 57357,
    terminal_key_f1 = 57364,
    terminal_key_f2 = 57365,
    terminal_key_f3 = 57366,
    terminal_key_f4 = 57367,
    terminal_key_f5 = 57368,
    terminal_key_f6 = 57369,
    terminal_key_f7 = 57370,
    terminal_key_f8 = 57371,
    terminal_key_f9 = 57372,
    terminal_key_f10 = 57373,
    terminal_key_f11 = 57374,
    terminal_key_f12 = 57375,
    // The keypad's digits, which the PC-98's ten key reports as the digits they
    // produce and the editor reads as numbers (:346).
    terminal_key_kp_0 = 57399,
    terminal_key_kp_9 = 57408,

    // The scan code given to a key the editor's tables do not contain. No entry
    // in key_table (:1396) or sound_c_table (:1443) uses it, so the editor
    // ignores the key, as it did a BIOS scan code it had no entry for
    // (:162-185).
    terminal_key_no_scan = 0xff,
};

// A music key: the character the key itself produces (its code), the character
// the key makes (which differs from it for the shifted keys), the PC-98 scan
// code the editor matches the key by (sound_c_table :1443), and the keyboard
// bitmap group and bit the same key is played through (sound_buffer :1447).
// Both tables are the original's, so the entries here are in sound_buffer's
// order and must agree with them.
//
// The PC-98's ':' and '_' keys stand where a terminal's shifted ';' and '-'
// are, so a music key is matched by the character the key makes, which the
// terminal reports as the event's associated text.
struct terminal_music_key {
    char code;
    char chr;
    uint8_t scan;
    uint8_t group;
    uint8_t bit;
};

static const struct terminal_music_key music_keys[] = {
    {'a', 'a', 0x1d, 0x03, 0x20}, // A-
    {'z', 'z', 0x29, 0x05, 0x02}, // A
    {'s', 's', 0x1e, 0x03, 0x40}, // B-
    {'x', 'x', 0x2a, 0x05, 0x04}, // B
    {'c', 'c', 0x2b, 0x05, 0x08}, // C
    {'f', 'f', 0x20, 0x04, 0x01}, // D-
    {'v', 'v', 0x2c, 0x05, 0x10}, // D
    {'g', 'g', 0x21, 0x04, 0x02}, // E-
    {'b', 'b', 0x2d, 0x05, 0x20}, // E
    {'n', 'n', 0x2e, 0x05, 0x40}, // F
    {'j', 'j', 0x23, 0x04, 0x08}, // G-
    {'m', 'm', 0x2f, 0x05, 0x80}, // G
    {'k', 'k', 0x24, 0x04, 0x10}, // A-
    {',', ',', 0x30, 0x06, 0x01}, // A
    {'l', 'l', 0x25, 0x04, 0x20}, // B-
    {'.', '.', 0x31, 0x06, 0x02}, // B
    {'/', '/', 0x32, 0x06, 0x04}, // C
    {';', ':', 0x27, 0x04, 0x80}, // D-
    {'-', '_', 0x33, 0x06, 0x08}, // D
    {']', ']', 0x28, 0x05, 0x01}, // E-
};

// A key this backend maps to the PC-98 keyboard: the kitty code that stands in
// for it, the PC-98 scan code the editor matches the key by, and the character
// the BIOS reported in AL. Only the numeric input and the digit test (:150-153)
// read AL, so the keys whose PC-98 character the code does not give keep it 0.
struct terminal_command_key {
    uint32_t code;
    uint8_t scan;
    uint8_t chr;
};

static const struct terminal_command_key command_keys[] = {
    {terminal_key_escape, 0x00, 0x1b},   // esc
    {terminal_key_page_up, 0x36, 0},     // rollup
    {terminal_key_page_down, 0x37, 0},   // rolldown
    {terminal_key_up, 0x3a, 0},          // up
    {terminal_key_down, 0x3d, 0},        // down
    {terminal_key_left, 0x3b, 0},        // left
    {terminal_key_right, 0x3c, 0},       // right
    {terminal_key_enter, 0x1c, 0x0d},    // cr
    {'q', 0x10, 'q'},                    // q
    {terminal_key_insert, 0x38, 0},      // ins
    {terminal_key_delete, 0x39, 0},      // del
    {terminal_key_f1, 0x62, 0},          // f・1
    {terminal_key_f2, 0x63, 0},          // f・2
    {terminal_key_f3, 0x64, 0},          // f・3
    {terminal_key_f4, 0x65, 0},          // f・4
    {terminal_key_f6, 0x67, 0},          // f・6
    {terminal_key_f7, 0x68, 0},          // f・7
    {terminal_key_f8, 0x69, 0},          // f・8
    {terminal_key_f9, 0x6a, 0},          // f・9
    {terminal_key_f10, 0x6b, 0},         // f・10
    {terminal_key_f11, 0x3f, 0},         // help
    // Backspace is not in the editor's tables, so the editor ignores it
    // (:177-185), but the line input still has to erase the last character on
    // it, as DOS's buffered input does (:355, :433).
    {terminal_key_backspace, 0x0e, 0x08}, // backspace
};

// One decoded key event, before the editor's tables are applied to it.
struct terminal_key_event {
    // The key's unshifted code point, or a functional key's code, which is
    // either a C0 code or a Private Use Area value. 0 when the event is a
    // functional key the backend does not know.
    uint32_t code;
    // The first code point of the event's associated text, or 0 when the key
    // produces no text.
    uint32_t text;
    uint8_t type;
    // True for the keys the protocol reports as codes rather than as text.
    bool functional;
};

// The parameter fields of a CSI sequence, each cut at its first ':' sub-field,
// which is all the backend reads: a key code's first alternate value, the
// event type of a modifier field, or the first text code point.
struct terminal_parameters {
    uint32_t field[3];
    uint32_t sub[3];
    bool present[3];
    bool sub_present[3];
};

static void parse_parameters(const uint8_t *bytes, uint8_t length, struct terminal_parameters *parameters) {
    memset(parameters, 0, sizeof(*parameters));
    uint8_t field = 0;
    bool sub = false;
    for (uint8_t i = 0; i < length; i++) {
        if (bytes[i] == ';') {
            if (++field == 3) return;
            sub = false;
        } else if (bytes[i] == ':') {
            sub = true;
        } else if (bytes[i] >= '0' && bytes[i] <= '9') {
            if (sub) {
                parameters->sub[field] = parameters->sub[field] * 10 + (uint32_t)(bytes[i] - '0');
                parameters->sub_present[field] = true;
            } else {
                parameters->field[field] = parameters->field[field] * 10 + (uint32_t)(bytes[i] - '0');
                parameters->present[field] = true;
            }
        }
    }
}

// The functional key a CSI sequence's letter stands for. Such a sequence is
// CSI 1 ; modifiers <letter>, with the 1 omitted when there are no modifiers.
static uint32_t functional_letter_key(uint8_t letter) {
    switch (letter) {
    case 'A': return terminal_key_up;
    case 'B': return terminal_key_down;
    case 'C': return terminal_key_right;
    case 'D': return terminal_key_left;
    case 'F': return terminal_key_end;
    case 'H': return terminal_key_home;
    case 'P': return terminal_key_f1;
    case 'Q': return terminal_key_f2;
    // F3 has no letter form: CSI R is a cursor position report.
    case 'S': return terminal_key_f4;
    default: return 0;
    }
}

// The functional key a CSI number ~ sequence designates. The keys that also
// have a letter form are listed too, since a terminal may report either.
static uint32_t functional_number_key(uint32_t number) {
    switch (number) {
    case 2: return terminal_key_insert;
    case 3: return terminal_key_delete;
    case 5: return terminal_key_page_up;
    case 6: return terminal_key_page_down;
    case 7: return terminal_key_home;
    case 8: return terminal_key_end;
    case 11: return terminal_key_f1;
    case 12: return terminal_key_f2;
    case 13: return terminal_key_f3;
    case 14: return terminal_key_f4;
    case 15: return terminal_key_f5;
    case 17: return terminal_key_f6;
    case 18: return terminal_key_f7;
    case 19: return terminal_key_f8;
    case 20: return terminal_key_f9;
    case 21: return terminal_key_f10;
    case 23: return terminal_key_f11;
    case 24: return terminal_key_f12;
    default: return 0;
    }
}

static bool is_functional_code(uint32_t code) {
    return code >= terminal_key_private || code == terminal_key_escape ||
           code == terminal_key_enter || code == terminal_key_tab ||
           code == terminal_key_backspace;
}

static uint8_t event_type(const struct terminal_parameters *parameters) {
    uint32_t type = parameters->sub_present[1] ? parameters->sub[1] : terminal_event_press;
    return type >= terminal_event_press && type <= terminal_event_release ? (uint8_t)type : terminal_event_press;
}

// The character the BIOS reported in AL for an event: the text the key
// produces, or its unshifted code point when the terminal sends no text.
// Functional keys report no character.
static uint8_t event_chr(const struct terminal_key_event *event) {
    uint32_t chr = event->text != 0 ? event->text : event->code;
    return chr <= 0xff ? (uint8_t)chr : 0;
}

static void queue_key(struct vedse_terminal *terminal, uint8_t scan, uint8_t chr) {
    // A full queue drops the key, as the DOS keyboard buffer did.
    if (terminal->queue_length == vedse_terminal_queue_size) return;

    uint8_t index = (uint8_t)((terminal->queue_head + terminal->queue_length) % vedse_terminal_queue_size);
    terminal->queue[index] = (struct vedse_key){.chr = chr, .scan = scan};
    terminal->queue_length++;
}

static bool queue_dequeue(struct vedse_terminal *terminal, struct vedse_key *key) {
    if (terminal->queue_length == 0) return false;

    *key = terminal->queue[terminal->queue_head];
    terminal->queue_head = (uint8_t)((terminal->queue_head + 1) % vedse_terminal_queue_size);
    terminal->queue_length--;
    return true;
}

// True when the event is this music key; see the table above for what the two
// characters of an entry mean.
static bool music_key_matches(const struct terminal_music_key *key, const struct terminal_key_event *event) {
    // The event's key is either the key the table names or the character the key
    // makes, which the terminal reports as the key's own code when it is not
    // shifted.
    if ((uint32_t)key->code != event->code && (uint32_t)key->chr != event->code) return false;

    // A shift does not change the PC-98 scan code a key reports, so an unshifted
    // music key matches whichever shifts the terminal applies to it. The PC-98
    // keys that a terminal's shifted ';' and '-' stand for are matched by the
    // character they make, and a release is matched whether or not the terminal
    // sends that character with it, so that the key's bit is always cleared.
    return key->code == key->chr || event->type == terminal_event_release ||
           (uint32_t)key->chr == event->text;
}

// The music key an event plays, or NULL.
static const struct terminal_music_key *find_music_key(const struct terminal_key_event *event) {
    for (size_t i = 0; i < sizeof(music_keys) / sizeof(music_keys[0]); i++) {
        if (music_key_matches(&music_keys[i], event)) return &music_keys[i];
    }
    return NULL;
}

static const struct terminal_command_key *find_command_key(uint32_t code) {
    for (size_t i = 0; i < sizeof(command_keys) / sizeof(command_keys[0]); i++) {
        if (command_keys[i].code == code) return &command_keys[i];
    }
    return NULL;
}

// Applies one event: a release clears the key's bit in the keyboard bitmap, and
// a press or repeat becomes a keystroke for the editor.
static void handle_event(struct vedse_terminal *terminal, const struct terminal_key_event *event) {
    const struct terminal_music_key *music = find_music_key(event);
    if (music != NULL) {
        if (event->type == terminal_event_release) {
            terminal->bitmap[music->group] &= (uint8_t)~music->bit;
        } else {
            terminal->bitmap[music->group] |= music->bit;
            queue_key(terminal, music->scan, event_chr(event));
        }
        return;
    }
    if (event->type == terminal_event_release) return;

    const struct terminal_command_key *command = find_command_key(event->code);
    if (command != NULL) {
        queue_key(terminal, command->scan, command->chr);
        return;
    }

    if (event->code >= terminal_key_kp_0 && event->code <= terminal_key_kp_9) {
        queue_key(terminal, terminal_key_no_scan, (uint8_t)('0' + (event->code - terminal_key_kp_0)));
        return;
    }

    // A functional key the tables do not contain is no keystroke at all: the
    // original's keyboard buffer only ever held keys the BIOS had scan codes
    // for. Every other key is a keystroke the editor ignores.
    if (!event->functional) queue_key(terminal, terminal_key_no_scan, event_chr(event));
}

// Decodes one key event from the front of the input. Returns the number of
// bytes it took, 0 when the input ends in the middle of an event, or -1 when
// the first byte cannot begin an event.
static int decode_event(const uint8_t *input, uint8_t length, struct terminal_key_event *event) {
    event->code = 0;
    event->text = 0;
    event->type = terminal_event_press;
    event->functional = false;

    // The enhancements turn every key into an escape code, except for the C0
    // codes of Enter, Tab and Backspace, which the protocol keeps so that a
    // shell can still be driven after a program leaves the mode on.
    if (input[0] != 0x1b) {
        switch (input[0]) {
        case 0x0d:
            event->code = terminal_key_enter;
            event->functional = true;
            break;
        case 0x09:
            event->code = terminal_key_tab;
            event->functional = true;
            break;
        case 0x08:
        case 0x7f:
            event->code = terminal_key_backspace;
            event->functional = true;
            break;
        default:
            event->code = input[0];
            event->text = input[0];
            break;
        }
        return 1;
    }

    if (length < 2) return 0;
    if (input[1] == 'O') {
        // SS3, the legacy form of the arrow and F1-F4 keys.
        if (length < 3) return 0;
        event->code = functional_letter_key(input[2]);
        event->functional = true;
        return 3;
    }
    if (input[1] != '[') return -1;

    uint8_t i = 2;
    while (i < length && input[i] >= 0x30 && input[i] <= 0x3f) i++;
    if (i == length) return 0;
    uint8_t final = input[i];
    if (final < 0x40 || final > 0x7e) return -1;

    struct terminal_parameters parameters;
    parse_parameters(input + 2, (uint8_t)(i - 2), &parameters);
    event->type = event_type(&parameters);

    switch (final) {
    case 'u':
        event->code = parameters.field[0];
        event->text = parameters.present[2] ? parameters.field[2] : 0;
        event->functional = is_functional_code(event->code);
        break;
    case '~':
        event->code = functional_number_key(parameters.field[0]);
        event->functional = true;
        break;
    default:
        // Every other final byte is a functional key reported in its letter
        // form, or a sequence the backend does not interpret, such as a
        // terminal's reply to a query. Either way it is not a keystroke.
        event->code = parameters.present[0] && parameters.field[0] != 1 ? 0 : functional_letter_key(final);
        event->functional = true;
        break;
    }
    return (int)(i + 1);
}

// Decodes the complete events at the front of the input, handling them as it
// goes. Part of an event stays where it is, for the bytes still to arrive.
static void decode_input(struct vedse_terminal *terminal) {
    uint8_t consumed = 0;
    while (consumed != terminal->input_length) {
        struct terminal_key_event event;
        int length = decode_event(terminal->input + consumed, (uint8_t)(terminal->input_length - consumed), &event);
        if (length == 0) break;
        if (length < 0) {
            // Not an event at all: drop the byte that begins it, so that the
            // bytes cannot be mistaken for keystrokes.
            consumed++;
            continue;
        }
        handle_event(terminal, &event);
        consumed = (uint8_t)(consumed + length);
    }

    if (consumed != 0) {
        memmove(terminal->input, terminal->input + consumed, (size_t)(terminal->input_length - consumed));
        terminal->input_length = (uint8_t)(terminal->input_length - consumed);
    }
}

static bool read_more(struct vedse_terminal *terminal) {
    ssize_t length = read(STDIN_FILENO, terminal->input + terminal->input_length,
                          (size_t)(vedse_terminal_input_size - terminal->input_length));
    if (length <= 0) return false;
    terminal->input_length = (uint8_t)(terminal->input_length + (uint8_t)length);
    return true;
}

// Decodes everything the terminal has sent. Never blocks, so the caller can
// decide whether to wait for more: a partial event resolves once its last bytes
// arrive, and the caller waits when there is a partial event or no key at all.
static void pump(struct vedse_terminal *terminal) {
    for (;;) {
        decode_input(terminal);
        // A partial event is much shorter than the buffer, so anything that
        // fills it is not input the protocol produces; dropping a byte lets the
        // rest of it decode.
        if (terminal->input_length == vedse_terminal_input_size) {
            memmove(terminal->input, terminal->input + 1, vedse_terminal_input_size - 1);
            terminal->input_length--;
        }
        if (!read_more(terminal)) return;
    }
}

static void wait_input(void) {
    struct pollfd descriptor = {.fd = STDIN_FILENO, .events = POLLIN};
    int result;
    do {
        result = poll(&descriptor, 1, -1);
    } while (result == -1 && errno == EINTR);
}

bool vedse_terminal_init(struct vedse_terminal *terminal) {
    memset(terminal, 0, sizeof(*terminal));
    if (tcgetattr(STDIN_FILENO, &terminal->saved_termios) != 0) return false;

    // Raw mode: the editor reads every keystroke as it is typed, and its screen
    // is written with the escape sequences it prints itself.
    struct termios raw = terminal->saved_termios;
    cfmakeraw(&raw);
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 0;
    if (tcsetattr(STDIN_FILENO, TCSANOW, &raw) != 0) return false;

    int flags = fcntl(STDIN_FILENO, F_GETFL);
    if (flags == -1 || fcntl(STDIN_FILENO, F_SETFL, flags | O_NONBLOCK) == -1) {
        tcsetattr(STDIN_FILENO, TCSANOW, &terminal->saved_termios);
        return false;
    }
    terminal->saved_flags = flags;

    // Push the enhancements the backend needs, so that the terminal's own flags
    // come back when they are popped again.
    printf("\x1b[>%du", terminal_flag_disambiguate | terminal_flag_event_types |
                            terminal_flag_all_keys | terminal_flag_associated_text);
    fflush(stdout);

    terminal->started = true;
    return true;
}

void vedse_terminal_destroy(struct vedse_terminal *terminal) {
    if (!terminal->started) return;

    fputs("\x1b[<u", stdout);
    fflush(stdout);
    tcsetattr(STDIN_FILENO, TCSANOW, &terminal->saved_termios);
    fcntl(STDIN_FILENO, F_SETFL, terminal->saved_flags);
    terminal->started = false;
}

bool vedse_terminal_check_key(struct vedse_key *key, void *user_data) {
    struct vedse_terminal *terminal = user_data;
    pump(terminal);
    if (terminal->queue_length == 0) return false;

    *key = terminal->queue[terminal->queue_head];
    return true;
}

struct vedse_key vedse_terminal_get_key(void *user_data) {
    struct vedse_terminal *terminal = user_data;
    struct vedse_key key;

    pump(terminal);
    while (!queue_dequeue(terminal, &key)) {
        wait_input();
        pump(terminal);
    }
    return key;
}

bool vedse_terminal_get_key_check(struct vedse_key *key, void *user_data) {
    struct vedse_terminal *terminal = user_data;
    pump(terminal);
    return queue_dequeue(terminal, key);
}

uint8_t vedse_terminal_key_bitmap(uint8_t index, void *user_data) {
    const struct vedse_terminal *terminal = user_data;
    return index < vedse_terminal_group_count ? terminal->bitmap[index] : 0;
}
