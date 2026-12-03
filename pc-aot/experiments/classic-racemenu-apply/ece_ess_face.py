"""Read the player base FaceMorphs in a Skyrim LE 1.9.32 ESS, without modifying it.

The command emits comparisons only. It never prints save, plugin or character
names, morph values, file offsets or screenshots. This is an offline check,
not a save repairer or proof that two saves belong to the same character.
"""
# SPDX-License-Identifier: GPL-3.0-only
import argparse
from dataclasses import dataclass, field
from decimal import Decimal
import json
import math
import os
from pathlib import Path
import re
import stat
import struct
import zlib

MAX_SAVE = 128 * 1024 * 1024
MAX_NPC = 4 * 1024 * 1024
MAX_CHANGES = 1_000_000
MAX_REFS = 4_000_000
KNOWN_FLAGS = sum(1 << i for i in (0, 1, 3, 4, 5, 6, 9, 10, 11, 12, 13, 24, 25))


class Invalid(ValueError):
    """A format, resource, read or scope boundary failed."""


class Cursor:
    def __init__(self, b):
        self.b = memoryview(b)
        self.at = 0

    def take(self, n):
        if n < 0 or n > len(self.b) - self.at:
            raise Invalid("truncated or inconsistent length")
        i = self.at
        self.at += n
        return self.b[i:self.at]

    def n(self, width):
        return int.from_bytes(self.take(width), "little")

    def field(self):
        return self.take(self.n(2))

    def counted(self, width):
        start = self.n(1)
        tag = start & 3
        if tag == 3:
            raise Invalid("unsupported variable count")
        count = (start | self.n(tag) << 8) >> 2
        self.take(count * width)

    def done(self):
        if self.at != len(self.b):
            raise Invalid("unrecognized trailing data")


@dataclass(frozen=True)
class Face:
    status: str
    morph: tuple = field(default=(), repr=False)
    preset: tuple = field(default=(), repr=False)
    wire: bytes = field(default=b"", repr=False, compare=False)


def _face(flags, payload):
    if flags & ~KNOWN_FLAGS:
        raise Invalid("unsupported player change flags")
    c = Cursor(payload)
    if flags & 1:
        c.take(6)
    if flags & 2:
        c.take(24)
    if flags & (1 << 6):
        c.counted(4)
    if flags & (1 << 4):
        for _ in range(3):
            c.counted(3)
    if flags & (1 << 3):
        c.take(20)
    if flags & (1 << 5):
        c.field()
    if flags & (1 << 9):
        c.take(52)
    if flags & (1 << 10):
        c.take(3)
    if flags & (1 << 25):
        c.take(6)
    result = Face("face-not-recorded")
    if flags & (1 << 11):
        valid = c.n(1)
        if valid not in (0, 1):
            raise Invalid("unrecognized face marker")
        result = Face("no-face")
        if valid:
            c.take(10)  # hair reference, skin colour and skin reference
            c.counted(3)
            wire_start = c.at
            valid = c.n(1)
            if valid not in (0, 1):
                raise Invalid("unrecognized morph marker")
            result = Face("no-shape")
            if valid:
                if c.n(4) != 19:
                    raise Invalid("unsupported morph count")
                raw = c.take(19 * 4)
                if not all(map(math.isfinite, struct.unpack("<19f", raw))):
                    raise Invalid("non-finite morph")
                if c.n(4) != 4:
                    raise Invalid("unsupported preset count")
                presets = struct.unpack("<4I", c.take(16))
                result = Face("present", struct.unpack("<19I", raw), presets, bytes(c.b[wire_start:c.at]))
    if flags & (1 << 24):
        c.take(1)
    for i in (12, 13):
        if flags & (1 << i):
            c.take(3)
    c.done()
    return result


def _inflate(raw, expected):
    if len(raw) > MAX_NPC or expected > MAX_NPC:
        raise Invalid("player record exceeds limit")
    if expected == 0:
        return raw
    try:
        dec = zlib.decompressobj()
        b = dec.decompress(raw, expected + 1)
    except zlib.error:
        raise Invalid("invalid compressed record") from None
    if len(b) != expected or not dec.eof or dec.unconsumed_tail or dec.unused_data:
        raise Invalid("compressed length or stream mismatch")
    return b


def inspect(data):
    if len(data) > MAX_SAVE:
        raise Invalid("save exceeds limit")
    c = Cursor(data)
    if c.take(13) != b"TESV_SAVEGAME":
        raise Invalid("not a classic Skyrim save")
    length = c.n(4)
    if length > 4096:
        raise Invalid("unsupported header length")
    h = Cursor(c.take(length))
    if h.n(4) != 9:
        raise Invalid("requires the classic version 9 save format")
    h.take(4)
    h.field()
    h.take(4)
    for _ in range(3):
        h.field()
    h.take(18)
    w, height = h.n(4), h.n(4)
    h.done()
    if max(w, height) > 4096:
        raise Invalid("unsupported thumbnail")
    c.take(w * height * 3)
    if c.n(1) != 74:
        raise Invalid("requires form version 74")
    plugins = Cursor(c.take(c.n(4)))
    count = plugins.n(1)
    if not count or bytes(plugins.field()).lower() != b"skyrim.esm":
        raise Invalid("missing base master")
    for _ in range(count - 1):
        plugins.field()
    plugins.done()
    ids, tail, g1, g2, start, end, _, _, _, nchanges = struct.unpack("<10I", c.take(40))
    c.take(60)
    if not (c.at <= g1 <= g2 <= start <= end <= ids <= tail <= len(data)):
        raise Invalid("invalid save table offsets")
    if nchanges > min(MAX_CHANGES, (end - start) // 11):
        raise Invalid("invalid change count")
    refs = Cursor(c.b[ids:tail])
    nrefs = refs.n(4)
    if nrefs > MAX_REFS:
        raise Invalid("form index exceeds limit")
    entries = refs.take(nrefs * 4)
    changes = Cursor(c.b[start:end])
    player = None
    for _ in range(nchanges):
        number = int.from_bytes(changes.take(3), "big")
        refkind, value = number >> 22, number & 0x3fffff
        flags, kind, version = struct.unpack("<IBB", changes.take(6))
        size_code, typ = kind >> 6, kind & 63
        if size_code == 3:
            raise Invalid("invalid change length encoding")
        width = 1 << size_code
        length, expanded = changes.n(width), changes.n(width)
        payload = changes.take(length)
        if not number or refkind == 3 or (refkind == 0 and not (1 <= value <= nrefs)):
            raise Invalid("invalid change reference")
        if refkind == 0:
            value = struct.unpack_from("<I", entries, (value - 1) * 4)[0]
        if refkind == 2 or value != 7:
            continue
        if typ != 9 or version != 74 or player is not None:
            raise Invalid("ambiguous or unsupported player base")
        player = _face(flags, _inflate(payload, expanded))
    changes.done()
    return player or Face("player-not-recorded")


def _read_selected(path, limit):
    """Read one explicitly named regular file. Do not follow the leaf symlink."""
    try:
        p = Path(path)
        if p.is_symlink() or getattr(p, "is_junction", lambda: False)():
            raise Invalid("file is a link")
        flags = os.O_RDONLY | getattr(os, "O_BINARY", 0) | getattr(os, "O_NOFOLLOW", 0) | getattr(os, "O_NONBLOCK", 0)
        with os.fdopen(os.open(p, flags), "rb") as f:
            a = os.fstat(f.fileno())
            if not stat.S_ISREG(a.st_mode) or a.st_size > limit:
                raise Invalid("invalid file or excessive size")
            data = f.read(a.st_size + 1)
            b = os.fstat(f.fileno())
            if len(data) != a.st_size or (a.st_size, a.st_mtime_ns, a.st_ctime_ns) != (b.st_size, b.st_mtime_ns, b.st_ctime_ns):
                raise Invalid("file changed during inspection")
    except OSError:
        raise Invalid("file unavailable") from None
    return data


def read_save(path):
    return inspect(_read_selected(path, MAX_SAVE))


SLOT_LIMIT = 1024 * 1024
_SLOT_ROW = re.compile(rb"([+-]?)([0-9]+)[ \t]*,[ \t]*([+-]?[0-9]+(?:\.[0-9]+)?)")


def preset_height(data):
    """Use the ECE 1.59 default human preset's ID 12. Return no other data."""
    if not data or len(data) > SLOT_LIMIT or b"\0" in data:
        raise Invalid("invalid preset length or content")
    header = pairs = version2 = False
    found = None
    for raw in data.removeprefix(b"\xef\xbb\xbf").split(b"\n"):
        if len(raw) > 1024:
            raise Invalid("preset line exceeds limit")
        row = raw.lstrip(b" \t").rstrip(b" \t\r")
        if not row:
            continue
        if not header:
            if row != b"# CharacterMakingExtender face data":
                raise Invalid("invalid preset header")
            header = True
            continue
        if row.startswith(b"#"):
            if row.startswith(b"# version:"):
                if row != b"# version: 2.0":
                    raise Invalid("unsupported preset version")
                version2 = True
            elif row == b"# 'uniqueID, value' pair":
                if pairs:
                    raise Invalid("duplicate preset section")
                pairs = True
            continue
        m = _SLOT_ROW.fullmatch(row)
        if not pairs or not m or len(m[3]) > 64 or int(m[2]) > 0xffffffff:
            raise Invalid("invalid preset row")
        if m[1] == b"-" or int(m[2]) != 12:
            continue
        if found is not None or len(m[3].partition(b".")[2]) > 6:
            raise Invalid("ambiguous or unsupported Nose Height")
        v = Decimal(m[3].decode("ascii"))
        if abs(v) > 1_000_000:
            raise Invalid("invalid preset Nose Height")
        if not version2:
            v *= Decimal("1.5")
        # Decimal preserves the sign of zero. The original writes a binary32.
        found = float(min(Decimal(1), max(Decimal(-1), v)))
    if found is None:
        raise Invalid("no Nose Height in preset")
    return found


def compare(before, after, expected=None):
    result = {"before": before.status, "after": after.status}
    if expected is not None and (not math.isfinite(expected) or not -1 <= expected <= 1):
        raise Invalid("expected Nose Height must be finite and in [-1,1]")
    if before.status == after.status == "present":
        result["nose_height_changed"] = before.morph[1] != after.morph[1]
        result["other_morphs_changed"] = sum(x != y for i, (x, y) in enumerate(zip(before.morph, after.morph)) if i != 1)
        result["presets_changed"] = sum(x != y for x, y in zip(before.preset, after.preset))
    if expected is not None and after.status == "present":
        result["nose_height_matches"] = struct.pack("<I", after.morph[1]) == struct.pack("<f", expected)
    return result


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("before")
    ap.add_argument("after")
    target = ap.add_mutually_exclusive_group()
    target.add_argument("--expected", type=float, help="optional expected normalized Nose Height")
    target.add_argument("--preset", help="read the expected Nose Height from the actual ECE 1.59 slot")
    args = ap.parse_args()
    try:
        expected = preset_height(_read_selected(args.preset, SLOT_LIMIT)) if args.preset else args.expected
        output = compare(read_save(args.before), read_save(args.after), expected)
    except Invalid as error:
        print(json.dumps({"error": str(error)}))
        return 2
    print(json.dumps(output))
    return 0 if output["before"] == output["after"] == "present" and output.get("nose_height_matches", True) else 1


if __name__ == "__main__":
    raise SystemExit(main())
