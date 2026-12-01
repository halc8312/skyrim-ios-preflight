"""Read-only recovery of existing v2 meshes, using small authored classic NIFs/BSAs."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

import test_mesh_opt2 as vertex_fixtures
from test_mesh_pack import ROOT, PORT, SHAPES, SVERT, compiler, opaque_nif, write_bsa, zlib_flags


class MeshRecoveryTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cc = compiler(cls)
        cls.tmp = tempfile.TemporaryDirectory(prefix="mesh-recovery-")
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.cli = Path(cls.tmp.name) / "verify"
        flags = ["-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-pthread"]
        if os.environ.get("SKYRIM_TEST_SANITIZERS") == "1":
            flags += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
        subprocess.run([cc, *flags, "-I", str(PORT), str(ROOT / "tests/native/mesh_recovery_cli.c"),
                        *(str(PORT / f) for f in ("mesh_pack.c", "bsa_classic.c", "mesh_opt_core.c", "mesh_opt_verify.c")),
                        *zlib_flags(cc), "-lm", "-o", str(cls.cli)], check=True, timeout=240)

    def setUp(self):
        temp = tempfile.TemporaryDirectory(dir=self.tmp.name)
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.output = self.root / "Data"
        self.base = self.root / "base.bsa"
        self.update = self.root / "update.bsa"
        self.name = "meshes/props/shared.nif"
        self.targets = SHAPES | SVERT
        self.base_asset = opaque_nif(23, 14)[0]
        self.update_asset = opaque_nif(11, 13)[0]
        write_bsa(self.base, {self.name: self.base_asset})
        write_bsa(self.update, {self.name: self.update_asset}, compress=True)

    def invoke(self, mode, count, size, *archives):
        return subprocess.run([str(self.cli), mode, str(self.output), str(self.targets), str(count), str(size),
                               *map(str, archives)], text=True, capture_output=True, check=True, timeout=30).stdout.strip()

    def build(self, *archives):
        self.invoke("generate", 0, 0, *archives)
        output = self.output / self.name
        self.assertTrue(output.is_file())
        return output

    def test_winning_source_and_counts(self):
        output = self.build(self.base, self.update)
        contents = output.read_bytes()
        n = len(contents)
        stamp = output.stat().st_mtime_ns
        self.assertEqual(self.invoke("verify", 1, n, self.base, self.update), "1")
        self.assertEqual(self.invoke("verify", 1, n, self.update, self.base), "0")
        self.assertEqual(self.invoke("verify", 2, n, self.base, self.update), "0")
        self.assertEqual(self.invoke("verify", 1, n - 1, self.base, self.update), "0")
        self.assertEqual(self.invoke("verify", 1, n + 1, self.base, self.update), "0")
        self.assertEqual(self.invoke("verify", 1, n, self.root / "absent"), "-1")
        self.assertEqual((output.read_bytes(), output.stat().st_mtime_ns), (contents, stamp))
        output.write_bytes(contents[:-1] + bytes([contents[-1] ^ 1]))
        self.assertEqual(self.invoke("verify", 1, n, self.base, self.update), "0")
        output.unlink()
        self.assertEqual(self.invoke("verify", 1, n, self.base, self.update), "0")

    def test_source_footer_change_and_exact_original(self):
        output = self.build(self.base)
        initial = output.read_bytes()
        size = len(initial)
        source = self.base_asset
        write_bsa(self.base, {self.name: source[:-1] + bytes([source[-1] ^ 1])})
        self.assertEqual(self.invoke("verify", 1, size, self.base), "0")
        self.assertEqual(output.read_bytes(), initial)
        write_bsa(self.base, {self.name: initial})
        self.assertEqual(self.invoke("verify", 1, size, self.base), "1")
        output.write_bytes(b"bad")
        write_bsa(self.base, {self.name: b"bad"})
        self.assertEqual(self.invoke("verify", 1, 3, self.base), "0")

    def test_merge_cannot_hide_changed_parent_metadata(self):
        self.targets = vertex_fixtures.ALL | vertex_fixtures.MERGE
        blob, children, _ = vertex_fixtures.MergeTests.merge_nif(None, count=3)
        write_bsa(self.base, {self.name: blob})
        output = self.build(self.base)
        size = output.stat().st_size
        self.assertEqual(vertex_fixtures.MergeTests.children(None, output.read_bytes()), [children[0]])
        self.assertEqual(self.invoke("verify", 1, size, self.base), "1")
        node = vertex_fixtures.node_block(children)
        at = blob.rindex(node) + 16   # parent transform, outside the child table
        changed = blob[:at] + bytes([blob[at] ^ 1]) + blob[at + 1:]
        write_bsa(self.base, {self.name: changed})
        self.assertEqual(self.invoke("verify", 1, size, self.base), "0")

    def test_new_morph_companion_protects_original_vertex_ids(self):
        output = self.build(self.base)
        n = output.stat().st_size
        write_bsa(self.update, {"meshes/props/shared.tri": b"morph"})
        self.assertEqual(self.invoke("verify", 1, n, self.base), "1")
        self.assertEqual(self.invoke("verify", 1, n, self.base, self.update), "0")
        shutil.rmtree(self.output)
        protected = self.build(self.base, self.update)
        self.assertEqual(self.invoke("verify", 1, protected.stat().st_size, self.base, self.update), "1")

    def test_rejects_unknown_entries_and_links(self):
        output = self.build(self.base)
        n = output.stat().st_size
        other = output.with_name("extra.nif")
        output.rename(other)
        self.assertEqual(self.invoke("verify", 1, n, self.base), "0")
        other.rename(output)
        unused = self.output / "unused.txt"
        unused.write_text("x")
        self.assertEqual(self.invoke("verify", 1, n, self.base), "0")
        unused.unlink()
        external = self.root / "outside.nif"
        output.rename(external)
        output.symlink_to(external)
        self.assertEqual(self.invoke("verify", 1, n, self.base), "0")
        output.unlink()
        directory = self.output / "meshes"
        directory.rename(self.root / "outside")
        directory.symlink_to(self.root / "outside", target_is_directory=True)
        self.assertEqual(self.invoke("verify", 1, n, self.base), "0")
