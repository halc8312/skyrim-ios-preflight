"""Authored classic saves for the read-only player FaceMorphs checker."""
import contextlib
import concurrent.futures
import hashlib
import io
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
import zlib

import ece_ess_face as f


def u(n, width=4):
    return n.to_bytes(width, "little")


def text(s):
    return u(len(s), 2) + s


def vcount(n, tag=0):
    return u((n << 2) | tag, tag + 1)


def facebits(value):
    return u(19) + struct.pack("<19f", *([0.5, value] + [0.0]*17)) + u(4) + struct.pack("<4I", 3, 2, 1, 0xffffffff)


def face(value=-0.375, flags=0x800, shape=None, erase=False):
    start = {0:bytes(6), 1:bytes(24), 6:vcount(2)+bytes(8),
             4:vcount(0)+vcount(1,1)+bytes(3)+vcount(0,2), 3:bytes(20),
             5:text(b"private-authored-name"), 9:bytes(52), 10:bytes(3), 25:bytes(6)}
    out = b"".join(data for i,data in start.items() if flags & (1 << i))
    if flags & 0x800:
        if erase:
            out += bytes(1)
        else:
            out += b"\x01" + bytes(10) + vcount(2) + bytes(6)
            out += b"\x01" + facebits(value) if shape is None else shape
    return out + (bytes(1) if flags & 1<<24 else b"") + b"".join(bytes(3) for i in (12,13) if flags & 1<<i)


def entry(payload, *, key=0x400007, typ=9, version=74, flags=0x800, width=1, compressed=False, raw=None, size=None):
    packed = zlib.compress(payload) if compressed else payload
    if raw is not None:
        packed = raw
    expanded = len(payload) if compressed else 0
    return (key.to_bytes(3,"big") + u(flags) + bytes(({1:0,2:64,4:128}[width] | typ, version))
            + u(len(packed),width) + u(expanded if size is None else size,width) + packed)


def save(changes, *, refs=(7,14), edition=9, form=74, master=b"Skyrim.esm", mod=b"PrivateFixture.esp",
         table_edit=None, trail=b"", race=b"NordRace", sex=0):
    hdr = u(edition) + u(12) + text(b"private-authored-character") + u(1)
    hdr += text(b"private-location") + text(b"1.2.3") + text(race) + u(sex, 2) + bytes(16) + u(1) + u(1)
    plugins = bytes((2,)) + text(master) + text(mod)
    prefix = b"TESV_SAVEGAME" + u(len(hdr)) + hdr + bytes(3) + bytes((form,)) + u(len(plugins)) + plugins
    start = len(prefix) + 100
    forms = b"".join(changes) + trail
    end = start + len(forms)
    idtable = u(len(refs)) + b"".join(u(i) for i in refs) + u(0)
    table = [end, end+len(idtable), start, start, start, end, 0, 0, 0, len(changes)] + [0]*15
    if table_edit: table_edit(table)
    return prefix + struct.pack("<25I",*table) + forms + idtable


def appearance_save(*, hair=0x400123, skin_tone=0x123456, skin=0x400456, parts=(0x400789, 0x400abc), **opts):
    ref = lambda form: form.to_bytes(3, "big")
    record = b"\x01" + ref(hair) + u(skin_tone) + ref(skin)
    record += vcount(len(parts)) + b"".join(map(ref, parts)) + b"\x00"
    return save([entry(record, width=2, compressed=True)], **opts)


class EssFaceTests(unittest.TestCase):
    def test_slot_height_is_derived_at_the_original_row(self):
        h = b"# CharacterMakingExtender face data\r\n# 'uniqueID, value' pair\r\n"
        v2 = b"# version: 2.0\n"
        for data, expected in ((b"\xef\xbb\xbf" + h + b"13,+0.999\r\n12,-0.266667\r\n", -.4000005),
                               (h + b"12,+0.5\n" + v2, .75), (h + v2 + b"+012, 0.5", .5),
                               (h + v2 + b"12,-0.000000", -0.0), (h + b"12,-0.9", -1.0)):
            self.assertEqual(struct.pack("<f", f.preset_height(data)), struct.pack("<f", expected))
        for bad in (b"", b"bad\n12,0.1", h, h + b"-12,1", h + b"# version: 9.0\n12,0",
                    h + b"12,-0.1\n012,0.2", h + b"12,0.1234567", h + b"12,1e-6",
                    h + b"12,1000001", h + b"12,0\n9,no", h + b"12,0\0",
                    h + b"12,0\n4294967296,0", h + b"7," + b"2"*1025, b" "*f.SLOT_LIMIT+b"x"):
            with self.assertRaises(f.Invalid):
                f.preset_height(bad)

    def test_user_supplied_slots_match_the_shipping_reader_bit_for_bit(self):
        directory = os.environ.get("SKYRIM_TEST_ECE_RELEASE_PRESETS")
        cc = shutil.which(os.environ.get("CC", "cc"))
        if not directory or not cc:
            self.skipTest("Owner's ECE 1.59 presets and a native C compiler required")
        root = Path(__file__).resolve().parents[2]
        presets = sorted(Path(directory).glob("*.slot"))
        self.assertEqual(len(presets), 10)
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / ("reader.exe" if os.name == "nt" else "reader")
            crt = ["-D_CRT_SECURE_NO_WARNINGS"] if os.name == "nt" else []
            subprocess.run([cc, "-std=c11", "-O2", *crt, "-I", root/"ios/runtime-port", root/"tests/native/test_mod_ece_slot.c",
                            root/"ios/runtime-port/mod_ece_slot.c", "-o", exe], check=True, timeout=60)
            for p in presets:
                status, nominal = subprocess.check_output([exe, p, "stock"], text=True, timeout=10).split()
                self.assertEqual(status, "0")
                self.assertEqual(struct.pack("<f", f.preset_height(p.read_bytes())), struct.pack("<f", float(nominal)))

    def test_precise_refids_lengths_and_codecs(self):
        for key in (1,0x400007):
            for width in (1,2,4):
                for compressed in (False,True):
                    with self.subTest(key=key,width=width,compressed=compressed):
                        x = f.inspect(save([entry(b"irrelevant",key=0x800007,typ=1),
                                            entry(face(),key=key,width=width,compressed=compressed)]))
                        self.assertEqual(x.status,"present")
                        self.assertEqual(x.wire,b"\x01"+facebits(-0.375))
                        self.assertEqual(len(x.morph),19)
                        self.assertEqual(x.preset,(3,2,1,0xffffffff))

    def test_all_known_optional_fields(self):
        b=face(-0.5,flags=f.KNOWN_FLAGS)
        x=f.inspect(save([entry(b,width=2,flags=f.KNOWN_FLAGS)]))
        self.assertEqual(x.wire,b"\x01"+facebits(-0.5))

    def test_absent_is_distinct_from_invalid(self):
        absent=[([], "player-not-recorded"),([entry(face(),key=2)], "player-not-recorded"),
                ([entry(face(flags=0),flags=0)],"face-not-recorded"),
                ([entry(face(erase=True))],"no-face"),([entry(face(shape=b"\x00"))],"no-shape")]
        for changes,expected in absent:
            self.assertEqual(f.inspect(save(changes)).status,expected)
        # A matching byte pattern in a non-player/created record cannot qualify.
        self.assertEqual(f.inspect(save([entry(face(),key=0x800007)])).status,"player-not-recorded")

    def test_invalid_world_index_or_player_payload(self):
        b=face()
        cases = [save([entry(b),entry(b,key=1)]), save([entry(b,typ=1)]), save([entry(b,version=73)]),
                 save([entry(b,key=0xc00007)]),save([entry(b,key=5)]), save([entry(b,key=0)]),
                 save([entry(b,flags=1<<22)]), save([entry(b+bytes(1))]),save([entry(b[:-1])]),
                 save([entry(face(shape=b"\x02"))]),save([entry(bytes([2]))]),
                 save([entry(face(shape=b"\x01"+u(20)+bytes(92)))]),
                 save([entry(face(shape=b"\x01"+u(19)+bytes(76)+u(5)+bytes(20)))]),
                 save([entry(face(float("nan")))]),save([],edition=12),save([],form=73),save([],master=b"Other.esm"),
                 save([],table_edit=lambda t:t.__setitem__(4,t[5]+1)),save([],table_edit=lambda t:t.__setitem__(9,10)),
                 save([entry(b)],trail=b"x"),save([entry(b)])[:-8],b"not a save"]
        for i,d in enumerate(cases):
            with self.subTest(case=i), self.assertRaises(f.Invalid): f.inspect(d)

    def test_corrupt_or_unbounded_zlib(self):
        b=face(); packed=zlib.compress(b)
        for raw,n in ((packed[:-1],len(b)),(packed+b"x",len(b)),(packed+packed,len(b)),(packed,len(b)-1),
                      (packed,len(b)+1),(b"bad",len(b)),(packed,f.MAX_NPC+1)):
            with self.assertRaises(f.Invalid):
                f.inspect(save([entry(b,width=4,compressed=True,raw=raw,size=n)]))

    def test_comparison_exposes_only_results(self):
        a=f.inspect(save([entry(face(0.0))])); b=f.inspect(save([entry(face(-0.375))]))
        self.assertEqual(f.compare(a,b,-0.375),{"before":"present","after":"present","nose_height_changed":True,
                                               "other_morphs_changed":0,"presets_changed":0,"nose_height_matches":True})
        self.assertFalse(f.compare(a,b,0.0)["nose_height_matches"])
        self.assertFalse(f.compare(b,b)["nose_height_changed"])
        self.assertNotIn("nose_height_matches",f.compare(a,f.Face("no-shape"),0.0))
        for invalid in (float("nan"),float("inf"),1.01):
            with self.assertRaises(f.Invalid): f.compare(a,b,invalid)

    def test_appearance_resolves_save_specific_reference_ids(self):
        before = f.inspect(appearance_save(), include_appearance=True)
        rewritten = f.inspect(appearance_save(hair=3, skin=2, parts=(4, 1),
                              refs=(0xabc, 0x456, 0x123, 0x789)), include_appearance=True)
        self.assertEqual(before.status, "no-shape")
        self.assertEqual(f.compare_appearance(before, rewritten), ({
            "load_order_matches": True,
            "hair_color_changed": False,
            "skin_tone_changed": False,
            "skin_texture_changed": False,
            "head_parts_changed": False,
        }, True))

    def test_appearance_reports_only_recorded_changes(self):
        before = f.inspect(appearance_save(), include_appearance=True)
        after = f.inspect(appearance_save(hair=0, skin_tone=0xabcdef, parts=(0x400789,)),
                          include_appearance=True)
        output, comparable = f.compare_appearance(before, after)
        self.assertTrue(comparable)
        self.assertTrue(output["hair_color_changed"])
        self.assertTrue(output["skin_tone_changed"])
        self.assertTrue(output["head_parts_changed"])
        self.assertFalse(output["skin_texture_changed"])
        missing = f.inspect(save([]), include_appearance=True)
        self.assertEqual(f.compare_appearance(before, missing), ({
            "before": "recorded", "after": "player-not-recorded",
        }, False))

    def test_appearance_never_matches_unverified_refs(self):
        before = f.inspect(appearance_save(), include_appearance=True)
        dynamic = f.inspect(appearance_save(hair=0x800001, parts=(0x800002,)), include_appearance=True)
        output, comparable = f.compare_appearance(before, dynamic)
        self.assertFalse(comparable)
        self.assertIsNone(output["hair_color_changed"])
        self.assertIsNone(output["head_parts_changed"])
        other_order = f.inspect(appearance_save(mod=b"Other.esp"), include_appearance=True)
        output, comparable = f.compare_appearance(before, other_order)
        self.assertFalse(comparable)
        self.assertFalse(output["load_order_matches"])
        self.assertIsNone(output["skin_texture_changed"])
        self.assertFalse(output["skin_tone_changed"])
        for data in (appearance_save(hair=42), appearance_save(hair=0xc00000), appearance_save(skin_tone=1 << 24)):
            self.assertEqual(f.inspect(data).status, "no-shape")
            with self.assertRaises(f.Invalid):
                f.inspect(data, include_appearance=True)

    def test_appearance_cli_is_read_only_and_redacted(self):
        with tempfile.TemporaryDirectory() as tmp:
            before, after = Path(tmp) / "private-before.ess", Path(tmp) / "private-after.ess"
            original = appearance_save()
            before.write_bytes(original)
            after.write_bytes(original)
            stream = io.StringIO()
            with contextlib.redirect_stdout(stream):
                self.assertEqual(f.main([str(before), str(after), "--appearance"]), 0)
            self.assertFalse(json.loads(stream.getvalue())["head_parts_changed"])
            self.assertNotIn("private", stream.getvalue().lower())
            self.assertEqual(before.read_bytes(), original)
            self.assertEqual(after.read_bytes(), original)

    def test_readonly_cli_and_private_inputs_never_echoed(self):
        with tempfile.TemporaryDirectory() as tmp:
            a,b=Path(tmp)/"private-a.ess",Path(tmp)/"private-b.ess"
            ab,bb=save([entry(face(0.0))]),save([entry(face(0.25))])
            a.write_bytes(ab);b.write_bytes(bb)
            def run(first,second,value):
                o=io.StringIO()
                with mock.patch.object(sys,"argv",["checker",str(first),str(second),"--expected",value]),contextlib.redirect_stdout(o):
                    code=f.main()
                s=o.getvalue()
                self.assertNotIn("private",s.lower())
                return code,json.loads(s)
            self.assertEqual(run(a,b,"0.25")[0],0)
            self.assertEqual(run(a,b,"0.5")[0],1)
            self.assertEqual(run(a,Path(tmp)/"private-secret","0.5")[0],2)
            slot = Path(tmp)/"private-appearance.slot"
            raw = b"# CharacterMakingExtender face data\n# version: 2.0\n# 'uniqueID, value' pair\n12,0.250000\n"
            slot.write_bytes(raw)
            o = io.StringIO()
            with mock.patch.object(sys, "argv", ["checker", str(a), str(b), "--preset", str(slot)]), contextlib.redirect_stdout(o):
                self.assertEqual(f.main(), 0)
            self.assertEqual(json.loads(o.getvalue()), run(a,b,"0.25")[1])
            self.assertNotIn("private", o.getvalue())
            self.assertNotIn("0.25", o.getvalue())
            self.assertEqual(slot.read_bytes(), raw)
            self.assertEqual((a.read_bytes(),b.read_bytes()),(ab,bb))
            with self.assertRaises(f.Invalid): f.read_save(Path(tmp))
            if os.name=="posix":
                link=Path(tmp)/"link";link.symlink_to(a)
                with self.assertRaises(f.Invalid): f.read_save(link)


def stock_save(values, *, last=0.75, choices=(3, 2, 1, 0xffffffff)):
    shape = b"\x01" + u(19) + struct.pack("<19f", *values, last) + u(4) + struct.pack("<4I", *choices)
    return save([entry(face(shape=shape), compressed=True, width=2)])


def run_cli(*args):
    output = io.StringIO()
    with contextlib.redirect_stdout(output):
        code = f.main([str(arg) for arg in args])
    return code, json.loads(output.getvalue())


class StockSlotTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.reader = None

    def read_with_app(self, path):
        cc = shutil.which(os.environ.get("CC", "cc"))
        if not cc:
            self.skipTest("native C compiler required to cross-check the app reader")
        if self.reader is None:
            root = Path(__file__).resolve().parents[2]
            port = root / "ios/runtime-port"
            exe = Path(self.tmp.name) / ("stock.exe" if os.name == "nt" else "stock")
            flags = ["-D_CRT_SECURE_NO_WARNINGS"] if os.name == "nt" else []
            if os.environ.get("SKYRIM_TEST_SANITIZERS") == "1":
                flags += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"]
                if sys.platform.startswith("linux"):
                    flags += ["-fno-pie", "-no-pie"]
            subprocess.run([cc, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", *flags, "-I", port,
                            root / "tests/native/test_mod_ece_face_preview.c", port / "mod_ece_slot.c",
                            "-o", exe], check=True, timeout=60)
            self.assertEqual(tuple(map(int, subprocess.check_output([exe, "--ids"]).split())), f.STOCK_IDS)
            type(self).reader = exe
        status, sizes, words = subprocess.check_output([self.reader, path], text=True, timeout=10).splitlines()
        self.assertEqual(status, "0")
        mask, others = map(int, sizes.split())
        return mask, others, [int(word, 16) for word in words.split()]

    def test_numbered_export_roundtrip_through_app_reader(self):
        with tempfile.TemporaryDirectory() as directory:
            before = Path(directory) / "private-character.ess"
            destination = Path(directory) / "_10_commonTriRaces.slot"
            values = [0.03125 * (i - 8) for i in range(18)]
            values[1] = -0.0
            values[8] = -1 / 3  # canonical six decimal places change the binary32
            before.write_bytes(stock_save(values))
            original = before.read_bytes()
            code, report = run_cli(before, "--export-slot", destination)
            self.assertEqual((code, report), (0, {"source": "present", "stock_fields_written": 18, "stock_fields_rounded": 1}))
            slot = destination.read_bytes()
            self.assertNotIn(b"private", slot)
            self.assertNotIn(b"Skyrim", slot)
            self.assertEqual(slot.count(b","), 19)  # pair header and 18 numeric rows
            expected = [f.float_bits(float(format(v, ".6f"))) for v in values]
            self.assertEqual(self.read_with_app(destination), ((1 << 18) - 1, 0, expected))
            self.assertEqual(f.float_bits(f.preset_height(slot)), 0x80000000)
            code, report = run_cli(before, "--stock-preset", destination)
            self.assertEqual((code, report["stock_ids_mismatched"]), (1, [f.STOCK_IDS[8]]))
            reloaded = Path(directory) / "after.ess"
            reloaded.write_bytes(stock_save([float(format(v, ".6f")) for v in values]))
            code, report = run_cli(before, reloaded, "--stock-preset", destination)
            self.assertEqual((code, report["stock_ids_mismatched"], report["stock_ids_changed"]), (0, [], [f.STOCK_IDS[8]]))
            self.assertEqual(before.read_bytes(), original)

    def test_sparse_preset_and_other_face_changes(self):
        with tempfile.TemporaryDirectory() as directory:
            base, final, slot = [Path(directory) / name for name in ("a.ess", "b.ess", "_1_commonTriRaces.slot")]
            values = [0.0] * 18
            base.write_bytes(stock_save(values))
            # The legacy and v2 scale are attached to rows, not to the whole file.
            slot.write_bytes(b"# CharacterMakingExtender face data\n# 'uniqueID, value' pair\n"
                             b"13,0.25\n# version: 2.0\n12,-0.25\n-13,8\n170,0.3")
            values[0:2] = [0.375, -0.25]
            final.write_bytes(stock_save(values))
            code, r = run_cli(base, final, "--stock-preset", slot)
            self.assertEqual((code, r["stock_fields_compared"], r["stock_ids_changed"]), (0, 2, [13, 12]))
            self.assertEqual(run_cli(final, "--stock-preset", slot)[0], 0)
            values[5] = 0.125
            for extra, choices in ((0.75, (3, 2, 1, 0xffffffff)), (1, (9, 2, 1, 0xffffffff))):
                final.write_bytes(stock_save(values, last=extra, choices=choices))
                code, r = run_cli(base, final, "--stock-preset", slot)
                self.assertEqual((code, r["stock_ids_mismatched"], r["stock_ids_changed"]), (1, [], [13, 12, 17]))
                self.assertEqual(r["nineteenth_morph_changed"], extra != 0.75)
                self.assertEqual(r["presets_changed"], int(choices[0] != 3))
            self.assertEqual(run_cli(base, final, "--stock")[0], 1)
            self.assertEqual(run_cli(final, final, "--stock")[0], 0)
            final.write_bytes(save([]))
            self.assertEqual(run_cli(base, final, "--stock")[0], 1)
            self.assertEqual(run_cli(final, "--stock-preset", slot)[0], 1)

    def test_twelve_decimal_comparison_matches_the_app_at_binary32_boundary(self):
        with tempfile.TemporaryDirectory() as directory:
            slot = Path(directory) / "_2_commonTriRaces.slot"
            slot.write_bytes(f.SLOT_HEADER + b"13,0.593740016222\n")
            mask, _, values = self.read_with_app(slot)
            self.assertEqual((mask, values[0]), (1, 0x3f17ff59))
            self.assertEqual(f.float_bits(f.preset_values(slot.read_bytes())[13]), values[0])

    def test_duplicate_known_preset_and_unrepresentable_source(self):
        with tempfile.TemporaryDirectory() as directory:
            slot = Path(directory) / "_1_commonTriRaces.slot"
            for value in (b"13,0\n+013,0", b"13,0.1234567890123", b"13,1000001", b"170,5"):
                with self.subTest(value=value), self.assertRaises(f.Invalid):
                    f.preset_values(f.SLOT_HEADER + value)
            complete = [0.5] * 18
            complete[17] = 1.25
            p = Path(directory) / "a.ess"
            p.write_bytes(stock_save(complete))
            self.assertEqual(run_cli(p, "--export-slot", slot)[0], 2)
            self.assertFalse(slot.exists())
            p.write_bytes(save([]))
            self.assertEqual(run_cli(p, "--export-slot", slot), (1, {"source":"player-not-recorded"}))
            self.assertFalse(slot.exists())

    def test_existing_path_wrong_slot_and_interrupted_export(self):
        face = f.inspect(stock_save([0.0] * 18))
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for name in ("_01_commonTriRaces.slot", "_0_commonTriRaces.slot", "_41_commonTriRaces.slot",
                         "Nordpreset1.slot", "game.ess"):
                with self.assertRaises(f.Invalid):
                    f.export_slot(face, root / name)
            slot = root / "_40_commonTriRaces.slot"
            with mock.patch.object(os, "fsync", side_effect=OSError):
                with self.assertRaises(f.Invalid):
                    f.export_slot(face, slot)
            self.assertFalse(list(root.iterdir()))
            slot.write_bytes(b"do not replace me")
            with self.assertRaises(f.Invalid):
                f.export_slot(face, slot)
            self.assertEqual(slot.read_bytes(), b"do not replace me")
            if os.name == "posix":
                alias = root / "_2_commonTriRaces.slot"
                alias.symlink_to(slot)
                with self.assertRaises(f.Invalid):
                    f.export_slot(face, alias)
                self.assertTrue(alias.is_symlink())
                self.assertEqual(slot.read_bytes(), b"do not replace me")

    def test_two_simultaneous_exports_publish_only_one_complete_file(self):
        with tempfile.TemporaryDirectory() as directory:
            dest = Path(directory) / "_8_commonTriRaces.slot"
            faces = [f.inspect(stock_save([v] * 18)) for v in (-0.25, 0.5)]

            def publish(face):
                try:
                    f.export_slot(face, dest)
                except f.Invalid:
                    return False
                return True

            with concurrent.futures.ThreadPoolExecutor(2) as pool:
                winners = list(pool.map(publish, faces))
            self.assertEqual(sum(winners), 1)
            self.assertEqual(dest.read_bytes(), f.stock_slot(faces[winners.index(True)])[0])
            self.assertEqual(list(dest.parent.iterdir()), [dest])

    def test_owned_saves_export_for_the_app_and_all_packaged_preset_fields(self):
        index = os.environ.get("SKYRIM_TEST_ECE_ESS_LIST")
        directory = os.environ.get("SKYRIM_TEST_ECE_RELEASE_PRESETS")
        if not index or not directory:
            self.skipTest("owner's LE saves and ECE 1.59 presets required")
        paths = [Path(row) for row in Path(index).read_text(encoding="utf-8-sig").splitlines() if row]
        self.assertTrue(paths)
        with tempfile.TemporaryDirectory() as out:
            for i, path in enumerate(paths):
                previous = hashlib.sha256(path.read_bytes()).digest()
                face = f.read_save(path)
                self.assertEqual(face.status, "present")
                destination = Path(out) / f"_{1 + i % 40}_commonTriRaces.slot"
                result = f.export_slot(face, destination)
                mask, others, actual = self.read_with_app(destination)
                self.assertEqual((mask, others), ((1 << 18) - 1, 0))
                self.assertEqual(sum(a != b for a, b in zip(actual, face.morph)), result["stock_fields_rounded"])
                self.assertEqual({f.STOCK_IDS[k]: v for k, v in enumerate(actual)},
                                 {k: f.float_bits(v) for k,v in f.preset_values(destination.read_bytes()).items()})
                self.assertEqual(hashlib.sha256(path.read_bytes()).digest(), previous)
                destination.unlink()
        presets = sorted(Path(directory).glob("*.slot"))
        self.assertEqual(len(presets), 10)
        for preset in presets:
            mask, _, words = self.read_with_app(preset)
            expected = {setting: words[i] for i, setting in enumerate(f.STOCK_IDS) if mask & (1 << i)}
            self.assertEqual({k: f.float_bits(v) for k, v in f.preset_values(preset.read_bytes()).items()}, expected)


if __name__=="__main__":
    unittest.main()
