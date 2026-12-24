# MC harness-based tests

Runs the MC, MCH and EFC trace hosts against a directory of test cases. Each
test case is a source file to be compiled (`.MML`, or `.EML` for EFC), and the
file must begin with comment lines:

- `; Output: TEST.M, TEST.FF` - defines the output files to compare against
- `; Extra input: ext/TEST.FF` - additional input files for the compiler
- `; Options: /VW TEST.MML TEST` - command line passed to the compiler,
  defaulting to just the MML file name
- `; Command: efc` - the command the case is for, for the cases that do not
  test `mc` itself
- `; Exit status: 1` - the status the compiler is expected to exit with,
  defaulting to 0 and usually omitted
- `; PMD: resident` - makes the trace host install a fake resident PMD; without
  it the compiler sees no PMD. A board name (`pmd`, `pmdb2`, `pmd86`, `pmdppz`,
  `pmdppze`) is accepted as shorthand for a resident PMD of that board
- `; Board: pmdb2` - selects the board the fake resident PMD reports; defaults
  to `pmdb2`
- `; Drivers: pps ppz8 p86` - installs the named fake resident external
  drivers (PPSDRV on INT 64h, PPZ8 on INT 7Fh, and P86DRV on INT 65h); space or
  comma separated

Cases also carry a `; PMDMML.MAN §...` comment naming the manual section(s)
they cover; like the other comment headers, it is ignored by the harness.

The console output is compared against a golden named after the case's stem
(`TEST.OUT` for `TEST.MML` or `TEST.EML`), in the same directory as the case.

The harness runs the trace hosts (`mc-trace`, `mch-trace`, `efc-trace`) built
from `trace.c` and the compiler sources instead of the installed compiler
binaries. The trace host instruments the resident driver vtables: every call the
compiler makes into a resident PMD or an external driver is recorded, in
order, in `TEST.LOG`, one event per line. The PMD events are `tondat`, `mstop`,
`musdat`, `musname`, `mstart`, `drvchk N` for `get_board`, `pcm` for
`get_pcm_adr`, `workadr` for `get_workadr`, and `ff BAR` for `ff_music`. The
external driver events are `pps mem SIZE`, `ppz8 load FORMAT BANK FILENAME
RESULT`, `p86 busy N`, `p86 version VERSION`, and `p86 read FILENAME RESULT`.
Cases that do not use `; PMD: resident` or `; Drivers:` make no such calls.
The `.LOG` golden is optional: a missing `.LOG` is treated as an empty file, so
a case only needs one when the trace produces output.

Every file named by `; Output:` must be produced in the run directory and must
match the file of the same name in the cases directory. A case that expects a
nonzero exit status may omit `; Output:` if the compiler fails before writing
any file. Files listed by
`; Extra input:` are read from the case's directory and copied into the run
directory under their file name, so seeds for tests can be kept in a
subdirectory (`ext/` holds the external voice files) and cannot be mistaken for
goldens. A case in a command subdirectory can name a seed shared with the mc
cases as `../ext/NAME`.

`mc` is the primary command and the default one, so the cases in `cases/`
itself test it and must not name a command. The other commands have their own
subdirectory, named after them: `cases/mch` and `cases/efc`. Every case there
must name its command in a `; Command:` line, and the case must use the input
extension that command takes. A header or extension that does not match the
directory fails the case rather than skipping it.

`mch` only compiles and plays, so it cannot save a file: its cases have no
`; Output:` and compare the console output alone. Adding a command means
extending `Command` in `harness.zig` and passing its path from `build.zig`.

Use `repro.py` to take an input source file and produce the true expected
output by running the original binary under Unicorn. The `; Command:` header selects
`MC.EXE`, `MCH.EXE` or `EFC.EXE` from the directory named on the command line.
With `; PMD: resident`, `repro.py` installs a fake resident PMD at INT 60h that
returns buffers with the same initial contents as the trace host and writes the
same event trace to `TEST.LOG`. With `; Drivers:`, it also installs fake
PPSDRV, PPZ8, and P86DRV handlers whose calls are logged in the same form as
the trace host; the PPZ8 and P86DRV mocks check the run directory for files,
and P86DRV validates the `.P86`/`.PPC` headers, so the 64 KiB resident ADPCM
memory and the 32 KiB PPS area start zeroed on both hosts.

```
uv run repro.py ../../original/mc48s cases cases/INPUT.MML
uv run repro.py ../../original/mc48s cases/efc cases/efc/INPUT.EML
```

The script implements only the DOS services these commands use (console
output, file I/O, and process termination), plus the fake resident PMD when
`; PMD: resident` is present, so it does not need DOSBox-X.

MC requires CRLF line endings in the input source, and the harness splits the
header comments on them. `.gitattributes` declares `*.MML` and `*.EML` as
`eol=crlf`; make sure the working tree matches that before regenerating
goldens.

Case file names are not limited to DOS 8.3; use descriptive names that group
related functionality. A case's output files are normally named after its stem.

## EFC cases

EFC compiles an effect MML (`.EML`) into an `.EFC` file of FM/SSG effect data.
Its MML differs from MC's: parts are numbered from 0 rather than lettered, and
effect commands (`n`, `N`) are attached to them. It refuses to compile without
tone data, so either `/V` or a voice file has to be named on the command line;
a `#Option /V` inside the MML is too late, because EFC checks before it parses
the MML.

## MCH cases

MCH is MC's evaluation build: it compiles and then plays instead of writing the
compiled file, so a case can only check what it prints. Without a resident PMD
there is nothing to play, and it reports that after compiling.
