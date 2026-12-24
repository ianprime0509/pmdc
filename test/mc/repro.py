#!/usr/bin/env -S uv run
"""Creates/updates MC expected output files using Unicorn.

Runs the original MC.EXE (or the MCH.EXE/EFC.EXE named by the case's
`; Command:` header) under an emulated DOS environment. Only the DOS services
these commands use are implemented: console output, handle-based file I/O, and
process termination.

Usage: uv run repro.py ../../original/mc48s cases cases/INPUT.MML
"""

import io
import struct
import sys
import tempfile
from dataclasses import dataclass, field
from pathlib import Path
from typing import BinaryIO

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
    UC_X86_REG_CH,
    UC_X86_REG_CL,
    UC_X86_REG_CS,
    UC_X86_REG_CX,
    UC_X86_REG_DL,
    UC_X86_REG_DS,
    UC_X86_REG_DX,
    UC_X86_REG_EFLAGS,
    UC_X86_REG_ES,
    UC_X86_REG_IP,
    UC_X86_REG_SP,
    UC_X86_REG_SS,
)

MEM_SIZE = 0x110000
PSP_SEG = 0x1000
LOAD_SEG = PSP_SEG + 0x10
ENV_SEG = 0x0F00
CF = 1 << 0

# Fake resident PMD layout. The handler only needs a "PMD" signature at
# +2 for the compiler's residency check; INT 60h itself is dispatched in
# Python. The data buffers mirror the trace host.
PMD_SEG = 0x8000
PMD_HANDLER_OFFSET = 0x0100
PMD_MUSNAME_OFFSET = 0x0200
PMD_PCMWORK_OFFSET = 0x0300
PMD_OPENWORK_OFFSET = 0x0800
PMD_WORKTBL_OFFSET = 0x0900
PMD_PART_OFFSET = 0x0A00
MUSDAT_SEG = 0x9000
TONDAT_SEG = 0xA000
TONDAT_SIZE = 32 * 256

# The fake external drivers. Their entry points only need the residency
# signature at +2 (PCMLOAD.INC:188-201, :869-905); the INT hooks do the work.
DRIVER_SEG = 0xF000
PPSDRV_ENTRY = 0x0100
PPZ8_ENTRY = 0x0200
P86DRV_ENTRY = 0x0300
PPS_DATA_SEG = 0xB000
PPS_DATA_SIZE = 0x8000

BOARD_IDS = {
    "pmd": 0,
    "pmdb2": 1,
    "pmd86": 2,
    "pmdppz": 4,
    "pmdppze": 5,
}


class EmulationError(Exception):
    pass


class DosMachine:
    """A minimal real-mode DOS environment for one EXE."""

    def __init__(
        self,
        exe: bytes,
        cwd: Path,
        console: BinaryIO,
        pmd_resident: bool = False,
        pmd_log: io.StringIO | None = None,
        drivers: frozenset[str] = frozenset(),
        board: str = "pmdb2",
    ):
        self.cwd = cwd
        self.console = console
        self.pmd_resident = pmd_resident
        self.pmd_log = pmd_log
        self.drivers = drivers
        self.board = board
        self.handles: dict[int, tuple[BinaryIO, bool, bool]] = {}
        self.next_handle = 5
        self.exit_code: int | None = None
        self.port46 = 0x18C
        self.port47 = 0x18E
        self.mmask_port = 0x02
        self.mmask_value = 0
        self.port_addr = 0
        self.adpcm_regs = bytearray(0x20)
        self.adpcm_mem = bytearray(0x10000)
        self.adpcm_addr = 0
        self.adpcm_dummy = 0
        self.adpcm_external = False
        self.adpcm_record = False
        self.mu = Uc(UC_ARCH_X86, UC_MODE_16)
        self.mu.mem_map(0, MEM_SIZE)
        self.mu.hook_add(UC_HOOK_INTR, self._on_interrupt)
        self.mu.hook_add(UC_HOOK_INSN, self._on_out, None, 1, 0, UC_X86_INS_OUT)
        self.mu.hook_add(UC_HOOK_INSN, self._on_in, None, 1, 0, UC_X86_INS_IN)
        self._load_exe(exe)
        if pmd_resident:
            self._install_pmd_resident()
        self._install_drivers()

    def _install_pmd_resident(self) -> None:
        handler = PMD_SEG * 16 + PMD_HANDLER_OFFSET
        self.mu.mem_write(handler + 2, b"PMD")
        self.mu.mem_write(
            0x60 * 4, struct.pack("<HH", PMD_HANDLER_OFFSET, PMD_SEG)
        )
        pattern = bytes(range(256)) * (TONDAT_SIZE // 256)
        self.mu.mem_write(TONDAT_SEG * 16, pattern)
        # The ADPCM work area starts with pcmends = 26h and no voices.
        self.mu.mem_write(
            PMD_SEG * 16 + PMD_PCMWORK_OFFSET, struct.pack("<H", 0x26)
        )
        # open_work fields PCMLOAD.INC reads.
        base = PMD_SEG * 16 + PMD_OPENWORK_OFFSET
        self.mu.mem_write(base + 10, struct.pack("<H", self.port46))
        self.mu.mem_write(base + 12, struct.pack("<H", self.port47))
        self.mu.mem_write(base + 30, bytes([1]))  # key_check
        self.mu.mem_write(base + 52, bytes([0]))  # pcmflag
        self.mu.mem_write(base + 57, bytes([0]))  # pcm_effec_num
        self.mu.mem_write(base + 88, bytes([0]))  # pcm_gs_flag
        self.mu.mem_write(base + 100, struct.pack("<H", 1))  # wait_clock
        self.mu.mem_write(base + 105, bytes([0]))  # pcm_access
        self.mu.mem_write(base + 108, bytes([0]))  # adpcm_wait
        # part_data_table[-1] is open_work; entry 12 (offset 18h) is the part
        # whose partmask key_check_reset clears.
        table = PMD_SEG * 16 + PMD_WORKTBL_OFFSET
        self.mu.mem_write(table - 2, struct.pack("<H", PMD_OPENWORK_OFFSET))
        for index in range(16):
            self.mu.mem_write(
                table + index * 2, struct.pack("<H", PMD_PART_OFFSET)
            )
        self.mu.mem_write(PMD_SEG * 16 + PMD_PART_OFFSET + 0x3B, bytes([0]))

    def _install_drivers(self) -> None:
        base = DRIVER_SEG * 16
        if "pps" in self.drivers:
            self.mu.mem_write(base + PPSDRV_ENTRY + 2, b"PMP")
            self.mu.mem_write(0x64 * 4, struct.pack("<HH", PPSDRV_ENTRY, DRIVER_SEG))
        if "ppz8" in self.drivers:
            self.mu.mem_write(base + PPZ8_ENTRY + 2, b"PPZ8")
            self.mu.mem_write(0x7F * 4, struct.pack("<HH", PPZ8_ENTRY, DRIVER_SEG))
        if "p86" in self.drivers:
            self.mu.mem_write(base + P86DRV_ENTRY + 2, b"P86")
            self.mu.mem_write(0x65 * 4, struct.pack("<HH", P86DRV_ENTRY, DRIVER_SEG))

    def _load_exe(self, exe: bytes) -> None:
        fields = struct.unpack_from("<14H", exe, 0)
        (
            magic,
            cblp,
            cp,
            reloc_count,
            header_paras,
            min_alloc,
            _max_alloc,
            ss,
            sp,
            _csum,
            ip,
            cs,
            reloc_offset,
            _ovno,
        ) = fields
        if magic != 0x5A4D:
            raise EmulationError("not an MZ executable")

        header_len = header_paras * 16
        image_len = (cp - 1) * 512 + (cblp or 512) - header_len
        image = bytearray(exe[header_len : header_len + image_len])

        for i in range(reloc_count):
            offset, segment = struct.unpack_from(
                "<HH", exe, reloc_offset + i * 4
            )
            at = segment * 16 + offset
            value = struct.unpack_from("<H", image, at)[0]
            struct.pack_into("<H", image, at, (value + LOAD_SEG) & 0xFFFF)

        self.mu.mem_write(LOAD_SEG * 16, bytes(image))

        self.mu.reg_write(UC_X86_REG_CS, (LOAD_SEG + cs) & 0xFFFF)
        self.mu.reg_write(UC_X86_REG_IP, ip)
        self.mu.reg_write(UC_X86_REG_SS, (LOAD_SEG + ss) & 0xFFFF)
        self.mu.reg_write(UC_X86_REG_SP, sp)
        self.start = ((LOAD_SEG + cs) << 4) + ip

        image_paras = (image_len + 15) // 16
        top = LOAD_SEG + image_paras + min_alloc
        psp = PSP_SEG * 16
        self.mu.mem_write(psp, b"\xcd\x20")
        self.mu.mem_write(psp + 0x02, struct.pack("<H", top))
        self.mu.mem_write(psp + 0x2C, struct.pack("<H", ENV_SEG))
        # An empty DOS environment: two terminating NULs.
        self.mu.mem_write(ENV_SEG * 16, b"\x00\x00")

        self.mu.reg_write(UC_X86_REG_DS, PSP_SEG)
        self.mu.reg_write(UC_X86_REG_ES, PSP_SEG)

    def run(self, args: str, timeout: float = 60.0) -> int:
        tail = (" " + args).encode("cp932")[:255]
        psp = PSP_SEG * 16
        self.mu.mem_write(psp + 0x80, bytes([len(tail)]) + tail + b"\r")

        try:
            self.mu.emu_start(self.start, 0x100000, timeout=int(timeout * 1e6))
        except UcError as err:
            ip = self.mu.reg_read(UC_X86_REG_IP)
            cs = self.mu.reg_read(UC_X86_REG_CS)
            raise EmulationError(f"{err} at {cs:04x}:{ip:04x}") from err

        if self.exit_code is None:
            raise EmulationError("emulation stopped without exiting")
        return self.exit_code

    # -- DOS API ----------------------------------------------------------

    def _on_interrupt(self, mu, intno, _data):
        if intno == 0x20:
            self._exit(0)
        elif intno == 0x21:
            self._int21()
        elif intno == 0x60:
            self._int60()
        elif intno == 0x64 and "pps" in self.drivers:
            self._call_pps()
        elif intno == 0x7F and "ppz8" in self.drivers:
            self._call_ppz8()
        elif intno == 0x65 and "p86" in self.drivers:
            self._call_p86()
        else:
            raise EmulationError(f"unexpected interrupt {intno:#04x}")
        return True

    def _int60(self) -> None:
        if not self.pmd_resident or self.pmd_log is None:
            raise EmulationError("unexpected INT 60h with PMD not resident")
        ah = (self.mu.reg_read(UC_X86_REG_AX) >> 8) & 0xFF
        if ah == 0x00:
            self.pmd_log.write("mstart\n")
        elif ah == 0x01:
            self.pmd_log.write("mstop\n")
        elif ah == 0x06:
            self.pmd_log.write("musdat\n")
            self.mu.reg_write(UC_X86_REG_DS, MUSDAT_SEG)
            self.mu.reg_write(UC_X86_REG_DX, 0)
        elif ah == 0x07:
            self.pmd_log.write("tondat\n")
            self.mu.reg_write(UC_X86_REG_DS, TONDAT_SEG)
            self.mu.reg_write(UC_X86_REG_DX, 0)
        elif ah == 0x09:
            board = BOARD_IDS[self.board]
            self.pmd_log.write(f"drvchk {board}\n")
            ax = self.mu.reg_read(UC_X86_REG_AX)
            self.mu.reg_write(UC_X86_REG_AX, (ax & 0xFF00) | board)
        elif ah == 0x0E:
            self.pmd_log.write("pcm\n")
            self.mu.reg_write(UC_X86_REG_DS, PMD_SEG)
            self.mu.reg_write(UC_X86_REG_DX, PMD_PCMWORK_OFFSET)
        elif ah == 0x10:
            self.pmd_log.write("workadr\n")
            self.mu.reg_write(UC_X86_REG_DS, PMD_SEG)
            self.mu.reg_write(UC_X86_REG_DX, PMD_WORKTBL_OFFSET)
        elif ah == 0x1C:
            dx = self.mu.reg_read(UC_X86_REG_DX) & 0xFFFF
            self.pmd_log.write(f"ff {dx}\n")
        elif ah == 0x21:
            self.pmd_log.write("musname\n")
            self.mu.reg_write(UC_X86_REG_DS, PMD_SEG)
            self.mu.reg_write(UC_X86_REG_DX, PMD_MUSNAME_OFFSET)
        else:
            raise EmulationError(f"unimplemented INT 60h call AH={ah:#04x}")

    # -- Fake external drivers -------------------------------------------

    def _file_exists(self, name: str) -> bool:
        path = self._resolve(name, create=False)
        return path is not None and path.is_file()

    def _read_pcm_file_status(self, name: str) -> int:
        path = self._resolve(name, create=False)
        if path is None or not path.is_file():
            return 2
        try:
            data = path.read_bytes()
        except OSError:
            return 5
        if len(data) > 0x10000:
            return 3
        if data.startswith(b"PCM86 DATA\n\x00") or data.startswith(
            b"ADPCM DATA for  PMD ver.4.4-  "
        ):
            return 0
        return 4

    def _call_pps(self) -> None:
        ah = (self.mu.reg_read(UC_X86_REG_AX) >> 8) & 0xFF
        if ah != 0x04:
            raise EmulationError(f"unimplemented PPSDRV call AH={ah:#04x}")
        self.pmd_log.write(f"pps mem {PPS_DATA_SIZE}\n")
        self.mu.reg_write(UC_X86_REG_DS, PPS_DATA_SEG)
        self.mu.reg_write(UC_X86_REG_DX, 0)
        self.mu.reg_write(UC_X86_REG_CX, PPS_DATA_SIZE)
        self.mu.reg_write(UC_X86_REG_AX, 0)
        self._set_cf(False)

    def _call_ppz8(self) -> None:
        ah = (self.mu.reg_read(UC_X86_REG_AX) >> 8) & 0xFF
        if ah != 0x03:
            raise EmulationError(f"unimplemented PPZ8 call AH={ah:#04x}")
        fmt = self.mu.reg_read(UC_X86_REG_CH) & 0xFF
        bank = self.mu.reg_read(UC_X86_REG_CL) & 0xFF
        name = self._filename()
        if self._file_exists(name):
            result = 0
            self.mu.reg_write(UC_X86_REG_AX, 0)
            self._set_cf(False)
            log_result = 0
        else:
            # Driver error code 0 is file not found.
            result = 0
            self.mu.reg_write(UC_X86_REG_AX, result)
            self._set_cf(True)
            log_result = 1
        self.pmd_log.write(
            f"ppz8 load {fmt} {bank} {name} {log_result}\n"
        )

    def _call_p86(self) -> None:
        ah = (self.mu.reg_read(UC_X86_REG_AX) >> 8) & 0xFF
        if ah == 0xFE:
            self.pmd_log.write("p86 busy 0\n")
            ax = self.mu.reg_read(UC_X86_REG_AX)
            self.mu.reg_write(UC_X86_REG_AX, ax & 0xFF00)
        elif ah == 0xFF:
            self.pmd_log.write("p86 version 10\n")
            ax = self.mu.reg_read(UC_X86_REG_AX)
            self.mu.reg_write(UC_X86_REG_AX, (ax & 0xFF00) | 0x10)
        elif ah == 0x06:
            name = self._filename()
            status = self._read_pcm_file_status(name)
            self.pmd_log.write(f"p86 read {name} {status}\n")
            ax = self.mu.reg_read(UC_X86_REG_AX)
            self.mu.reg_write(UC_X86_REG_AX, (ax & 0xFF00) | status)
        else:
            raise EmulationError(f"unimplemented P86DRV call AH={ah:#04x}")

    # -- Hardware model --------------------------------------------------

    def _adpcm_address(self) -> int:
        shift = 5 if (self.adpcm_regs[0x01] & 0x03) != 0 else 2
        address = self.adpcm_regs[0x02] | (self.adpcm_regs[0x03] << 8)
        return (address << shift) & 0xFFFF

    def _adpcm_write_register(self, reg: int, value: int) -> None:
        if reg >= 0x20:
            return
        self.adpcm_regs[reg] = value
        if reg == 0x00:
            self.adpcm_external = (value & 0x20) != 0
            self.adpcm_record = (value & 0x40) != 0
            self.adpcm_dummy = 2 if self.adpcm_external and not self.adpcm_record else 0
        elif reg == 0x03:
            self.adpcm_addr = self._adpcm_address()
        elif reg == 0x08:
            if self.adpcm_record and self.adpcm_external:
                if self.adpcm_dummy != 0:
                    self.adpcm_dummy = 0
                    self.adpcm_addr = self._adpcm_address()
                self.adpcm_mem[self.adpcm_addr] = value
                self.adpcm_addr = (self.adpcm_addr + 1) & 0xFFFF

    def _adpcm_read_data(self) -> int:
        if not self.adpcm_external or self.adpcm_record:
            return 0xFF
        if self.adpcm_dummy != 0:
            self.adpcm_dummy -= 1
            self.adpcm_addr = self._adpcm_address()
            return 0
        value = self.adpcm_mem[self.adpcm_addr]
        self.adpcm_addr = (self.adpcm_addr + 1) & 0xFFFF
        return value

    def _on_in(self, mu, port, size, user_data) -> int:
        if port == self.port46:
            return 0x08
        if port == self.port47:
            return self._adpcm_read_data()
        if port == self.mmask_port:
            return self.mmask_value
        return 0x08

    def _on_out(self, mu, port, size, value, user_data) -> None:
        if port == self.port46:
            self.port_addr = value
        elif port == self.port47:
            if self.port_addr < 0x20:
                self._adpcm_write_register(self.port_addr, value)
        elif port == self.mmask_port:
            self.mmask_value = value

    def _int21(self) -> None:
        ah = (self.mu.reg_read(UC_X86_REG_AX) >> 8) & 0xFF
        if ah == 0x09:
            self._print_string()
        elif ah == 0x02:
            self._print_char()
        elif ah == 0x3C:
            self._create_file()
        elif ah == 0x3D:
            self._open_file()
        elif ah == 0x3E:
            self._close_file()
        elif ah == 0x3F:
            self._read_file()
        elif ah == 0x40:
            self._write_file()
        elif ah == 0x4C:
            self._exit(self.mu.reg_read(UC_X86_REG_AX) & 0xFF)
        else:
            raise EmulationError(f"unimplemented DOS call AH={ah:#04x}")

    def _print_string(self) -> None:
        addr = self._address(UC_X86_REG_DS, UC_X86_REG_DX)
        for offset in range(0x10000):
            byte = self.mu.mem_read(addr + offset, 1)[0]
            if byte == ord("$"):
                return
            self.console.write(bytes([byte]))

    def _print_char(self) -> None:
        self.console.write(bytes([self.mu.reg_read(UC_X86_REG_DL) & 0xFF]))

    def _create_file(self) -> None:
        name = self._filename()
        path = self._resolve(name, create=True)
        if path is None:
            self._fail(3)
            return
        try:
            handle = open(path, "wb")
        except OSError:
            self._fail(3)
            return
        self._new_handle(handle, readable=False, writable=True)

    def _open_file(self) -> None:
        name = self._filename()
        mode = self.mu.reg_read(UC_X86_REG_AX) & 0xFF
        access = mode & 0x03
        path = self._resolve(name, create=False)
        if path is None:
            self._fail(2)
            return
        try:
            if access == 0:
                handle = open(path, "rb")
            else:
                handle = open(path, "r+b")
        except FileNotFoundError:
            self._fail(2)
            return
        except OSError:
            self._fail(3)
            return
        self._new_handle(
            handle, readable=access in (0, 2), writable=access in (1, 2)
        )

    def _close_file(self) -> None:
        bid = self.mu.reg_read(UC_X86_REG_BX) & 0xFFFF
        entry = self.handles.pop(bid, None)
        if entry is None:
            self._fail(6)
            return
        entry[0].close()
        self.mu.reg_write(UC_X86_REG_AX, 0)
        self._set_cf(False)

    def _read_file(self) -> None:
        bid = self.mu.reg_read(UC_X86_REG_BX) & 0xFFFF
        entry = self.handles.get(bid)
        if entry is None or not entry[1]:
            self._fail(6)
            return
        count = self.mu.reg_read(UC_X86_REG_CX) & 0xFFFF
        addr = self._address(UC_X86_REG_DS, UC_X86_REG_DX)
        try:
            data = entry[0].read(count)
        except OSError:
            self._fail(5)
            return
        self.mu.mem_write(addr, data)
        self.mu.reg_write(UC_X86_REG_AX, len(data))
        self._set_cf(False)

    def _write_file(self) -> None:
        bid = self.mu.reg_read(UC_X86_REG_BX) & 0xFFFF
        entry = self.handles.get(bid)
        if entry is None or not entry[2]:
            self._fail(6)
            return
        count = self.mu.reg_read(UC_X86_REG_CX) & 0xFFFF
        addr = self._address(UC_X86_REG_DS, UC_X86_REG_DX)
        try:
            written = entry[0].write(self.mu.mem_read(addr, count))
        except OSError:
            self._fail(5)
            return
        self.mu.reg_write(UC_X86_REG_AX, written)
        self._set_cf(False)

    def _exit(self, code: int) -> None:
        self.exit_code = code
        for handle, _, _ in self.handles.values():
            handle.close()
        self.handles.clear()
        self.mu.emu_stop()

    # -- Helpers ----------------------------------------------------------

    def _new_handle(
        self, handle: BinaryIO, readable: bool, writable: bool
    ) -> None:
        bid = self.next_handle
        self.next_handle += 1
        self.handles[bid] = (handle, readable, writable)
        self.mu.reg_write(UC_X86_REG_AX, bid)
        self._set_cf(False)

    def _fail(self, code: int) -> None:
        self.mu.reg_write(UC_X86_REG_AX, code)
        self._set_cf(True)

    def _set_cf(self, value: bool) -> None:
        flags = self.mu.reg_read(UC_X86_REG_EFLAGS)
        flags = flags | CF if value else flags & ~CF
        self.mu.reg_write(UC_X86_REG_EFLAGS, flags)

    def _address(self, seg_reg: int, off_reg: int) -> int:
        segment = self.mu.reg_read(seg_reg) & 0xFFFF
        offset = self.mu.reg_read(off_reg) & 0xFFFF
        return (segment << 4) + offset

    def _filename(self) -> str:
        addr = self._address(UC_X86_REG_DS, UC_X86_REG_DX)
        raw = bytearray()
        for offset in range(256):
            byte = self.mu.mem_read(addr + offset, 1)[0]
            if byte == 0:
                break
            raw.append(byte)
        return raw.decode("cp932", errors="surrogateescape")

    def _resolve(self, name: str, create: bool) -> Path | None:
        name = name.replace("\\", "/")
        if len(name) >= 2 and name[1] == ":":
            name = name[2:]
        parts = [part for part in name.split("/") if part not in ("", ".")]
        if any(part == ".." for part in parts) or not parts:
            return None
        path = self.cwd
        for part in parts[:-1]:
            found = self._find(path, part)
            if found is None or not found.is_dir():
                return None
            path = found
        last = self._find(path, parts[-1])
        if last is not None:
            return last
        return path / parts[-1] if create else None

    def _find(self, parent: Path, name: str) -> Path | None:
        exact = parent / name
        if exact.exists():
            return exact
        try:
            entries = list(parent.iterdir())
        except OSError:
            return None
        for entry in entries:
            if entry.name.lower() == name.lower():
                return entry
        return None


@dataclass
class Headers:
    """The harness headers that precede a test case's MML."""

    outputs: list[str] = field(default_factory=list)
    extra_inputs: list[str] = field(default_factory=list)
    options: str | None = None
    command: str = "mc"
    exit_status: int = 0
    pmd_resident: bool = False
    board: str = "pmdb2"
    drivers: list[str] = field(default_factory=list)


def split_list(text: str) -> list[str]:
    return [item.strip() for item in text.split(",")]


def parse_headers(mml: bytes) -> Headers:
    headers = Headers()
    for line in mml.split(b"\r\n"):
        if not line.startswith(b";"):
            break
        text = line.decode("cp932", errors="surrogateescape")
        if text.startswith("; Output: "):
            headers.outputs = split_list(text[len("; Output: ") :])
        elif text.startswith("; Extra input: "):
            headers.extra_inputs = split_list(
                text[len("; Extra input: ") :]
            )
        elif text.startswith("; Options: "):
            headers.options = text[len("; Options: ") :]
        elif text.startswith("; Command: "):
            headers.command = text[len("; Command: ") :]
        elif text.startswith("; Exit status: "):
            headers.exit_status = int(text[len("; Exit status: ") :].strip())
        elif text.startswith("; PMD: "):
            value = text[len("; PMD: ") :].strip()
            if value == "resident":
                headers.pmd_resident = True
            elif value in BOARD_IDS:
                headers.pmd_resident = True
                headers.board = value
            else:
                raise EmulationError(f"unknown '; PMD: {value}' header")
        elif text.startswith("; Board: "):
            value = text[len("; Board: ") :].strip()
            if value not in BOARD_IDS:
                raise EmulationError(f"unknown board '{value}'")
            headers.board = value
        elif text.startswith("; Drivers: "):
            value = text[len("; Drivers: ") :]
            headers.drivers = value.replace(",", " ").split()
    if any(driver not in {"pps", "ppz8", "p86"} for driver in headers.drivers):
        raise EmulationError("unknown driver in '; Drivers:' header")
    if headers.board not in BOARD_IDS:
        raise EmulationError(f"unknown board '{headers.board}'")
    return headers


def repro(mcdir: Path, casesdir: Path, inputfile: Path) -> None:
    mml = inputfile.read_bytes()
    headers = parse_headers(mml)
    exe = mcdir / f"{headers.command.upper()}.EXE"
    if not exe.is_file():
        raise SystemExit(f"{exe.name} not found in {mcdir}")
    console_name = f"{inputfile.stem}.OUT"
    command_line = headers.options or inputfile.name

    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        data = work / "data"
        data.mkdir()
        (data / inputfile.name).write_bytes(mml)
        for name in headers.extra_inputs:
            # Extra inputs keep only their file name, like the harness does.
            (data / Path(name).name).write_bytes((casesdir / name).read_bytes())

        console = io.BytesIO()
        log = io.StringIO()
        machine = DosMachine(
            exe.read_bytes(),
            data,
            console,
            pmd_resident=headers.pmd_resident,
            pmd_log=log,
            drivers=frozenset(headers.drivers),
            board=headers.board,
        )
        if (status := machine.run(command_line)) != headers.exit_status:
            raise EmulationError(
                f"{exe.name} exited with status {status}, "
                f"expected {headers.exit_status}"
            )

        raw = console.getvalue().replace(b"\r", b"")
        try:
            text = raw.decode("cp932")
        except UnicodeDecodeError as err:
            raise EmulationError(f"cannot decode console output: {err}") from err

        for name in headers.outputs:
            (casesdir / name).write_bytes((data / name).read_bytes())
        (casesdir / console_name).write_bytes(text.encode("utf-8"))
        if headers.pmd_resident or headers.drivers:
            (casesdir / f"{inputfile.stem}.LOG").write_bytes(
                log.getvalue().encode("utf-8")
            )


def main(argv: list[str]) -> int:
    if len(argv) != 4:
        print(
            "usage: repro.py MC-DIR CASES-DIR INPUT.MML",
            file=sys.stderr,
        )
        return 1
    mcdir, casesdir, inputfile = (Path(arg) for arg in argv[1:])
    try:
        repro(mcdir, casesdir, inputfile)
    except EmulationError as err:
        print(f"{err}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))