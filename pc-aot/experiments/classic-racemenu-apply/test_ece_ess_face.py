"""Authored classic saves for the read-only player FaceMorphs checker."""
import contextlib
import io
import json
import os
from pathlib import Path
import struct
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


def save(changes, *, refs=(7,14), edition=9, form=74, master=b"Skyrim.esm", table_edit=None, trail=b""):
    hdr = u(edition) + u(12) + text(b"private-authored-character") + u(1)
    hdr += text(b"private-location") + text(b"1.2.3") + text(b"NordRace") + bytes(18) + u(1) + u(1)
    plugins = bytes((2,)) + text(master) + text(b"PrivateFixture.esp")
    prefix = b"TESV_SAVEGAME" + u(len(hdr)) + hdr + bytes(3) + bytes((form,)) + u(len(plugins)) + plugins
    start = len(prefix) + 100
    forms = b"".join(changes) + trail
    end = start + len(forms)
    idtable = u(len(refs)) + b"".join(u(i) for i in refs) + u(0)
    table = [end, end+len(idtable), start, start, start, end, 0, 0, 0, len(changes)] + [0]*15
    if table_edit: table_edit(table)
    return prefix + struct.pack("<25I",*table) + forms + idtable


class EssFaceTests(unittest.TestCase):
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
            self.assertEqual((a.read_bytes(),b.read_bytes()),(ab,bb))
            with self.assertRaises(f.Invalid): f.read_save(Path(tmp))
            if os.name=="posix":
                link=Path(tmp)/"link";link.symlink_to(a)
                with self.assertRaises(f.Invalid): f.read_save(link)


if __name__=="__main__":
    unittest.main()
