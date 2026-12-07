"""Verify the default HDT PE system and the loose XML selected by a MOD profile."""
import hashlib
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
PORT = ROOT / "ios/runtime-port"
VM = ROOT / "experiments/skse-plugin-vm"
XML = "SKSE/Plugins/hdtPhysicsExtensionsDefaultBBP.xml"
SYSTEM = b"""<hkpackfile classversion="9" contentsversion="hk_2013.1.0-r1" toplevelobject="#s">
<hksection name="__data__"><hkobject name="#s" class="hkpPhysicsSystem">
<hkparam name="rigidBodies" numelements="1"> #a </hkparam>
<hkparam name="constraints" numelements="0"></hkparam></hkobject>
<hkobject name="#a" class="hkpRigidBody"/><hkobject name="#unused" class="hkpRigidBody"/>
</hksection></hkpackfile>"""


@unittest.skipUnless(os.name == "posix", "POSIX MOD roots")
class HdtXmlTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        build = tempfile.TemporaryDirectory()
        cls.addClassCleanup(build.cleanup)
        cls.binary = Path(build.name) / "hdt-xml"
        flags = ["-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-I", PORT, "-I", VM]
        if os.environ.get("SKYRIM_TEST_SANITIZERS") == "1":
            flags += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
        if sys.platform == "darwin":
            sdk = subprocess.check_output(["xcrun", "--sdk", "macosx", "--show-sdk-path"], text=True).strip()
            xml = ["-isystem", Path(sdk) / "usr/include/libxml2", "-lxml2"]
        else:
            pc = shutil.which("pkg-config")
            if not pc or subprocess.call([pc, "--exists", "libxml-2.0"]) != 0:
                raise unittest.SkipTest("libxml2 development files unavailable")
            xml = shlex.split(subprocess.check_output([pc, "--cflags", "--libs", "libxml-2.0"], text=True))
        subprocess.run([os.environ.get("CC", "cc"), *flags, ROOT / "tests/native/test_mod_hdt_xml.c",
                        PORT / "mod_hdt_xml.c", PORT / "mod_requirements.c", PORT / "mod_analyze.c",
                        PORT / "mod_plugins.c", VM / "classic_pex.c", *xml, "-o", cls.binary], check=True)

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.base = self.root / "base"
        self.base.mkdir()

    def write(self, root, data, name=XML):
        path = root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
        return path

    def inspect(self, *roots):
        result = subprocess.check_output([self.binary, *roots], text=True, timeout=10)
        return tuple(map(int, result.split()))

    def test_last_provider_wins_and_empty_profile(self):
        self.assertEqual(self.inspect(self.base), (0, 0, 0, 0, 0))
        override = self.root / "override"
        self.write(self.base, b"broken")
        path = self.write(override, SYSTEM, XML.lower())
        self.assertEqual(self.inspect(self.base, override), (1, 2, 1, 0, 2))
        self.assertEqual(self.inspect(override, self.base), (1, 0, 0, 0, 2))
        path.unlink()
        self.assertEqual(self.inspect(self.base, override), (1, 0, 0, 0, 1))

    def test_no_fallback_on_unreadable_overrides(self):
        self.write(self.base, SYSTEM)
        override = self.root / "override"
        path = self.write(override, bytes(1 + 1024 * 1024))
        self.assertEqual(self.inspect(self.base, override), (-1, 0, 0, 0, 2))
        path.unlink()
        path.symlink_to(self.base / XML)
        self.assertEqual(self.inspect(self.base, override)[:4], (-1, 0, 0, 0))

    def test_system_references_and_invalid_or_unrecognized_data(self):
        for label, xml, expected in [
            ("dangling reference", SYSTEM.replace(b" #a ", b" #x "), 0),
            ("wrong class", SYSTEM.replace(b'class="hkpRigidBody"', b'class="hkpConstraintInstance"', 1), 0),
            ("wrong count", SYSTEM.replace(b'numelements="1"', b'numelements="2"'), 0),
            ("duplicate object", SYSTEM.replace(b'name="#unused"', b'name="#a"'), 0),
            ("missing array", SYSTEM.replace(b'name="constraints"', b'name="other"'), 0),
            ("malformed", SYSTEM[:-5], 0),
            ("unknown version", SYSTEM.replace(b'2013.1', b'2014.1'), 1),
            ("other root", b'<hdtSkinnedMesh/>', 1),
            ("DTD", b'<!DOCTYPE hkpackfile SYSTEM "file:///no-file">' + SYSTEM, 1),
        ]:
            with self.subTest(label=label):
                self.write(self.base, xml)
                self.assertEqual(self.inspect(self.base), (1, expected, 0, 0, 1))

    @unittest.skipUnless(os.environ.get("SKYRIM_TEST_OWNED_HDT_7Z"), "owner HDT PE 14.28 archive unavailable")
    def test_owned_default_xml(self):
        archive = os.environ["SKYRIM_TEST_OWNED_HDT_7Z"]
        xml = subprocess.check_output(["7z", "x", "-so", archive, "-ir!hdtPhysicsExtensionsDefaultBBP.xml"])
        self.assertEqual(hashlib.sha256(xml).hexdigest(),
                         "ada055e469a3b4f736ff9182fce5873a4efd6d02dc33329d7bc743f613e593ab")
        self.write(self.base, xml)
        self.assertEqual(self.inspect(self.base), (1, 2, 8, 4, 1))


if __name__ == "__main__":
    unittest.main()
