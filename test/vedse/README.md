# VEDSE trace tests

VEDSE is an interactive terminal editor: its observable output is the text it
prints, the FM register writes it makes, and the `.FF` and `.MML` files it
writes. Unlike PMD there is no timer, because the editor does nothing until a
key is read. Each case is a script (`NAME.RUN`) that both hosts execute:

- `repro.py` runs the reference `original/vedse19a/VEDSE.EXE` under Unicorn,
  with a fake DOS, a fake FM board, and a scripted keyboard.
- `trace.c`, built as `vedse-trace`, calls the translated editor's typed
  interface with the same board and keyboard models.

Both write the same `NAME.LOG`, one event per line, and `harness.zig` compares
them. There is no `.OUT` file: the terminal text is part of the event stream, so
that a response can be tied to the input that caused it.

`zig build test` runs the checked-in goldens; it needs neither Python nor
Unicorn. Regenerating a golden needs both.

## Reproducing a golden

The reference binary lives in `original/vedse19a`. Run one case at a time, or
all of them:

    cd test/vedse
    uv run repro.py ../../original/vedse19a cases LOAD_26K
    uv run repro.py ../../original/vedse19a cases --all

Fixtures live in `cases/fixtures`; a script names them relative to `cases/` in
its `Files:` header, e.g. `Files: fixtures/BANK.FF`.

The trace tests are `zig build test-vedse-traces`. The harness accepts
`--verbose` for per-case results.

## Script format

A `;` starts a comment. Comment lines at the top of the file are headers:

    ; Board: 26K
    ; Chip: YM2203
    ; Files: fixtures/BANK.FF

- `Board` selects the fake board: `26K` (PC-98, chips at 088h/08Ah and
  08Ch/08Eh), `86B` (PC-98, chips at 188h/18Ah and 18Ch/18Eh, OPNA present), or
  `none`, which answers every probe as absent.
- `Chip` is `YM2203` or `YM2608`. It is primarily documentation, but the 86B
  board needs a YM2608 and the 26K board a YM2203.
- `Files` lists fixtures to copy into the run directory, space separated and
  relative to `cases/`. The editor opens them by name. Optional.
- `Reads: on` records `inb` events on both hosts for diagnosis. No checked-in
  case uses it; reads are otherwise not part of a golden.

A `;` line after the headers is an ordinary comment and is ignored.

Every other line is one action:

| Action | Effect |
| --- | --- |
| `main OPTS` | runs the editor with `OPTS` as its command line |
| `key-press KEY` | presses `KEY` |
| `key-release KEY` | releases `KEY` |

`main` runs the editor to its exit. The key actions in the file are the
editor's input stream: they are consumed in order as the editor reads the
keyboard, so a `key-press` may be interleaved with the output it causes.

`KEY` is one of:

- A command key, as VEDSE.DOC names it: `esc`, `rollup`, `rolldown`, `up`,
  `down`, `left`, `right`, `cr`, `q`, `ins`, `del`, `f1`-`f4`, `f6`-`f10`,
  `help`.
- A digit, `0`-`9`, for the numeric input.
- A music key, by the character it produces: `z s x c f v g b n j m k , l . /
  : _ ] a`. The PC-98 keys that a terminal's shifted `;` and `-` stand for are
  named by the character they make; `;` and `-` are also accepted.

## Execution model

The editor is read through INT 18h (the translated editor through the keyboard
half of `vedse_hw`), and the tests drive that from the script:

- A key press queues a keystroke and, for a music key, sets its keyboard
  bitmap bit; a release clears the bit.
- Each keyboard call enacts at most one pending key event, in script order.
  Releases are enacted at any call; a press is only enacted at a call that
  needs a keystroke, so a key stays held until its release comes up.
- The editor's note hold loop polls the bitmap through INT 18h, AH=04h. Because
  a pending press blocks later releases, a music key's `key-release` must come
  before the next `key-press`; otherwise the key is held forever and the case
  fails.

## Trace format

One event per line. There is no clock: the editor's progress is driven by the
key actions, not by time.

    print "Voice Editor for PMD .FF file with SSG-EG ver.1.9a\r\n"
    putc '0'
    outb 88 b0
    ff BANK.FF 00 00 07 00 ... 27 7 zero bytes
    mml BANK.MML "; nm alg fbl\r\n..."
    ret exit 00

- `print "TEXT"`: a terminal print (`sys->print`, DOS INT 21h, AH=09h). The
  text is UTF-8 and escaped: `\\`, `\"`, `\r`, `\n`, `\t`, `\e` for ESC, and
  `\xNN` for any other control byte. Runs of consecutive prints are merged into
  one event, because the original prints some adjacent strings in one DOS call
  that the translation prints separately (the `keypush_mes`/`keypush_dat` and
  `vname_mes`/`vname` pairs).
- `putc 'C'`: a single character (`sys->putc`, DOS INT 21h, AH=02h), escaped
  the same way with a single quote.
- `outb PORT VALUE`: an FM port write. Lowercase hex. Installs, probes, and
  parameter edits all appear; the editor's `5Fh` settle-delay port is not
  recorded (see below).
- `ff NAME BYTES...`: an FF voice bank the editor wrote, as hex bytes from a
  `create`/`write`/`close`. A trailing run of zero bytes is compressed to `N
  zero bytes`, because a bank is zero-padded to its last voice.
- `mml NAME "TEXT"`: an MML file the editor wrote, as one escaped string. The
  CRLF line endings are the original's and are escaped.
- `ret exit STATUS`: the status the editor exited with (00 normally, 01 for the
  usage path). The editor never returns.

A file is recorded when it is closed. The all-voices MML save leaves the file
open when the bank is empty, exactly as the original does, so it produces no
`mml` event.

## Board model

The fake board is deliberately small and must stay identical in both hosts:

- The first chip: the address port (base) reads 00h (BUSY clear), and the data
  port (base+2) reads back the last byte written to it, which is how the `0AAh`
  probe is answered. Register FFh is answered with 1 when the OPNA is present,
  which is what the 86B check probes for; an absent or YM2203 chip echoes the
  probe value instead.
- The second chip: the status port (base+4) reads FFh while the OPNA is off and
  00h once it is on, and the data port (base+6) echoes the last byte written,
  so the 86B check's masked-bank probe succeeds.
- The OPNA ID port 0A460h reads FFh when no OPNA is declared and 00h otherwise;
  writes to it track the check's off/on sequence.
- The `5Fh` settle port is host-owned: the editor writes it up to thousands of
  times per note, so it is neither recorded nor modelled (`vedse.h` allows
  either). An unmodelled read or write fails the case.
- Installation probes all four candidate bases (088h, 188h, 288h, 388h). An
  absent candidate answers FFh; the writes to it are still recorded.

There is no timer model and no interrupt model: the editor polls the keyboard
and never installs a handler.

## Normalization

Only these host differences are normalized:

- The `5Fh` settle writes, as above.
- The DOS line-input echo. The translated terminal backend echoes each accepted
  character and CRLF; the reference host emits the same bytes, so the two
  agree, but the echo is a property of the backend rather than of the editor.

The console text is decoded from the original's PC-98 JIS to the Unicode the
translated strings hold (the tables of `original/convert.py`), so the box
drawing and Japanese text compare equal. The `.LOG` is UTF-8.

## Cases

| Case | Covers |
| --- | --- |
| `USAGE` | no board and no filename: the title and usage text, exit status 01 |
| `NEW_26K` | 26K install probe (`0AAh` at 088h), screen, and an empty save |
| `NEW_86B` | 86B install probe (OPNA ID, register FFh, OPNA off/on), screen |
| `NONE` | no board: every candidate probe answers absent, the editor runs without a chip |
| `LOAD_26K` | an FF bank loaded from a fixture and written back, with the trailing zero run compressed |
| `NOEXT_26K` | the same through a command line that names the bank without its `.FF` |
| `NOTE_26K` | a music key: fnum/keyon registers, the hold loop, and keyoff |
| `NOTE_86B` | the same on the 86B board, whose first chip is at 188h |
| `NUMBER_26K` | the numeric input: a digit and `cr` through the DOS line input |
| `EMPTYIN_26K` | the numeric input left empty, which is rejected and changes nothing |
| `NAME_26K` | `f6` renames a voice through the line input and reprints the name |
| `MML_26K` | `f7` writes one voice to an MML file, with the SEG column |
| `MML_NOSEG_26K` | `f8` writes one voice without it |
| `MMLALL_26K` | `f9` writes every voice to one MML file, with the SEG column |
| `MMLALL_NOSEG_26K` | `f10` writes every voice without it |
| `MMLEMPTY_26K` | `f9` on a bank that does not exist: the save finds nothing and leaves its file open |
| `EDIT_26K` | cursor movement and the push/exchange/pop/pop-2 (`f1`-`f4`) buffers |
| `PARAM_26K` | value input into a parameter: its maximum, the bit rotations, the SSG-EG parameter, and the bank they save to |
| `POP2_26K` | `f4` returning an edited voice to the bank loaded at startup |
| `CURSOR_26K` | the cursor's row and column limits and the empty entries it skips |
| `OCT_26K` | `ins`/`del` octave changes and `rollup`/`rolldown` value steps |
| `HELP_26K` | the `help` key swapping the notice panel for the algorithm table and back |
| `Q_26K` | `q` exits without saving, so no FF file is written |

`cases/fixtures/BANK.FF` is a three-voice bank (96 bytes) taken from
`test/mc/cases/ext/EXT.FF`; it gives the editor voice data to display and to
save.

## Limitations

- Only the PC-98 boards are modelled. `VEDSE.EXE` is a PC-98 binary; there is
  no 88VA build.
- The note hold loop's `5Fh` delay writes are not recorded, so the trace shows
  the keyon/keyoff registers but not the length of the hold.
- A held music key cannot be released later than the next `key-press`; the
  hold loop only runs its full length when the release precedes the next key.
- The editor's disk-error path has no case: the reference host's fake DOS
  creates any file it is asked for, so a create can never fail.
- Only `vedse.c` runs under the traces. The terminal, stdio, and YMFM
  backends (`vedse_terminal`, `vedse_stdio`, `vedse_ymfm`) supply the host
  system and hardware vtables that the trace host replaces, so nothing covers
  them.

To add a case: write `NAME.RUN` (plus any fixture) in `cases/`, regenerate the
goldens with `repro.py`, and run `zig build test-vedse-traces`. Do not
hand-edit a golden without checking the change against the assembly or another
`repro.py` run.
