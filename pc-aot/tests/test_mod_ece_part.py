"""On-demand ECE TRI checks, with an optional full walk of the owned 1.59 morph tables."""
import hashlib
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

from test_mod_ece_profile import FACE, MARKERS, MATCH, MISSING, NONDEFAULT, PORT, ROOT, UNREADABLE

ASSETS = FACE.parent
UNKNOWN = (0, 0, -2, -2)
PARTS = {
    1: (FACE.name, *MARKERS[FACE], (996, 124, 13, 12)),
    2: ("EyesFemaleChargen.tri", 48571, "1647decdc667dd725bf75af0561be570591181afc843203a96c6a2de66e815d7",
        (176, 38, -1, -1)),
    3: ("Mouth/MouthHumanFChargen.tri", 30723, "6d651ab2a21dd9356a81f58ab1d82157b5a09547d9bc591e7343f8065ebe16eb",
        (141, 27, -1, -1)),
    4: ("FaceParts/FemaleHeadBrowsCharGen.tri", 61621, "f626014f74aa20230f5c083e03c76ea9aec2bbd63ea2983b320d0473b39969f1",
        (102, 89, 13, 12)),
    5: ("FaceParts/FemaleHeadMaskLeftSideCharGen.tri", 122512,
        "d76f25391c9fb7896dc3860288ef74b934a20ea344a71f62e97c7a4b9878062a", (150, 124, 13, 12)),
    6: ("FaceParts/FemaleHeadMaskRightSideCharGen.tri", 123324,
        "550a2ed70c4582bddc3613c2c121bed518fa9a812517a09126417be5aed24508", (151, 124, 13, 12)),
}

# Reuse the existing driver for its authored marker and actual SHA-256 callbacks.
DRIVER = r"""
#define main profile_main
#include "test_mod_ece_profile.c"
#undef main
int main(int argc, char **argv) {
    assert(argc == 5);
    const char *path = argv[2];
    const bool relative = argv[3][0] == '1';
    SkyrimEcePart part = skyrim_ece_profile_part(path, strlen(path), relative);
    assert(!skyrim_ece_profile_part(path, strlen(path) + 1, relative));
    assert(!skyrim_ece_profile_part(path, SIZE_MAX, relative));
    assert(!skyrim_ece_profile_part(NULL, 10, relative));
    int dir = open(argv[1], O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    assert(dir >= 0);
    int fd = 42;
    struct stat st, empty;
    memset(&st, 0xff, sizeof st);
    memset(&empty, 0, sizeof empty);
    SkyrimEcePartInfo info = {42, 42, -1, -1};
    python = argv[4];
    SkyrimEceProfileStatus status = skyrim_ece_profile_open_part(
        dir, *python ? hash_file : replay_digest, part, &fd, &st, &info);
    assert(!close(dir));
    if (status == SKYRIM_ECE_PROFILE_MATCH) {
        if (part == SKYRIM_ECE_PART_HEAD) {
            const SkyrimEcePartInfo *head = &skyrim_ece_profile_head_info;
            assert(head->vertices == info.vertices && head->records == info.records &&
                   head->nose_up == info.nose_up && head->nose_down == info.nose_down);
        }
        struct stat after;
        assert(fd >= 0 && !fstat(fd, &after) && st.st_ino == after.st_ino && st.st_dev == after.st_dev);
        assert(st.st_size == after.st_size && S_ISREG(st.st_mode) && lseek(fd, 0, SEEK_CUR) == 0);
        assert((fcntl(fd, F_GETFL) & O_ACCMODE) == O_RDONLY);
        assert(!close(fd));
    } else {
        assert(fd == -1 && !memcmp(&st, &empty, sizeof st));
    }
    printf("%u %u %u %u %u %d %d\n", (unsigned)part, (unsigned)status, digest_calls,
        (unsigned)info.vertices, (unsigned)info.records, (int)info.nose_up, (int)info.nose_down);
    return 0;
}
"""


@unittest.skipUnless(os.name == "posix", "Requires a POSIX C build toolchain")
class EcePartTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cc = shutil.which(os.environ.get("CC", "cc"))
        if not cc:
            raise unittest.SkipTest("C compiler unavailable")
        build = tempfile.TemporaryDirectory()
        cls.addClassCleanup(build.cleanup)
        cls.driver = Path(build.name) / "ece-part"
        flags = ["-std=c11", "-Wall", "-Wextra", "-Werror", "-O2"]
        if os.environ.get("SKYRIM_TEST_SANITIZERS") == "1":
            flags += ["-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
        geometry = ROOT / "experiments/classic-racemenu-apply"
        subprocess.run([cc, *flags, "-I", geometry, geometry / "ece_stock_part_preview.c",
                        geometry / "ece_tri_file.c", PORT / "mod_ece_slot.c", "-lm", "-I", PORT, "-I", ROOT / "tests/native", PORT / "mod_ece_profile.c",
                        "-x", "c", "-", "-o", cls.driver], input=DRIVER, text=True, check=True, timeout=60)

    def setUp(self):
        view = tempfile.TemporaryDirectory()
        self.addCleanup(view.cleanup)
        self.data = Path(view.name)

    def check(self, path, relative=False, *, source=None):
        out = subprocess.check_output([self.driver, source or self.data, path, str(int(relative)),
                                       sys.executable if source else ""], text=True, timeout=15)
        return tuple(map(int, out.split()))

    def marker(self, part):
        name, size, pin, _ = PARTS[part]
        target = self.data / ASSETS / name
        target.parent.mkdir(parents=True, exist_ok=True)
        with target.open("xb") as stream:
            stream.write(bytes.fromhex(pin))
            stream.truncate(size)
        return target

    def test_each_winner_is_independently_optional(self):
        for part, (name, _, _, info) in PARTS.items():
            with self.subTest(part=part):
                target = self.marker(part)
                self.assertEqual(self.check(ASSETS / name), (part, MATCH, 1, *info))
                relative = str((ASSETS / name).relative_to("meshes")).upper().replace("/", "\\")
                self.assertEqual(self.check(relative, True), (part, MATCH, 1, *info))
                target.unlink()
                self.assertEqual(self.check(ASSETS / name), (part, MISSING, 0, *UNKNOWN))

    def test_refuses_unrecognized_requests_without_file_access(self):
        path = str(ASSETS / PARTS[2][0])
        aliases = ("", "/" + path, "Data/" + path, path + "/", path + ".bak", "x" * 128,
                   path.replace("/", "//", 1), path.replace("/", "/./", 1), path.replace("/", "/../", 1),
                   path.replace("Female", "FemaleLeft"), path.replace("Chargen", ""), path[7:])
        self.marker(2)
        for request in aliases:
            with self.subTest(path=request):
                self.assertEqual(self.check(request), (0, NONDEFAULT, 0, *UNKNOWN))
        self.assertEqual(self.check(path, True), (0, NONDEFAULT, 0, *UNKNOWN))

    def test_changed_or_unsafe_file_does_not_prove_absence(self):
        target = self.marker(2)
        path = target.relative_to(self.data)
        with target.open("r+b") as stream:
            stream.write(b"changed")
        self.assertEqual(self.check(path), (2, NONDEFAULT, 1, *UNKNOWN))
        target.write_bytes(b"short")
        self.assertEqual(self.check(path), (2, NONDEFAULT, 0, *UNKNOWN))
        target.unlink()
        target.symlink_to(self.marker(1))
        self.assertEqual(self.check(path), (2, UNREADABLE, 0, *UNKNOWN))
        target.unlink()
        self.marker(2)
        alias = target.with_name(target.name.upper())
        if not alias.exists():
            alias.touch()
            self.assertEqual(self.check(path), (2, UNREADABLE, 0, *UNKNOWN))

    def scan_table(self, data):
        # Ordinary FRTRI003, with UV faces and no secondary table or modifiers.
        magic, vertices, faces, q, x, y, uv, flags, count, *rest = struct.unpack_from("<8s14I", data)
        self.assertEqual((magic, q, x, y, flags, *rest), (b"FRTRI003", 0, 0, 0, 1, *([0] * 6)))
        off = 64 + vertices * 12 + faces * 24 + uv * 8
        seen = {}
        for index in range(count):
            length, = struct.unpack_from("<I", data, off)
            off += 4
            self.assertTrue(1 < length <= 256 and off + length + 4 + 6 * vertices <= len(data))
            name = data[off:off + length - 1].decode("ascii").lower()
            self.assertEqual(data[off + length - 1], 0)
            self.assertNotIn("\0", name)
            self.assertNotIn(name, seen)
            seen[name] = index
            off += length
            if name in ("noseup", "nosedown"):
                scale, = struct.unpack_from("<f", data, off)
                self.assertTrue(0 < scale < float("inf"))
                self.assertTrue(any(data[off + 4:off + 4 + 6 * vertices]))
            off += 4 + 6 * vertices
        self.assertEqual(off, len(data))
        return vertices, count, seen.get("noseup", -1), seen.get("nosedown", -1)

    def test_owned_files_match_the_complete_tables_and_pins(self):
        root = os.environ.get("SKYRIM_TEST_ECE_DEFAULT_DATA")
        if not root:
            self.skipTest("Set SKYRIM_TEST_ECE_DEFAULT_DATA to the private ECE 1.59 LE 00 Main directory.")
        for part, (name, length, pin, expected) in PARTS.items():
            with self.subTest(part=part):
                path = ASSETS / name
                source = Path(root)
                for component in path.parts:
                    source, = [item for item in source.iterdir() if item.name.lower() == component.lower()]
                    self.assertFalse(source.is_symlink())
                data = source.read_bytes()
                self.assertEqual(len(data), length)
                self.assertEqual(hashlib.sha256(data).hexdigest(), pin)
                self.assertEqual(self.scan_table(data), expected)
                self.assertEqual(self.check(path, source=root), (part, MATCH, 1, *expected))
                # Only a private temporary copy is changed. A single bad
                # delta byte must invalidate even the negative morph result.
                target = self.data / path
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(data[:-1] + bytes([data[-1] ^ 1]))
                self.assertEqual(self.check(path, source=self.data), (part, NONDEFAULT, 1, *UNKNOWN))


if __name__ == "__main__":
    unittest.main()
