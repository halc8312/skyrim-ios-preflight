"""Read or compare player FaceMorphs in Skyrim LE 1.9.32 saves.

--export-slot writes the 18 standard ECE 1.59 human sliders to a new numbered
slot. The six-decimal format can round a binary32 value. The JSON reports how
many fields rounded. The slot omits character names, the nineteenth morph,
the four part presets, hair, race, custom sliders and vertex edits.
--appearance compares recorded hair color, skin and head parts across two
saves with the same plugin order. It reports differences without disclosing
any of the recorded values.

All saves are opened read-only. Reports contain no paths, character names or
coefficients. When comparing two saves choose the same character yourself.
"""
# SPDX-License-Identifier: GPL-3.0-only
import argparse
from dataclasses import dataclass, field
import json
import math
import os
from pathlib import Path
import re
import stat
import struct
import tempfile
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

    def count(self):
        start = self.n(1)
        tag = start & 3
        if tag == 3:
            raise Invalid("unsupported variable count")
        return (start | self.n(tag) << 8) >> 2

    def counted(self, width):
        self.take(self.count() * width)

    def done(self):
        if self.at != len(self.b):
            raise Invalid("unrecognized trailing data")


@dataclass(frozen=True)
class Appearance:
    plugins: tuple[bytes, ...] = field(repr=False)
    hair_color: int | None = field(repr=False)
    skin_tone: int = field(repr=False)
    skin_texture: int | None = field(repr=False)
    head_parts: tuple[int | None, ...] = field(repr=False)


@dataclass(frozen=True)
class Face:
    status: str
    morph: tuple = field(default=(), repr=False)
    preset: tuple = field(default=(), repr=False)
    wire: bytes = field(default=b"", repr=False, compare=False)
    appearance: Appearance | None = field(default=None, repr=False, compare=False)


def _face(flags, payload, *, plugins=(), decode_ref=None):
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
            hair, skin_tone, skin = c.take(3), c.n(4), c.take(3)
            head_parts = c.take(3 * c.count())
            appearance = None
            if decode_ref is not None:
                # The stock writer reads the TESNPC's uint8 head part count
                # before writing the list with the save stream's count codec.
                if len(head_parts) > 3 * 255 or skin_tone > 0xffffff:
                    raise Invalid("unsupported appearance record")
                appearance = Appearance(plugins, decode_ref(hair), skin_tone, decode_ref(skin), tuple(
                    decode_ref(head_parts[i:i + 3]) for i in range(0, len(head_parts), 3)
                ))
            wire_start = c.at
            valid = c.n(1)
            if valid not in (0, 1):
                raise Invalid("unrecognized morph marker")
            result = Face("no-shape", appearance=appearance)
            if valid:
                if c.n(4) != 19:
                    raise Invalid("unsupported morph count")
                raw = c.take(19 * 4)
                if not all(map(math.isfinite, struct.unpack("<19f", raw))):
                    raise Invalid("non-finite morph")
                if c.n(4) != 4:
                    raise Invalid("unsupported preset count")
                presets = struct.unpack("<4I", c.take(16))
                result = Face("present", struct.unpack("<19I", raw), presets, bytes(c.b[wire_start:c.at]), appearance)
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


def inspect(data, *, include_appearance=False):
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
    names = [b"skyrim.esm"]
    for _ in range(count - 1):
        name = plugins.field()
        if include_appearance:
            names.append(bytes(name).lower())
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

    def decode_ref(data):
        number = int.from_bytes(data, "big")
        kind, index = number >> 22, number & 0x3fffff
        if not number:
            return 0
        if kind == 0 and 1 <= index <= nrefs:
            form = struct.unpack_from("<I", entries, (index - 1) * 4)[0]
            if form >> 24 == 255:
                return None
            if form >> 24 < count:
                return form
        elif kind == 1:
            return index
        elif kind == 2:
            return None
        raise Invalid("invalid appearance reference")

    plugin_order = tuple(names)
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
        player = _face(flags, _inflate(payload, expanded), plugins=plugin_order,
                       decode_ref=decode_ref if include_appearance else None)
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


def read_save(path, *, include_appearance=False):
    return inspect(_read_selected(path, MAX_SAVE), include_appearance=include_appearance)


SLOT_LIMIT = 1024 * 1024
_SLOT_ROW = re.compile(rb"([+-]?)([0-9]+)[ \t]*,[ \t]*([+-]?[0-9]+(?:\.[0-9]+)?)")
# Skyrim saves 19 morph words and four part selection words. The first 18
# indices map to signed ECE settings in this order (mod_ece_slot.c and the
# original slider/FaceMorphs transfer in test_ece_face_displacement.c).
STOCK_IDS = (13, 12, 15, 14, 16, 17, 18, 28, 29, 35, 36, 37, 39, 40, 41, 42, 43, 30)
SLOT_HEADER = b"# CharacterMakingExtender face data\n# version: 2.0\n# 'uniqueID, value' pair\n"
_NUMBERED_SLOT = re.compile(r"_(?:[1-9]|[1-3][0-9]|40)_commonTriRaces\.slot", re.ASCII | re.IGNORECASE)


def preset_values(data, *, nose_only=False):
    """Decode selected stock rows, honoring the version at each individual row."""
    if not data or len(data) > SLOT_LIMIT or b"\0" in data:
        raise Invalid("invalid preset length or content")
    header = pairs = version2 = False
    selected = {}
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
        setting = int(m[2])
        if m[1] == b"-" or setting not in ((12,) if nose_only else STOCK_IDS):
            continue
        if setting in selected or len(m[3].partition(b".")[2]) > (6 if nose_only else 12):
            raise Invalid("ambiguous or unsupported stock slider")
        # Match the app's ASCII reader, including its binary64 operation
        # order. A 12-place row can lie halfway between adjacent binary32
        # values after those operations even when decimal parsing would
        # have placed it on the other side.
        integer, _, fraction = m[3].lstrip(b"+-").partition(b".")
        v = float(int(integer))
        place = 0.1
        for digit in fraction:
            v += (digit - ord("0")) * place
            place *= 0.1
        if v > 1_000_000:
            raise Invalid("invalid preset slider")
        if m[3].startswith(b"-"):
            v = -v
        if not version2:
            v *= 1.5
        selected[setting] = min(1.0, max(-1.0, v))
    if not selected:
        raise Invalid("no Nose Height in preset" if nose_only else "no standard sliders in preset")
    return selected


def preset_height(data):
    """Preserve the live Nose Height reader's six-digit grammar."""
    return preset_values(data, nose_only=True)[12]


def float_bits(value):
    return struct.unpack("<I", struct.pack("<f", value))[0]


def stock_slot(face):
    """Build a version 2 slot from normalized source values before touching disk."""
    if face.status != "present" or len(face.morph) != 19:
        raise Invalid("no complete player face for export")
    rows = []
    rounded = 0
    for setting, bits in zip(STOCK_IDS, face.morph):
        value = struct.unpack("<f", struct.pack("<I", bits))[0]
        if not -1 <= value <= 1:
            raise Invalid("save has an unset or out-of-range standard slider")
        decimal = format(value, ".6f")
        rounded += float_bits(float(decimal)) != bits
        rows.append(f"{setting},{decimal}\n")
    return SLOT_HEADER + "".join(rows).encode("ascii"), rounded


def export_slot(face, destination):
    path = Path(destination)
    if not _NUMBERED_SLOT.fullmatch(path.name):
        raise Invalid("choose a numbered ECE filename from _1_commonTriRaces.slot to _40_commonTriRaces.slot")
    data, rounded = stock_slot(face)
    temporary = None
    published = False
    try:
        with tempfile.NamedTemporaryFile(dir=path.parent, prefix=".ece-", suffix=".tmp", delete=False) as output:
            temporary = Path(output.name)
            output.write(data)
            output.flush()
            os.fsync(output.fileno())
        # Both operations publish a complete file only when the destination
        # does not exist. rename replaces an existing file on POSIX.
        if os.name == "nt":
            os.rename(temporary, path)
            temporary = None
        else:
            os.link(temporary, path)
        published = True
    except FileExistsError:
        raise Invalid("the destination already exists") from None
    except OSError:
        raise Invalid("could not create the preset file") from None
    finally:
        if temporary is not None:
            try:
                temporary.unlink(missing_ok=True)
            except OSError:
                if published:
                    raise Invalid("preset was created but the temporary file could not be removed") from None
                raise Invalid("preset was not created and the temporary file could not be removed") from None
    return {"source": face.status, "stock_fields_written": len(STOCK_IDS), "stock_fields_rounded": rounded}


def compare_stock(after, expected=None, before=None):
    """Verify the stock values, and detect collateral changes when given a baseline."""
    if expected is None and before is None:
        raise Invalid("comparison needs a baseline save or preset")
    result = {"after": after.status}
    if before is not None:
        result["before"] = before.status
    if after.status != "present" or (before is not None and before.status != "present"):
        return result, False
    if expected is None:
        expected = dict(zip(STOCK_IDS, before.morph))
    actual = dict(zip(STOCK_IDS, after.morph))
    mismatches = [i for i in STOCK_IDS if i in expected and actual[i] != expected[i]]
    result.update(stock_fields_compared=len(expected), stock_ids_mismatched=mismatches)
    matches = not mismatches
    if before is not None:
        changed = [i for i, x, y in zip(STOCK_IDS, before.morph, after.morph) if x != y]
        extra_changed = before.morph[18] != after.morph[18]
        presets_changed = sum(x != y for x, y in zip(before.preset, after.preset))
        result.update(stock_ids_changed=changed, nineteenth_morph_changed=extra_changed, presets_changed=presets_changed)
        matches = matches and not (extra_changed or presets_changed or any(i not in expected for i in changed))
    return result, matches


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


def compare_appearance(before, after):
    left, right = before.appearance, after.appearance
    if left is None or right is None:
        return {
            "before": "recorded" if left is not None else before.status,
            "after": "recorded" if right is not None else after.status,
        }, False
    same_plugins = left.plugins == right.plugins
    same_skin_tone = left.skin_tone == right.skin_tone

    def ref_changed(old, new):
        return old != new if same_plugins and old is not None and new is not None else None

    head_parts = ref_changed(left.head_parts, right.head_parts)
    if None in left.head_parts or None in right.head_parts:
        head_parts = None
    hair_color = ref_changed(left.hair_color, right.hair_color)
    skin_texture = ref_changed(left.skin_texture, right.skin_texture)
    return {
        "load_order_matches": same_plugins,
        "hair_color_changed": hair_color,
        "skin_tone_changed": not same_skin_tone,
        "skin_texture_changed": skin_texture,
        "head_parts_changed": head_parts,
    }, all(value is not None for value in (hair_color, skin_texture, head_parts))


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter, epilog="""Examples:
  ece_ess_face.py SAVE.ess --export-slot _1_commonTriRaces.slot
  ece_ess_face.py SAVE.ess --stock-preset SELECTED.slot
  ece_ess_face.py BEFORE.ess AFTER.ess --stock-preset SELECTED.slot
  ece_ess_face.py BEFORE.ess AFTER.ess --stock
  ece_ess_face.py BEFORE.ess AFTER.ess --preset SELECTED.slot
  ece_ess_face.py BEFORE.ess AFTER.ess --appearance

--stock-preset compares only the standard rows present in the preset. With a
second save, it also checks that all unselected morphs and part choices stayed
the same. Comparisons are bit-exact. A six-decimal export that reports
rounding can differ from its source save by that rounding.""")
    ap.add_argument("before", metavar="SAVE")
    ap.add_argument("after", nargs="?", metavar="AFTER")
    target = ap.add_mutually_exclusive_group()
    target.add_argument("--expected", type=float, help="optional expected normalized Nose Height")
    target.add_argument("--preset", help="read the expected Nose Height from the actual ECE 1.59 slot")
    target.add_argument("--export-slot", metavar="NEW.slot", help="write a new numbered preset from one save")
    target.add_argument("--stock-preset", metavar="PRESET.slot", help="check the supplied preset's standard sliders")
    target.add_argument("--stock", action="store_true", help="check two saves for identical morph and part values")
    target.add_argument("--appearance", action="store_true", help="report whether appearance fields changed")
    args = ap.parse_args(argv)
    if args.export_slot and args.after:
        ap.error("--export-slot takes one input save")
    if not args.after and not (args.export_slot or args.stock_preset):
        ap.error("a second save is required for this comparison")
    try:
        first = read_save(args.before, include_appearance=args.appearance)
        if args.export_slot:
            if first.status == "present":
                output, success = export_slot(first, args.export_slot), True
            else:
                output, success = {"source": first.status}, False
        elif args.appearance:
            output, success = compare_appearance(first, read_save(args.after, include_appearance=True))
        elif args.stock or args.stock_preset:
            expected = None
            if args.stock_preset:
                values = preset_values(_read_selected(args.stock_preset, SLOT_LIMIT))
                expected = {k: float_bits(v) for k, v in values.items()}
            after = read_save(args.after) if args.after else first
            output, success = compare_stock(after, expected, first if args.after else None)
        else:
            expected = preset_height(_read_selected(args.preset, SLOT_LIMIT)) if args.preset else args.expected
            output = compare(first, read_save(args.after), expected)
            success = output["before"] == output["after"] == "present" and output.get("nose_height_matches", True)
    except Invalid as error:
        print(json.dumps({"error": str(error)}))
        return 2
    print(json.dumps(output))
    return 0 if success else 1


if __name__ == "__main__":
    raise SystemExit(main())
