"""Portable color LUT import and the fixed guest's HUD movie boundary."""
import ctypes
import hashlib
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest
import zlib


ROOT = Path(__file__).resolve().parents[1]
PORT = ROOT / "ios/runtime-port"


def png(w, h, bit_depth=8):
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    # Distinguishable values in every axis, including alpha.
    rows = [b"".join(bytes((x, y, 3*x+y, 3)) for x in range(w)) for y in range(h)]
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">2I5B", w, h, bit_depth, 6, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(b"".join(b"\0"+row for row in rows))) + chunk(b"IEND", b"")), b"".join(rows)


class PresetColorTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cc = shutil.which(os.getenv("CC", "cc"))
        codec_dir = os.getenv("SKYRIM_MOD_CODEC_DIR")
        stb = Path(codec_dir or ROOT / "vendor") / "stb"
        if not codec_dir and not (stb / "stb_image.h").is_file():
            skydream = Path(os.getenv("SKYRIM_SKYDREAM_SOURCE", ROOT / "vendor/skydream"))
            stb = skydream / "third_party/stb"
        if not cc or not (stb / "stb_image.h").is_file():
            raise unittest.SkipTest("C compiler and pinned MOD codecs required")
        cls.temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.temp.cleanup)
        cls.root = Path(cls.temp.name)
        binary = cls.root / "lut.so"
        subprocess.run([cc, "-shared", "-fPIC", "-std=c11", "-Wall", "-Werror", "-isystem", stb,
                        "-DSKYRIM_IOS_TOUCH_MENU_FIXTURE", PORT / "enb_color_lut.c", "-o", binary], check=True)
        cls.read = ctypes.CDLL(str(binary)).skyrim_enb_read_lut
        cls.read.restype = ctypes.c_bool
        cls.read.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.POINTER(ctypes.c_uint),
                             ctypes.POINTER(ctypes.c_void_p)]
        cls.release = ctypes.CDLL(None).free
        cls.release.argtypes = [ctypes.c_void_p]

    def lookup(self, name, full=True):
        n, ptr = ctypes.c_uint(123), ctypes.c_void_p()
        ok = self.read(os.fsencode(self.root), os.fsencode(name), ctypes.byref(n), ctypes.byref(ptr) if full else None)
        result = ctypes.string_at(ptr, n.value**3*4) if ptr.value else None
        self.release(ptr)
        return ok, n.value, result

    def test_read_selected_png_sample_bytes_without_display_color_conversion(self):
        data, expected = png(16, 4)
        (self.root / "selected.PNG").write_bytes(data)
        self.assertEqual(self.lookup("selected.PNG", False), (True, 4, None))
        self.assertEqual(self.lookup("selected.PNG"), (True, 4, expected))

    def test_reject_unsupported_layout_depth_truncation_and_links(self):
        for name, data in (("square.png", png(4, 4)[0]), ("16b.png", png(4, 2, 16)[0]),
                           ("cut.png", png(4, 2)[0][:34]), ("bad.png", b"metadata only")):
            (self.root / name).write_bytes(data)
            self.assertEqual(self.lookup(name), (False, 0, None))
        (self.root / "link.png").symlink_to(self.root / "selected.PNG")
        (self.root / "alias").symlink_to(self.root)
        for invalid in ("link.png", "alias/selected.PNG", "../selected.PNG", "/selected.PNG", "dir\\selected.PNG", ""):
            self.assertEqual(self.lookup(invalid), (False, 0, None))


class HudBoundaryTests(unittest.TestCase):
    def test_owned_original_menu_render_slots(self):
        image = os.environ.get("SKYRIM_TEST_OWNED_ENB_EXE")
        if not image:
            self.skipTest("owner-supplied fixed LE executable required")
        data = Path(image).read_bytes()
        self.assertEqual(hashlib.sha256(data).hexdigest(), "d97eb0cc0ceef0923d2234d42b382c0d033853356528b271bc043542b1f5e605")
        pe = struct.unpack_from("<I", data, 0x3c)[0]
        self.assertEqual(data[pe:pe+4], b"PE\0\0")
        count = struct.unpack_from("<H", data, pe+6)[0]
        optlen = struct.unpack_from("<H", data, pe+20)[0]
        image_base = struct.unpack_from("<I", data, pe+24+28)[0]
        def pointer(va):
            for i in range(count):
                section = pe+24+optlen+40*i
                rva, size, offset = struct.unpack_from("<III", data, section+12)
                delta = va-image_base-rva
                if 0 <= delta <= size-4:
                    return struct.unpack_from("<I", data, offset+delta)[0]
            self.fail("unmapped menu virtual table")
        for vtable in (0x10e537c, 0x10e4e18):
            self.assertEqual(pointer(vtable+6*4), 0x847000)

    def test_owned_hud_and_favorites_render_movie_dispatch(self):
        lift = os.environ.get("SKYRIM_TEST_OWNED_CLASSIC_LIFT")
        if not lift:
            self.skipTest("owner-generated fixed guest required")
        directory = Path(lift)
        path = next((p for p in (directory/"exe_176.c", directory/"gen/exe_176.c") if p.is_file()), None)
        self.assertIsNotNone(path, "supply the classic generated C directory")
        body = path.read_text().split("void f_847000(CPU *c) {", 1)[1].split("\n}", 1)[0]
        # The two-target vtable check lives in the pinned Skydream HUD bridge.
        # Here the receiver's movie and the GFx draw dispatch must be the same.
        self.assertRegex(body, r"TL32\(\(uint32_t\)\(ecx \+ 0x8u\)\)")
        self.assertIn("goto L_847011", body)
        self.assertIn("eax + 0x98u", body)
        self.assertIn("rt_call(c, jt_)", body)
