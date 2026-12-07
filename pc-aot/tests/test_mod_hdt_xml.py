"""Verify the default HDT PE system and the loose XML selected by a MOD profile."""
import hashlib
import os
from pathlib import Path
import shlex
import shutil
import struct
import subprocess
import xml.etree.ElementTree as ET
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


BONES = ["NPC L PreBreast", "NPC R PreBreast", "NPC L PreButt", "NPC R PreButt",
         "NPC L Breast", "NPC R Breast", "NPC L Butt", "NPC R Butt"]
SKELETON = "meshes/actors/character/character assets/skeleton.nif"
FEMALE_SKELETON = "meshes/actors/character/character assets female/skeleton_female.nif"
CENTERS = [(0, 0, 0)] * 4 + [(0, 2, 0)] * 2 + [(0, -2, 0)] * 2
RZ = (0, -1, 0, 1, 0, 0, 0, 0, 1)
RX = (1, 0, 0, 0, 0, -1, 0, 1, 0)


def default_motion_system():
    def param(parent, name, value="", **attrs):
        node = ET.SubElement(parent, "hkparam", name=name, **attrs)
        node.text = value
        return node

    root = ET.fromstring(SYSTEM)
    section = root.find("hksection")
    system = section.find("hkobject[@name='#s']")
    param_bodies = system.find("hkparam[@name='rigidBodies']")
    param_bodies.text = " ".join(f"#body{i}" for i in range(8))
    param_bodies.set("numelements", "8")
    param_pairs = system.find("hkparam[@name='constraints']")
    param_pairs.text = " ".join(f"#pair{i}" for i in range(4))
    param_pairs.set("numelements", "4")
    for i, (name, vector) in enumerate(zip(BONES, CENTERS, strict=True)):
        body = ET.SubElement(section, "hkobject", {"name": f"#body{i}", "class": "hkpRigidBody"})
        param(body, "name", name)
        motion = ET.SubElement(param(body, "motion"), "hkobject")
        state = ET.SubElement(param(motion, "motionState"), "hkobject")
        param(state, "transform", "(1 0 0)(0 1 0)(0 0 1)(0 0 0)")
        sweep = ET.SubElement(param(state, "sweptTransform"), "hkobject")
        for field in ("centerOfMass0", "centerOfMass1", "centerOfMassLocal"):
            param(sweep, field, "(%d %d %d 0)" % vector)
        for field in ("rotation0", "rotation1"):
            param(sweep, field, "(0 0 0 1)")
    for i in range(4):
        pair = ET.SubElement(section, "hkobject", {"name": f"#pair{i}", "class": "hkpConstraintInstance"})
        param(pair, "entities", f"#body{i + 4} #body{i}")
        param(pair, "data", "#generic")
    ET.SubElement(section, "hkobject", {"name": "#generic", "class": "hkpGenericConstraintData"})
    return ET.tostring(root)



def binding_xml():
    return SYSTEM.replace(b' #a ', b' #a #b ').replace(b'numelements="1"', b'numelements="2"').replace(
        b'numelements="0"></hkparam>', b'numelements="1"> #pair </hkparam>').replace(
        b'<hkobject name="#a" class="hkpRigidBody"/>',
        b'<hkobject name="#a" class="hkpRigidBody"><hkparam name="name">A</hkparam></hkobject>'
        b'<hkobject name="#b" class="hkpRigidBody"><hkparam name="name">B</hkparam></hkobject>'
        b'<hkobject name="#pair" class="hkpConstraintInstance"><hkparam name="entities">#b #a</hkparam>'
        b'<hkparam name="data">#constraint</hkparam></hkobject><hkobject name="#constraint" class="hkpGenericConstraintData"/>'
    )


def mass_center_field(vector):
    return (b'<hkparam name="motion"><hkobject><hkparam name="motionState"><hkobject>'
            b'<hkparam name="sweptTransform"><hkobject><hkparam name="centerOfMassLocal">' + vector +
            b'</hkparam></hkobject></hkparam></hkobject></hkparam></hkobject></hkparam>')


def skeleton(names, children, poses=None):
    # Construct a classic file with one NiNode per name and an unreachable
    # "B" in the string table even if the node tree doesn't contain it.
    strings = [s.encode() for s in [*names, "B"]]
    blocks = []
    for index, refs in enumerate(children):
        local = bytes(52) if poses is None else struct.pack("<13f", *poses[index])
        blocks.append(struct.pack("<IIiI", index, 0, -1, 0) + local +
                      struct.pack("<iI", -1, len(refs)) + b"".join(struct.pack("<I", r) for r in refs) +
                      struct.pack("<I", 0))
    header = b"Gamebryo File Format, Version 20.2.0.7\n" + struct.pack("<IBIII", 0x14020007, 1, 12, len(blocks), 83)
    header += bytes(3) + struct.pack("<HI", 1, 6) + b"NiNode" + bytes(2 * len(blocks))
    header += b"".join(struct.pack("<I", len(b)) for b in blocks)
    header += struct.pack("<II", len(strings), max(map(len, strings)))
    header += b"".join(struct.pack("<I", len(s)) + s for s in strings) + bytes(4)
    return header + b"".join(blocks) + struct.pack("<II", 1, 0)


def nif_rest_positions(data):
    """Independent homogeneous-matrix reference for the two owned skeletons."""
    offset = data.index(b"\n") + 1

    def read(schema):
        nonlocal offset
        buf = struct.Struct("<" + schema)
        fields = buf.unpack_from(data, offset)
        offset += buf.size
        return fields

    def raw(length):
        nonlocal offset
        chunk = data[offset:offset + length]
        offset += length
        return chunk

    version, endian, user, blocks, bethesda = read("IBIII")
    assert (version, endian, user, bethesda) == (0x14020007, 1, 12, 83)
    for _ in range(3):
        raw(read("B")[0])
    types = [raw(read("I")[0]) for _ in range(read("H")[0])]
    indices = read(f"{blocks}H")
    sizes = read(f"{blocks}I")
    strings_count, _ = read("II")
    strings = [raw(read("I")[0]) for _ in range(strings_count)]
    raw(4 * read("I")[0])
    chunks = [raw(size) for size in sizes]
    roots, root = read("II")
    assert roots == 1 and offset == len(data)
    positions = {}

    def visit(index, parent):
        if types[indices[index] & 0x7fff] not in (b"NiNode", b"BSFadeNode"):
            return
        block = chunks[index]
        name_id, extras = struct.unpack_from("<II", block)
        start = 16 + extras * 4
        x, y, z, *axes, scale = struct.unpack_from("<13f", block, start)
        local = [[value * scale for value in axes[i * 3:i * 3 + 3]] + [t]
                 for i, t in enumerate((x, y, z))] + [[0, 0, 0, 1]]
        world = [[sum(a * b for a, b in zip(row, column, strict=True))
                  for column in zip(*local)] for row in parent]
        name = strings[name_id].decode("ascii") if name_id != 0xffffffff else None
        if name in BONES:
            assert name not in positions
            original = (0, 0, 0, 1)
            shifted = (*CENTERS[BONES.index(name)], 1)
            positions[name] = tuple(sum(a * b for a, b in zip(row, vector, strict=True)) * 0.01425
                                    for vector in (original, shifted) for row in world[:3])
        count, = struct.unpack_from("<I", block, start + 56)
        for child in struct.unpack_from(f"<{count}I", block, start + 60):
            if child != 0xffffffff:
                visit(child, world)

    visit(root, [[float(i == j) for j in range(4)] for i in range(4)])
    return [positions[name] for name in BONES]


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
                        PORT / "mod_plugins.c", PORT / "mesh_opt_core.c", PORT / "bsa_classic.c",
                        VM / "classic_pex.c", *xml, "-lm", "-lz", "-o", cls.binary], check=True)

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

    def diagnostics(self, *roots):
        result = subprocess.run([self.binary, "--diagnostics", *roots], capture_output=True,
                                text=True, timeout=10, check=True)
        return [line for line in result.stderr.splitlines() if line.startswith("IOS_HDT_")]

    def test_diagnostics_follow_winning_files_and_only_report_confirmed_placements(self):
        self.assertEqual(self.diagnostics(self.base), ["IOS_HDT_XML schema=1 result=absent"])
        self.write(self.base, b"not XML")
        self.assertEqual(self.diagnostics(self.base), ["IOS_HDT_XML schema=1 result=invalid"])
        self.write(self.base, b"<hdtSkinnedMesh/>")
        self.assertEqual(self.diagnostics(self.base), ["IOS_HDT_XML schema=1 result=unrecognized"])
        self.write(self.base, SYSTEM)
        self.assertEqual(self.diagnostics(self.base), ["IOS_HDT_XML schema=1 result=unbound"])
        self.write(self.base, default_motion_system())
        self.assertEqual(self.diagnostics(self.base), [
            "IOS_HDT_XML schema=1 result=bound",
            "IOS_HDT_REST schema=1 sex=male source=unresolved pose=unreadable matched_bones=0 matched_pairs=0",
            "IOS_HDT_REST schema=1 sex=female source=unresolved pose=unreadable matched_bones=0 matched_pairs=0"])
        self.write(self.base, skeleton(["A"], [[]]), SKELETON)
        self.assertIn("IOS_HDT_REST schema=1 sex=male source=loose pose=unconfirmed "
                      "matched_bones=0 matched_pairs=0", self.diagnostics(self.base))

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
        self.assertEqual(self.diagnostics(self.base, override), ["IOS_HDT_XML schema=1 result=unreadable"])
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

    def bindings(self, *roots):
        return subprocess.check_output([self.binary, "--bindings", *roots], text=True, timeout=60).splitlines()[1:]

    def test_xml_endpoints_and_scoped_reachable_skeleton_nodes(self):
        self.write(self.base, binding_xml())
        self.write(self.base, skeleton(["root", "A", "B"], [[1, 2], [], []]), SKELETON.upper())
        self.assertEqual(self.bindings(self.base), ["body A 1 0", "body B 1 0", "pair 1 0",
                                                   "skeleton 0 1 1 2 1", "skeleton 1 0 0 0 0"])
        override = self.root / "override"
        for names, children, expected in [
            (["root", "A", "B"], [[1], [], []], ["body A 1 0", "body B 0 0", "pair 1 0", "skeleton 0 1 1 1 0"]),
            (["A", "B", "B"], [[1, 2], [], []], ["body A 1 0", "body B 2 0", "pair 1 0", "skeleton 0 1 1 1 0"]),
            (["A", "b"], [[1], []], ["body A 1 0", "body B 0 0", "pair 1 0", "skeleton 0 1 1 1 0"]),
        ]:
            with self.subTest(names=names, children=children):
                self.write(override, skeleton(names, children), SKELETON)
                self.assertEqual(self.bindings(self.base, override)[:4], expected)
        for bad in [skeleton(["A", "B"], [[1], [0]]), skeleton(["A"], [[17]]), b"broken",
                    skeleton(["A", "B"], [[1, 1], []]), skeleton(["A"], [[]])[:-2],
                    skeleton(["A"], [[]]).replace(b"NiNode", b"XxNode")]:
            self.write(override, bad, SKELETON)
            self.assertEqual(self.bindings(self.base, override)[3], "skeleton 0 1 0 0 0")

    def starts(self, *roots):
        return subprocess.check_output([self.binary, "--starts", *roots], text=True, timeout=60).splitlines()[1:]

    def check_starts(self, lines, sex, expected):
        rows = [line.split() for line in lines if line.startswith(f"start {sex} ")]
        self.assertIn(f"starts {sex} 1", lines)
        self.assertEqual(len(rows), len(expected))
        for i, (row, target) in enumerate(zip(rows, expected, strict=True)):
            self.assertEqual(row[:3], ["start", str(sex), str(i)])
            for actual, ref in zip(map(float, row[3:]), target, strict=True):
                self.assertAlmostEqual(actual, ref, places=5)

    def test_rest_poses_compose_axes_translation_and_scale(self):
        self.write(self.base, default_motion_system())
        names = ["root", *BONES]
        children = [list(range(1, 9)), *([[]] * 8)]
        poses = [(10, 20, 30, *RZ, 2)]
        poses += [(-i, i + 1, 0, *RX, 0.5) for i in range(8)]
        self.write(self.base, skeleton(names, children, poses), SKELETON)
        female_poses = [(-10, 20, -30, *RX, 1)] + [(i, -i, 1, *RZ, 2) for i in range(8)]
        self.write(self.base, skeleton(names, children, female_poses), FEMALE_SKELETON)
        result = self.starts(self.base)

        def expected(sex):
            for i, (_, local_y, _) in enumerate(CENTERS):
                if sex:
                    row = (-10 + i, 19, -30 - i, -10 + i - 2 * local_y, 19, -30 - i)
                else:
                    row = (8 - 2*i, 20 - 2*i, 30, 8 - 2*i, 20 - 2*i, 30 + local_y)
                yield tuple(value * 0.01425 for value in row)

        self.check_starts(result, 0, list(expected(0)))
        self.check_starts(result, 1, list(expected(1)))

        pose_changed = poses.copy()
        pose_changed[1] = (0, 0, 0, -1, 0, 0, 0, 1, 0, 0, 0, 1, 1)
        variants = [
            (skeleton(names, children, pose_changed), "skeleton 0 1 1 8 4"),
            (skeleton(names[:-1], [list(range(1, 8)), *([[]] * 7)], poses[:-1]), "skeleton 0 1 1 7 3"),
            (skeleton([*names, BONES[-1]], [list(range(1, 10)), *([[]] * 9)], [*poses, poses[-1]]),
             "skeleton 0 1 1 7 3"),
            (skeleton(names, [children[0], [0], *children[2:]], poses), "skeleton 0 1 0 0 0"),
        ]
        for data, counts in variants:
            with self.subTest(counts=counts):
                self.write(self.base, data, SKELETON)
                result = self.starts(self.base)
                self.assertIn(counts, result)
                self.assertIn("starts 0 0", result)
                self.check_starts(result, 1, list(expected(1)))

        self.write(self.base, skeleton(names, children, poses), SKELETON)
        xml = default_motion_system()
        for change in [xml.replace(b"#body4 #body0", b"#body5 #body0"),
                       xml.replace(b"(1 0 0)(0 1 0)(0 0 1)(0 0 0)", b"(1 0 0)(0 1 0)(0 0 1)(1 0 0)", 1),
                       xml.replace(b'name="centerOfMass1">(0 0 0 0)', b'name="centerOfMass1">(1 0 0 0)', 1)]:
            self.write(self.base, change)
            result = self.starts(self.base)
            self.assertIn("skeleton 0 1 1 8 4", result)
            self.assertIn("starts 0 0", result)
            self.assertIn("starts 1 0", result)

    @unittest.skipUnless(os.environ.get("SKYRIM_TEST_OWNED_HDT_7Z") and os.environ.get("SKYRIM_TEST_OWNED_ECE_7Z"),
                         "owner HDT PE and ECE XPMSE skeletons unavailable")
    def test_owned_ece_xpmse_male_and_female_rest_poses(self):
        self.write(self.base, subprocess.check_output(
            ["7z", "x", "-so", os.environ["SKYRIM_TEST_OWNED_HDT_7Z"], "-ir!hdtPhysicsExtensionsDefaultBBP.xml"]))
        expected = []
        for member, location in (("character assets/skeleton.nif", SKELETON),
                                 ("character assets female/skeleton_female.nif", FEMALE_SKELETON)):
            archive_path = f"EnhancedCharacterEdit/Option - Skeleton XPMSE/Meshes/actors/character/{member}"
            data = subprocess.check_output(["7z", "x", "-so", os.environ["SKYRIM_TEST_OWNED_ECE_7Z"], archive_path])
            self.write(self.base, data, location)
            expected.append(nif_rest_positions(data))
        result = self.starts(self.base)
        self.assertIn("skeleton 0 1 1 8 4", result)
        self.assertIn("skeleton 1 1 1 8 4", result)
        self.assertEqual(self.diagnostics(self.base), ["IOS_HDT_XML schema=1 result=bound"] + [
            f"IOS_HDT_REST schema=1 sex={sex} source=loose pose=calculated matched_bones=8 matched_pairs=4"
            for sex in ("male", "female")])
        for sex, rows in enumerate(expected):
            self.check_starts(result, sex, rows)

    def test_unverifiable_xml_keeps_counts_only(self):
        xml = binding_xml()
        for bad in [xml.replace(b"#b #a", b"#b #unused"), xml.replace(b"#b #a", b"#a #a"),
                    xml.replace(b"#b #a", b"#a"), xml.replace(b"#b #a", b"#b #a #b"),
                    xml.replace(b"#a #b ", b"#a #a "), xml.replace(b">A</hkparam>", b"><b>A</b></hkparam>"),
                    xml.replace(b">A</hkparam>", b">A</hkparam><hkparam name=\"name\">X</hkparam>"),
                    xml.replace(b"hkpGenericConstraintData", b"unknown"), xml.replace(b">B<", b">" + b"X"*160 + b"<")]:
            self.write(self.base, bad)
            self.assertEqual(self.inspect(self.base), (1, 2, 2, 1, 1))
            self.assertEqual(self.bindings(self.base), [])

    @unittest.skipUnless(os.environ.get("SKYRIM_TEST_OWNED_HDT_7Z"), "owner HDT PE 14.28 archive unavailable")
    def test_owned_default_xml(self):
        archive = os.environ["SKYRIM_TEST_OWNED_HDT_7Z"]
        xml = subprocess.check_output(["7z", "x", "-so", archive, "-ir!hdtPhysicsExtensionsDefaultBBP.xml"])
        self.assertEqual(hashlib.sha256(xml).hexdigest(),
                         "ada055e469a3b4f736ff9182fce5873a4efd6d02dc33329d7bc743f613e593ab")
        self.write(self.base, xml)
        self.assertEqual(self.inspect(self.base), (1, 2, 8, 4, 1))
        root = ET.fromstring(xml)
        entries = {n.attrib["name"]: n for n in root.findall("./hksection/hkobject")}
        system = entries[root.attrib["toplevelobject"]]
        refs = system.find("hkparam[@name='rigidBodies']").text.split()
        names = [entries[r].find("hkparam[@name='name']").text for r in refs]
        self.assertEqual(names, BONES)
        constraint_ids = system.find("hkparam[@name='constraints']").text.split()
        pairs = [[refs.index(r) for r in entries[c].find("hkparam[@name='entities']").text.split()] for c in constraint_ids]
        self.assertEqual(pairs, [[4, 0], [5, 1], [6, 2], [7, 3]])
        expected = ["body " + n + " 0 0" for n in names] + [f"pair {a} {b}" for a, b in pairs]
        self.assertEqual(self.bindings(self.base)[:-2], expected)

        vectors = CENTERS
        for ref, vector in zip(refs, vectors, strict=True):
            motion = entries[ref].find("hkparam[@name='motion']/hkobject")
            state = motion.find("hkparam[@name='motionState']/hkobject")
            swept = state.find("hkparam[@name='sweptTransform']/hkobject")
            transform = state.find("hkparam[@name='transform']").text
            self.assertEqual(tuple(map(float, transform.replace("(", " ").replace(")", " ").split())),
                             (1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0))
            for field in ("centerOfMassLocal", "centerOfMass1"):
                self.assertEqual(tuple(map(float, swept.find(f"hkparam[@name='{field}']").text.strip("()").split())),
                                 (*vector, 0))
        self.assertEqual([record[:3] for record in self.centers()], vectors)
        positions = [(10, 20, 30), (-40, 50, 60)] * 2
        positions += [(7, 20, 30), (-40, 50, 61.5), (13, 20, 30), (-40, 50, 58.5)]
        self.check_positions(positions)

    def centers(self):
        lines = subprocess.check_output([self.binary, "--centers", self.base], text=True).splitlines()[1:]
        if lines == ["centers 0"]:
            return []
        self.assertEqual(lines[0], "centers 1")
        records = []
        for i, line in enumerate(lines[1:]):
            kind, index, *fields = line.split()
            self.assertEqual((kind, index, len(fields)), ("center", str(i), 9))
            records.append(tuple(map(float, fields)))
        return records

    def check_positions(self, positions):
        for i, (record, expected) in enumerate(zip(self.centers(), positions, strict=True)):
            origin = (10, 20, 30) if i % 2 == 0 else (-40, 50, 60)
            for actual, reference in zip(record[3:], (*origin, *expected), strict=True):
                self.assertAlmostEqual(actual, reference * 0.01425, places=6)

    def test_authored_centers_preserve_axes_and_use_each_bone_scale(self):
        template = binding_xml()
        for label, vector in ((b"A", b"( -4.5 2 +3 0)"), (b"B", b"(3 -4 5 0.0 )")):
            field = b'<hkparam name="name">' + label + b'</hkparam>'
            template = template.replace(field, field + mass_center_field(vector))
        self.write(self.base, template)
        self.assertEqual([record[:3] for record in self.centers()], [(-4.5, 2, 3), (3, -4, 5)])
        self.check_positions([(7, 13.25, 34.5), (-37.75, 46.25, 57)])
        for bad in (b"(-4.5, 2 3 0)", b"(1 2 3 4)", b"(1 2 nan 0)", b"(1 2 3 0) (0 0 0 0)",
                    b"(1 2 3)", b"(1 2 3-0)", b"(1 2 3 0.0000000001)", b"<hkobject/>"):
            with self.subTest(vector=bad):
                self.write(self.base, template.replace(b"( -4.5 2 +3 0)", bad))
                self.assertEqual(self.centers(), [])
                self.assertEqual(self.inspect(self.base), (1, 2, 2, 1, 1))
        field = mass_center_field(b"( -4.5 2 +3 0)")
        self.write(self.base, template.replace(field, field + field))
        self.assertEqual(self.centers(), [])

    @unittest.skipUnless(os.environ.get("SKYRIM_TEST_OWNED_HDT_7Z") and os.environ.get("SKYRIM_TEST_SKYRIM_ESM"),
                         "owner HDT and classic original mesh archive unavailable")
    def test_owned_female_and_male_archived_skeletons(self):
        archive = os.environ["SKYRIM_TEST_OWNED_HDT_7Z"]
        self.write(self.base, subprocess.check_output(["7z", "x", "-so", archive, "-ir!hdtPhysicsExtensionsDefaultBBP.xml"]))
        original = Path(os.environ["SKYRIM_TEST_SKYRIM_ESM"]).parent
        actual = self.bindings(original, self.base)
        self.assertEqual(actual[:8], ["body " + n + " 0 0" for n in BONES])
        self.assertEqual(actual[-2:], ["skeleton 0 2 1 0 0", "skeleton 1 2 1 0 0"])
        self.assertEqual(self.starts(original, self.base)[-2:], ["starts 0 0", "starts 1 0"])
        self.assertEqual(self.diagnostics(original, self.base), ["IOS_HDT_XML schema=1 result=bound"] + [
            f"IOS_HDT_REST schema=1 sex={sex} source=original_bsa pose=unconfirmed matched_bones=0 matched_pairs=0"
            for sex in ("male", "female")])
        self.write(self.base, b"broken", SKELETON)
        self.assertEqual(self.bindings(original, self.base)[-2:], ["skeleton 0 1 0 0 0", "skeleton 1 2 1 0 0"])
        self.assertIn("IOS_HDT_REST schema=1 sex=male source=loose pose=unreadable matched_bones=0 matched_pairs=0",
                      self.diagnostics(original, self.base))



if __name__ == "__main__":
    unittest.main()
