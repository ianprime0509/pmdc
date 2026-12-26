#!/usr/bin/env -S uv run
"""Creates/updates VEDSE expected output files using Unicorn.

Runs the original VEDSE.EXE under an emulated DOS environment and records the
events that make up the editor's observable output: the terminal text, the FM
port writes, and the MML/FF files it writes. The editor is interactive, so the
script's key actions drive its INT 18h keyboard; there is no timer.

The script to run is a .RUN file, the same one `trace.c` executes against the
translated editor. See README.md for the format.

Usage: uv run repro.py VEDSE-DIR CASES-DIR [--all] NAME[.RUN]
"""

import struct
import sys
from dataclasses import dataclass, field
from pathlib import Path

from unicorn import (
    UC_ARCH_X86,
    UC_HOOK_INSN,
    UC_HOOK_INTR,
    UC_MODE_16,
    Uc,
    UcError,
)
from unicorn.x86_const import (
    UC_X86_INS_IN,
    UC_X86_INS_OUT,
    UC_X86_REG_AX,
    UC_X86_REG_BX,
    UC_X86_REG_CS,
    UC_X86_REG_CX,
    UC_X86_REG_DS,
    UC_X86_REG_DX,
    UC_X86_REG_EFLAGS,
    UC_X86_REG_ES,
    UC_X86_REG_IP,
    UC_X86_REG_SP,
    UC_X86_REG_SS,
)

MEM_SIZE = 0x120000
PSP_SEG = 0x1000
LOAD_OFFSET = 0x100

CF = 1 << 0


# -- PC-98 text -----------------------------------------------------------
#
# VEDSE's messages are Shift JIS with the PC-98 extensions: the row 11 and 12
# box-drawing characters CP932 leaves undefined, and the JIS X 0208 characters
# Windows-31J replaced with compatibility characters. The tables are the ones
# original/convert.py restores, reproduced here so a golden can decode the
# reference console to the same Unicode the translated strings hold.

_ROW11 = (
    "\u00a0”„─━￨┃┄┅┆┇┈┉┊┋┌┍┎┏┐┑┒┓└┕┖┗┘┙┚┛"
    "├┝┞┟┠┡┢┣┤┥┦┧┨┩┪┫┬┭┮┯┰┱┲┳┴┵┶┷┸┹┺┻┼"
    "┽┾┿╀╁╂╃╄╅╆╇╈╉╊╋’¨‘“〔〕〈〉《》『』【】‒"
)
_ROW12 = (
    "─━│┃┄┅┆┇┈┉┊┋┌┍┎┏┐┑┒┓└┕┖┗┘┙┚┛├┝┞┟"
    "┠┡┢┣┤┥┦┧┨┩┪┫┬┭┮┯┰┱┲┳┴┵┶┷┸┹┺┻┼┽┾┿"
    "╀╁╂╃╄╅╆╇╈╉╊╋"
)
_OVERRIDES = {
    0x8150: 0x203E,
    0x8160: 0x301C,
    0x8161: 0x2016,
    0x817C: 0x2212,
    0x8191: 0x00A2,
    0x8192: 0x00A3,
    0x81CA: 0x00AC,
}
# SJIS has no 0x7F trail byte: row 11's cols 1-63 are 0x8640..0x867E and
# cols 64-94 are 0x8680..0x869E.
_OVERRIDES.update({0x8640 + i + (i >= 63): ord(ch) for i, ch in enumerate(_ROW11)})
_OVERRIDES.update({0x86A2 + i: ord(ch) for i, ch in enumerate(_ROW12)})


def decode_pc98(data: bytes) -> str:
    """Decodes a run of VEDSE console bytes, preserving CR and LF."""
    out = []
    i = 0
    while i < len(data):
        b = data[i]
        if 0x81 <= b <= 0x9F or 0xE0 <= b <= 0xFC:
            if i + 1 == len(data):
                raise EmulationError(f"truncated console sequence at offset {i}")
            pair = (b << 8) | data[i + 1]
            cp = _OVERRIDES.get(pair)
            if cp is None:
                cp = ord(data[i:i + 2].decode("cp932"))
            out.append(chr(cp))
            i += 2
        elif b >= 0x80:
            out.append(data[i:i + 1].decode("cp932"))
            i += 1
        else:
            out.append(chr(b))
            i += 1
    return "".join(out)


def escape(text: str, quote: str) -> bytes:
    """Escapes text the way trace.c logs a print or putc event."""
    out = bytearray()
    for c in text.encode("utf-8"):
        if c == 0x5C:
            out += b"\\\\"
        elif c == 0x0D:
            out += b"\\r"
        elif c == 0x0A:
            out += b"\\n"
        elif c == 0x09:
            out += b"\\t"
        elif c == 0x1B:
            out += b"\\e"
        elif c == ord(quote):
            out += b"\\" + bytes([c])
        elif c < 0x20 or c == 0x7F:
            out += ("\\x%02x" % c).encode("ascii")
        else:
            out.append(c)
    return bytes(out)


# -- Keys -----------------------------------------------------------------

# The music keys of sound_c_table (:1443) and sound_buffer (:1447): name, the
# PC-98 scan code, the character the key produces, and the keyboard bitmap
# group and bit. Both the key's own code and the character it makes name it.
MUSIC_KEYS = [
    ("a", 0x1D, "a", 0x03, 0x20),
    ("z", 0x29, "z", 0x05, 0x02),
    ("s", 0x1E, "s", 0x03, 0x40),
    ("x", 0x2A, "x", 0x05, 0x04),
    ("c", 0x2B, "c", 0x05, 0x08),
    ("f", 0x20, "f", 0x04, 0x01),
    ("v", 0x2C, "v", 0x05, 0x10),
    ("g", 0x21, "g", 0x04, 0x02),
    ("b", 0x2D, "b", 0x05, 0x20),
    ("n", 0x2E, "n", 0x05, 0x40),
    ("j", 0x23, "j", 0x04, 0x08),
    ("m", 0x2F, "m", 0x05, 0x80),
    ("k", 0x24, "k", 0x04, 0x10),
    (",", 0x30, ",", 0x06, 0x01),
    ("l", 0x25, "l", 0x04, 0x20),
    (".", 0x31, ".", 0x06, 0x02),
    ("/", 0x32, "/", 0x06, 0x04),
    (";", 0x27, ":", 0x04, 0x80),
    ("-", 0x33, "_", 0x06, 0x08),
    ("]", 0x28, "]", 0x05, 0x01),
]

# The editor's command keys (vedse_terminal.c).
COMMAND_KEYS = {
    "esc": (0x00, 0x1B),
    "rollup": (0x36, 0),
    "rolldown": (0x37, 0),
    "up": (0x3A, 0),
    "down": (0x3D, 0),
    "left": (0x3B, 0),
    "right": (0x3C, 0),
    "cr": (0x1C, 0x0D),
    "q": (0x10, ord("q")),
    "ins": (0x38, 0),
    "del": (0x39, 0),
    "f1": (0x62, 0),
    "f2": (0x63, 0),
    "f3": (0x64, 0),
    "f4": (0x65, 0),
    "f6": (0x67, 0),
    "f7": (0x68, 0),
    "f8": (0x69, 0),
    "f9": (0x6A, 0),
    "f10": (0x6B, 0),
    "help": (0x3F, 0),
}


def lookup_key(name: str):
    """Returns (scan, chr, group, bit, music) for a key name."""
    for code, scan, chr_, group, bit in MUSIC_KEYS:
        if name == code or name == chr_:
            return (scan, ord(chr_), group, bit, True)
    if name in COMMAND_KEYS:
        scan, chr_ = COMMAND_KEYS[name]
        return (scan, chr_, 0, 0, False)
    if len(name) == 1 and name.isdigit():
        return (0xFF, ord(name), 0, 0, False)
    raise EmulationError(f"unknown key {name!r}")


# -- Script ---------------------------------------------------------------


class EmulationError(Exception):
    pass


@dataclass
class Script:
    board: str = "26K"
    chip: str = "YM2203"
    reads: bool = False
    files: list[str] = field(default_factory=list)
    main: str | None = None
    events: list[tuple[str, str]] = field(default_factory=list)


def parse_script(path: Path) -> Script:
    script = Script()
    seen_action = False
    for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        if not line.strip():
            continue
        if line.startswith(";"):
            if seen_action:
                continue
            header, sep, value = line[1:].partition(":")
            if not sep:
                continue
            key = header.strip().lower()
            value = value.strip()
            if key == "board":
                script.board = value
            elif key == "chip":
                script.chip = value
            elif key == "reads":
                script.reads = value.lower() == "on"
            elif key == "files":
                script.files = value.split()
            else:
                raise EmulationError(f"{path}:{number}: unknown header {key!r}")
            continue
        seen_action = True
        verb, _, rest = line.strip().partition(" ")
        rest = rest.strip()
        if verb == "main":
            if script.main is not None:
                raise EmulationError(f"{path}:{number}: more than one main action")
            script.main = rest
        elif verb in ("key-press", "key-release"):
            lookup_key(rest)
            script.events.append((verb, rest))
        else:
            raise EmulationError(f"{path}:{number}: unknown action {verb!r}")
    if script.main is None:
        raise EmulationError(f"{path}: no main action")
    return script


# -- Board ----------------------------------------------------------------


class Board:
    """The fake FM board: enough of the OPN for VEDSE's install probe."""

    def __init__(self, kind: str, chip: str):
        if kind not in ("26K", "86B", "none"):
            raise EmulationError(f"unsupported board {kind!r}")
        if chip not in ("YM2203", "YM2608"):
            raise EmulationError(f"unsupported chip {chip!r}")
        if (kind, chip) in (("26K", "YM2608"), ("86B", "YM2203")):
            raise EmulationError(f"board {kind} is not a {chip} board")
        self.kind = kind
        if kind == "26K":
            self.base = 0x088
            self.opna = False
        elif kind == "86B":
            self.base = 0x188
            self.opna = True
        else:
            self.base = None
            self.opna = False
        self.addr1 = 0xFF
        self.latch1 = 0xFF
        self.latch2 = 0xFF
        self.opna_on = False

    def pair(self, port: int) -> int | None:
        for base in (0x088, 0x188, 0x288, 0x388):
            if base <= port < base + 8 and (port - base) % 2 == 0:
                return base
        return None

    def inb(self, port: int) -> int:
        base = self.pair(port)
        if base is not None:
            if base != self.base:
                return 0xFF
            if port == base:
                return 0x00
            if port == base + 2:
                # The OPNA answers register FFh with 1; an absent or YM2203
                # chip echoes the probe.
                if self.opna and self.addr1 == 0xFF:
                    return 0x01
                return self.latch1
            if port == base + 4:
                return 0x00 if self.opna_on else 0xFF
            if port == base + 6:
                return self.latch2
            return 0xFF
        if port == 0xA460:
            return 0x00 if self.opna else 0xFF
        raise EmulationError(f"unmodelled port read {port:#06x}")

    def outb(self, port: int, value: int) -> None:
        base = self.pair(port)
        if base is not None:
            if base != self.base:
                return
            if port == base:
                self.addr1 = value
            elif port == base + 2:
                self.latch1 = value
            elif port == base + 6:
                self.latch2 = value
            return
        if port == 0xA460:
            self.opna_on = (value & 1) != 0
            return
        raise EmulationError(f"unmodelled port write {port:#06x} = {value:#04x}")


# -- Machine --------------------------------------------------------------


class Machine:
    """The DOS environment, the MZ load image, and the fake board."""

    def __init__(self, image: bytes, script: Script, cases_dir: Path):
        self.script = script
        self.cases_dir = cases_dir
        self.board = Board(script.board, script.chip)
        self.record = bytearray()
        self.exit_code: int | None = None
        self.budget = 200_000_000
        self.chunk = 200_000
        self.reads = script.reads

        # The keyboard model: the script's key events, applied one per keyboard
        # call, exactly as trace.c does.
        self.events = script.events
        self.event_next = 0
        self.queue: list[tuple[int, int]] = []
        self.bitmap = [0] * 16

        # A run of consecutive DOS AH=09 calls is one `print` event.
        self.print_open = False
        self.print_pending = bytearray()

        # The emulated filesystem: the seeded fixtures and the files the editor
        # writes. Handles are 3, 4, ...
        self.files: dict[str, bytearray] = {}
        self.handles: dict[int, dict] = {}
        self.next_handle = 3

        self.image = image
        self._load_image()
        self._seed_files()

        self.mu = Uc(UC_ARCH_X86, UC_MODE_16)
        self.mu.mem_map(0, MEM_SIZE)
        self._map_image()
        self.mu.hook_add(UC_HOOK_INTR, self._on_interrupt)
        self.mu.hook_add(UC_HOOK_INSN, self._on_out, None, 1, 0, UC_X86_INS_OUT)
        self.mu.hook_add(UC_HOOK_INSN, self._on_in, None, 1, 0, UC_X86_INS_IN)

    # -- Loading ---------------------------------------------------------

    def _load_image(self) -> None:
        data = self.image
        if data[:2] != b"MZ":
            raise EmulationError("not an MZ executable")
        (e_cblp, e_cp, e_crlc, e_cparhdr, _, _, e_ss, e_sp, _, e_ip, e_cs,
         e_lfarlc) = struct.unpack_from("<HHHHHHHHHHHH", data, 2)
        self.load_seg = PSP_SEG + 0x10
        header = e_cparhdr * 16
        image_size = (e_cp - 1) * 512 + e_cblp - header
        self.image_data = data[header:header + image_size]
        self.relocations = [struct.unpack_from("<HH", data, e_lfarlc + i * 4)
                            for i in range(e_crlc)]
        self.entry = (self.load_seg + e_cs, e_ip)
        self.stack = (self.load_seg + e_ss, e_sp)

    def _map_image(self) -> None:
        self.mu.mem_write(self.load_seg * 16, self.image_data)
        for offset, segment in self.relocations:
            address = self.load_seg * 16 + segment * 16 + offset
            value = struct.unpack("<H", self.mu.mem_read(address, 2))[0]
            self.mu.mem_write(address, struct.pack("<H", (value + self.load_seg) & 0xFFFF))

    def _seed_files(self) -> None:
        for path in self.script.files:
            source = self.cases_dir / path
            if not source.is_file():
                raise EmulationError(f"fixture {source} not found")
            self.files[Path(path).name] = bytearray(source.read_bytes())

    # -- Execution -------------------------------------------------------

    def run(self) -> int:
        psp = PSP_SEG * 16
        self.mu.mem_write(psp + 2, struct.pack("<H", 0x9FFF))
        # DOS's command tail is the length byte plus, when there are arguments,
        # a leading space; VEDSE tests the length byte for the usage path.
        args = self.script.main or ""
        tail = (" " + args).encode("cp932")[:255] if args else b""
        self.mu.mem_write(psp + 0x80, bytes([len(tail)]) + tail + b"\r")

        cs, ip = self.entry
        self.mu.reg_write(UC_X86_REG_CS, cs)
        self.mu.reg_write(UC_X86_REG_IP, ip)
        ss, sp = self.stack
        self.mu.reg_write(UC_X86_REG_SS, ss)
        self.mu.reg_write(UC_X86_REG_SP, sp)
        self.mu.reg_write(UC_X86_REG_DS, PSP_SEG)
        self.mu.reg_write(UC_X86_REG_ES, PSP_SEG)

        pc = (cs << 4) + ip
        while self.exit_code is None:
            if self.budget <= 0:
                raise EmulationError("the editor did not exit within the instruction budget")
            self.budget -= self.chunk
            try:
                self.mu.emu_start(pc, 0, count=self.chunk)
            except UcError as err:
                cs = self.mu.reg_read(UC_X86_REG_CS)
                ip = self.mu.reg_read(UC_X86_REG_IP)
                raise EmulationError(f"{err} at {cs:04x}:{ip:04x}") from err
            if self.exit_code is not None:
                break
            pc = (self.mu.reg_read(UC_X86_REG_CS) << 4) + self.mu.reg_read(UC_X86_REG_IP)
        self.flush_print()
        return self.exit_code

    # -- Console ---------------------------------------------------------

    def flush_print(self) -> None:
        if not self.print_open:
            return
        self.record += b"print \"" + escape(decode_pc98(bytes(self.print_pending)), '"')
        self.record += b"\"\n"
        self.print_open = False
        self.print_pending = bytearray()

    def log_print(self, data: bytes) -> None:
        if not self.print_open:
            self.print_open = True
        # The editor's fixed-width fields (vname) are printed with their NUL
        # padding, but the translated sys->print interface is NUL-terminated
        # and cannot carry it; drop it here so the two hosts agree.
        self.print_pending += data.replace(b"\x00", b"")

    def log_putc(self, value: int) -> None:
        self.flush_print()
        self.record += b"putc '" + escape(decode_pc98(bytes([value])), "'") + b"'\n"

    # -- Files -----------------------------------------------------------

    def log_file(self, name: str, data: bytes) -> None:
        self.flush_print()
        if name.upper().endswith(".MML"):
            self.record += b"mml " + name.encode("ascii") + b" \"" + escape(
                decode_pc98(data), '"') + b"\"\n"
            return
        keep = len(data)
        while keep > 0 and data[keep - 1] == 0:
            keep -= 1
        line = b"ff " + name.encode("ascii")
        for byte in data[:keep]:
            line += b" %02x" % byte
        if len(data) - keep:
            line += b" %d zero bytes" % (len(data) - keep)
        self.record += line + b"\n"

    # -- Keyboard --------------------------------------------------------

    def events_left(self) -> bool:
        return self.event_next < len(self.events)

    def enact(self) -> None:
        verb, name = self.events[self.event_next]
        self.event_next += 1
        scan, chr_, group, bit, music = lookup_key(name)
        if verb == "key-release":
            if music:
                self.bitmap[group] &= ~bit & 0xFF
            return
        if music:
            self.bitmap[group] |= bit
        if len(self.queue) == 16:
            raise EmulationError("keyboard buffer overflow")
        self.queue.append((scan, chr_))

    def pump_releases(self) -> None:
        while self.events_left() and self.events[self.event_next][0] == "key-release":
            self.enact()

    def pump_key(self) -> tuple[int, int]:
        self.pump_releases()
        while not self.queue and self.events_left():
            self.enact()
        if not self.queue:
            raise EmulationError("the editor asked for a key, but the script has no more input")
        return self.queue.pop(0)

    def peek_key(self) -> tuple[int, int]:
        self.pump_releases()
        while not self.queue and self.events_left():
            self.enact()
        if not self.queue:
            raise EmulationError("the editor asked for a key, but the script has no more input")
        return self.queue[0]

    # -- Interrupts ------------------------------------------------------

    def _reg(self, register: int, shift: int = 0) -> int:
        return (self.mu.reg_read(register) >> shift) & 0xFF

    def _set_cf(self, value: bool) -> None:
        flags = self.mu.reg_read(UC_X86_REG_EFLAGS)
        flags = flags | CF if value else flags & ~CF
        self.mu.reg_write(UC_X86_REG_EFLAGS, flags)

    def _pointer(self) -> int:
        return (self.mu.reg_read(UC_X86_REG_DS) << 4) + self.mu.reg_read(UC_X86_REG_DX)

    def _cstring(self, address: int) -> str:
        data = bytearray()
        while True:
            byte = self.mu.mem_read(address + len(data), 1)[0]
            if byte == 0:
                break
            data.append(byte)
        return data.decode("latin1")

    def _on_interrupt(self, mu, intno, user_data) -> None:
        if intno == 0x21:
            self._int21()
        elif intno == 0x18:
            self._int18()
        elif intno == 0x20:
            self._exit(0)
        else:
            raise EmulationError(f"unexpected interrupt {intno:#04x}")

    def _int21(self) -> None:
        ah = self._reg(UC_X86_REG_AX, 8)
        dx = self.mu.reg_read(UC_X86_REG_DX)
        bx = self.mu.reg_read(UC_X86_REG_BX)
        cx = self.mu.reg_read(UC_X86_REG_CX)
        if ah == 0x09:
            address = self._pointer()
            data = bytearray()
            for offset in range(0x10000):
                byte = self.mu.mem_read(address + offset, 1)[0]
                if byte == 0x24:
                    break
                data.append(byte)
            self.log_print(bytes(data))
        elif ah == 0x02:
            self.log_putc(dx & 0xFF)
        elif ah == 0x3C:
            name = self._cstring(self._pointer())
            self.files[name] = bytearray()
            handle = self._new_handle(name, writing=True)
            self.mu.reg_write(UC_X86_REG_AX, handle)
            self._set_cf(False)
        elif ah == 0x3D:
            name = self._cstring(self._pointer())
            if name not in self.files:
                self.mu.reg_write(UC_X86_REG_AX, 2)
                self._set_cf(True)
            else:
                handle = self._new_handle(name, writing=False)
                self.mu.reg_write(UC_X86_REG_AX, handle)
                self._set_cf(False)
        elif ah == 0x3E:
            self._close_handle(bx)
            self.mu.reg_write(UC_X86_REG_AX, 0)
            self._set_cf(False)
        elif ah == 0x3F:
            handle = self.handles[bx]
            data = self.files[handle["name"]]
            count = min(cx, len(data) - handle["pos"])
            self.mu.mem_write(self._pointer(), bytes(data[handle["pos"]:handle["pos"] + count]))
            handle["pos"] += count
            self.mu.reg_write(UC_X86_REG_AX, count)
            self._set_cf(False)
        elif ah == 0x40:
            handle = self.handles[bx]
            data = bytes(self.mu.mem_read(self._pointer(), cx))
            target = self.files[handle["name"]]
            target[handle["pos"]:handle["pos"] + cx] = data
            handle["pos"] += cx
            self.mu.reg_write(UC_X86_REG_AX, cx)
            self._set_cf(False)
        elif ah == 0x0A:
            self._line_input(self._pointer())
        elif ah == 0x4C:
            self._exit(self._reg(UC_X86_REG_AX))
        else:
            raise EmulationError(f"unimplemented DOS call AH={ah:#04x}")

    def _int18(self) -> None:
        ah = self._reg(UC_X86_REG_AX, 8)
        if ah == 0x01:
            scan, chr_ = self.peek_key()
            self._set_bh(1)
            self.mu.reg_write(UC_X86_REG_AX, (scan << 8) | chr_)
        elif ah == 0x00:
            scan, chr_ = self.pump_key()
            self.mu.reg_write(UC_X86_REG_AX, (scan << 8) | chr_)
        elif ah == 0x04:
            group = self._reg(UC_X86_REG_AX)
            self.pump_releases()
            if group < 16 and self.bitmap[group] != 0 and not self.events_left():
                raise EmulationError("a key is still held, but the script has no more input")
            value = self.bitmap[group] if group < 16 else 0
            self.mu.reg_write(UC_X86_REG_AX, (value << 8) | (self.mu.reg_read(UC_X86_REG_AX) & 0xFF))
        elif ah == 0x05:
            self.pump_releases()
            if self.queue:
                self.queue.pop(0)
                self._set_bh(1)
            else:
                self._set_bh(0)
        else:
            raise EmulationError(f"unimplemented keyboard BIOS call AH={ah:#04x}")

    def _set_bh(self, value: int) -> None:
        bx = self.mu.reg_read(UC_X86_REG_BX)
        self.mu.reg_write(UC_X86_REG_BX, (bx & 0x00FF) | (value << 8))

    def _line_input(self, address: int) -> None:
        maximum = self.mu.mem_read(address, 1)[0]
        if maximum != 0:
            maximum -= 1
        n = 0
        while n < maximum:
            _, chr_ = self.pump_key()
            if chr_ in (0x0D, 0x0A):
                break
            if chr_ == 0:
                continue
            self.mu.mem_write(address + 2 + n, bytes([chr_]))
            n += 1
            self.log_putc(chr_)
        self.mu.mem_write(address + 1, bytes([n]))
        self.mu.mem_write(address + 2 + n, b"\r")
        self.log_putc(0x0D)
        self.log_putc(0x0A)

    def _new_handle(self, name: str, writing: bool) -> int:
        handle = self.next_handle
        self.next_handle += 1
        self.handles[handle] = {"name": name, "pos": 0, "writing": writing}
        return handle

    def _close_handle(self, handle: int) -> None:
        entry = self.handles.pop(handle)
        if entry["writing"]:
            self.log_file(entry["name"], bytes(self.files[entry["name"]]))

    def _exit(self, code: int) -> None:
        self.exit_code = code
        self.mu.emu_stop()

    # -- Port I/O --------------------------------------------------------

    def _on_out(self, mu, port, size, value, user_data) -> None:
        # 5Fh is the editor's settle-delay port: host-owned and written in
        # loops, so it is neither recorded nor modelled.
        if port == 0x5F:
            return
        self.flush_print()
        self.record += b"outb %x %x\n" % (port, value)
        self.board.outb(port, value)

    def _on_in(self, mu, port, size, user_data) -> int:
        value = self.board.inb(port)
        if self.reads:
            self.flush_print()
            self.record += b"inb %x\n" % port
        return value


def repro(vedse_dir: Path, cases_dir: Path, name: str) -> None:
    script = parse_script(cases_dir / f"{name}.RUN")
    exe = vedse_dir / "VEDSE.EXE"
    if not exe.is_file():
        raise EmulationError(f"{exe} not found")
    machine = Machine(exe.read_bytes(), script, cases_dir)
    code = machine.run()
    machine.record += b"ret exit %02x\n" % code
    (cases_dir / f"{name}.LOG").write_bytes(bytes(machine.record))


def main(argv: list[str]) -> int:
    flags = [arg for arg in argv[1:] if arg.startswith("--")]
    args = [arg for arg in argv[1:] if not arg.startswith("--")]
    all_cases = "--all" in flags
    if flags and not all_cases:
        print(f"unknown option {flags[0]}", file=sys.stderr)
        return 1
    expected = 2 if all_cases else 3
    if len(args) != expected:
        print("usage: repro.py VEDSE-DIR CASES-DIR [--all | NAME[.RUN]]", file=sys.stderr)
        return 1
    vedse_dir, cases_dir = (Path(arg) for arg in args[:2])
    if all_cases:
        names = sorted(path.stem for path in cases_dir.glob("*.RUN"))
    else:
        names = [Path(args[2]).stem]
    for name in names:
        try:
            repro(vedse_dir, cases_dir, name)
        except (EmulationError, OSError, UnicodeDecodeError) as err:
            print(f"{name}: {err}", file=sys.stderr)
            return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
