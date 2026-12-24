#!/usr/bin/env python3
"""Convert the original PMD PC-98 text files to UTF-8.

The originals are Shift-JIS (CP932) with PC-98 extensions: the half-width
(row 11) and full-width (row 12) box-drawing characters of JIS X 0208, which
CP932 leaves undefined. They also use the JIS X 0208 characters that
Windows-31J replaced with compatibility characters. This script restores both
and writes UTF-8 with LF line endings.

Usage:
    convert.py INPUT [OUTPUT]
    convert.py --all ORIGINALS_DIR
"""

import sys
from pathlib import Path

# Rows 11 and 12 are the PC-98 extensions to JIS X 0208 that CP932 leaves
# undefined. Both tables come from "Unicode mapping for JIS C 6226:1978 with
# NEC PC98 extensions" at
# https://harjit.moe/jistables/NEC-C-6226-visual.txt, whose row 11 entries were
# checked against the PC-98 code chart at
# http://www.kiwi-us.com/~ohta/pc88/kanji/j98tbl2.gif. The mapping's U+F87F
# marker for half-width code points is dropped here.

# PC-98 JIS X 0208 row 11 (SJIS 0x8640..0x869E, one char per code point): the
# half-width box-drawing characters and quotation marks. Unicode has no
# half-width box-drawing characters, so each is the full-width character of
# the same shape, except the light vertical, which Unicode has as U+FFE8.
_ROW11 = (
    "\u00a0”„─━￨┃┄┅┆┇┈┉┊┋┌┍┎┏┐┑┒┓└┕┖┗┘┙┚┛"
    "├┝┞┟┠┡┢┣┤┥┦┧┨┩┪┫┬┭┮┯┰┱┲┳┴┵┶┷┸┹┺┻┼"
    "┽┾┿╀╁╂╃╄╅╆╇╈╉╊╋’¨‘“〔〕〈〉《》『』【】‒"
)
assert len(_ROW11) == 94

# PC-98 JIS X 0208 row 12 (SJIS 0x86A2..0x86ED), one char per code point.
# This row is the JIS X 0208 row 8 box-drawing repertoire in full width, so
# the code points run U+2500..U+254B in order.
_ROW12 = (
    "─━│┃┄┅┆┇┈┉┊┋┌┍┎┏┐┑┒┓└┕┖┗┘┙┚┛├┝┞┟"
    "┠┡┢┣┤┥┦┧┨┩┪┫┬┭┮┯┰┱┲┳┴┵┶┷┸┹┺┻┼┽┾┿"
    "╀╁╂╃╄╅╆╇╈╉╊╋"
)
assert len(_ROW12) == 0x86EE - 0x86A2

_OVERRIDES = {
    0x8150: 0x203E,  # ￣ -> ‾  OVERLINE
    0x8160: 0x301C,  # ～ -> 〜  WAVE DASH
    0x8161: 0x2016,  # ∥ -> ‖  DOUBLE VERTICAL LINE
    0x817C: 0x2212,  # － -> −  MINUS SIGN
    0x8191: 0x00A2,  # ￠ -> ¢  CENT SIGN
    0x8192: 0x00A3,  # ￡ -> £  POUND SIGN
    0x81CA: 0x00AC,  # ￢ -> ¬  NOT SIGN
}
# SJIS has no 0x7F trail byte, so the row skips it: cols 1-63 are
# 0x8640..0x867E and cols 64-94 are 0x8680..0x869E.
_OVERRIDES.update({
    0x8640 + i + (i >= 63): ord(ch) for i, ch in enumerate(_ROW11)
})
_OVERRIDES.update({0x86A2 + i: ord(ch) for i, ch in enumerate(_ROW12)})


def convert(data: bytes) -> bytes:
    out = []
    i = 0
    while i < len(data):
        b = data[i]
        if b == 0x0D:
            out.append("\n")
            i += 2 if i + 1 < len(data) and data[i + 1] == 0x0A else 1
        elif b == 0x0A:
            out.append("\n")
            i += 1
        elif 0x81 <= b <= 0x9F or 0xE0 <= b <= 0xFC:
            if i + 1 == len(data):
                raise ValueError(f"truncated multibyte sequence at offset {i}")
            pair = (b << 8) | data[i + 1]
            cp = _OVERRIDES.get(pair)
            if cp is None:
                try:
                    cp = ord(data[i:i + 2].decode("cp932"))
                except UnicodeDecodeError:
                    raise ValueError(
                        f"invalid Shift-JIS sequence {pair:04X} at offset {i}"
                    ) from None
            out.append(chr(cp))
            i += 2
        elif b >= 0x80:
            out.append(data[i:i + 1].decode("cp932"))
            i += 1
        else:
            out.append(chr(b))
            i += 1
    return "".join(out).encode("utf-8")


def main(argv):
    if not 1 <= len(argv) <= 2:
        print(__doc__.strip(), file=sys.stderr)
        return 2
    data = sys.stdin.buffer.read() if argv[0] == "-" else Path(argv[0]).read_bytes()
    result = convert(data)
    if len(argv) == 2 and argv[1] != "-":
        Path(argv[1]).write_bytes(result)
    else:
        sys.stdout.buffer.write(result)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
