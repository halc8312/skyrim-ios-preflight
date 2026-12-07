"""Exercise the actual ECE menu bridge on a private, authored guest scene."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

from test_mod_ece_face_preview import IDS
from test_mod_ece_profile import COMMON, FACE, RACE, SLIDERS

ROOT = Path(__file__).resolve().parents[1]
PORT = ROOT / "ios/runtime-port"
APPLY = ROOT / "experiments/classic-racemenu-apply"
SLOT = (b"# CharacterMakingExtender face data\n# character race: Nord\n"
        b"# version: 2.0\n# 'uniqueID, value' pair\n12, 0.75\n")
# Source metadata and actual vanilla race/head records in a bound menu.
RACES = {
    "breton": ("Breton", 0x13741, 0x51621), "imperial": ("Imperial", 0x13744, 0x5161d),
    "redguard": ("Redguard", 0x13748, 0x51622), "nordvampire": ("Nord", 0x88794, 0x51623),
    "darkelf": ("Dark Elf", 0x13742, 0x5161c), "highelf": ("High Elf", 0x13743, 0x5161e),
    "woodelf": ("Wood Elf", 0x13749, 0x5161f), "orc": ("Orc", 0x13747, 0x5161b),
    "wrong_source": ("Nord", 0x13741, 0x51621), "wrong_head": ("Breton", 0x13741, 0x51623),
    "ygnord": ("YgNord", 0x07002894, 0x07002893),
    "ygnord_vampire": ("YgNord", 0x050038bb, 0x05002893),
    "wrong_plugin": ("YgNord", 0x07002894, 0x07002893),
    "wrong_winner": ("YgNord", 0x07002894, 0x07002893),
    "wrong_path": ("Breton", 0x13741, 0x51621),
}
MALE_HEADS = dict(breton=0x51633, imperial=0x51630, redguard=0x5162e, nordvampire=0x5162f,
                  darkelf=0x5162c, highelf=0x5162d, woodelf=0x5162b, orc=0x5162a)
RT = """#pragma once
#include <stdint.h>
#define GUEST_VA_END 0x1C00000u
typedef struct CPU { uint32_t r[8], fs_base; } CPU;
extern uint8_t *MEM;
CPU *rt_current_cpu(void);
uint32_t rt_invoke(CPU *, uint32_t, int, const uint32_t *);
"""


@unittest.skipUnless(os.name == "posix", "Requires POSIX directory descriptors and pthreads")
class EceLiveTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cc = shutil.which(os.environ.get("CC", "cc"))
        if not cc:
            raise unittest.SkipTest("No host C compiler")
        tmp = tempfile.TemporaryDirectory(prefix="ece-live-")
        cls.addClassCleanup(tmp.cleanup)
        build = Path(tmp.name)
        (build / "rt.h").write_text(RT, encoding="ascii")
        (build / "x86.h").write_text('#include "rt.h"\n', encoding="ascii")
        (build / "rt_table.h").write_text("typedef struct FnEntry FnEntry;\n", encoding="ascii")
        cls.driver = build / "ece-live"
        flags = ["-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-pthread", "-DSKYRIM_ECE_QUEST_EDIT_TEST",
                 "-I", build, "-I", PORT, "-I", APPLY, "-I", ROOT / "ios/private-abi",
                 "-I", APPLY.parent / "fuz-voice", "-ffunction-sections", "-fdata-sections",
                 "-Wl,-dead_strip" if sys.platform == "darwin" else "-Wl,--gc-sections"]
        if os.environ.get("SKYRIM_TEST_SANITIZERS") == "1":
            flags += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"]
            if sys.platform.startswith("linux"):
                flags += ["-fno-pie", "-no-pie"]
        files = [PORT / (name + ".c") for name in (
            "classic_vm_epoch", "mod_ece_quest_replay", "mod_ece_named_parts", "mod_ece_quest", "mod_ece_live", "mod_ece_menu", "mod_ece_request", "mod_ece_profile", "mod_ece_slot", "mod_racemenu_preset", "mod_ece_trial", "mod_deploy")]
        files += [APPLY / (name + ".c") for name in ("ece_extra_preview", "ece_tri_file", "ece_quest_face", "ece_vertex_record", "ece_slot_vertices", "ece_nose_edit", "ece_nose_preview", "ece_tri_lease", "ece_stock_pairs")]
        subprocess.run([cc, *flags, ROOT / "tests/native/test_mod_ece_live.c", *files,
                        "-lm", "-o", cls.driver], check=True, timeout=60)

    def run_cases(self, mode, cases):
        for case in cases.split():
            with self.subTest(case=case), tempfile.TemporaryDirectory(prefix="ece-trial-") as tmp:
                copy_for_race = case.endswith("_from_jslot")
                case = case.removesuffix("_from_jslot")
                root = Path(tmp)
                imported = root / "profile/Documents/My Games/Skyrim/CME_save/_1_commonTriRaces.slot"
                bundled = root / "Data/meshes/CharacterMakingExtender/Presets/Nordpreset1.slot"
                imported.parent.mkdir(parents=True)
                bundled.parent.mkdir(parents=True)
                preset = SLOT
                if case.startswith("world_named"):
                    inputs=Path(os.environ["SKYRIM_TEST_ECE_DEFAULT_DATA"])
                    male=case.endswith("_male")
                    group=next((g for g in ("Elf","Orc") if g.lower() in case),"Human")
                    head=FACE.with_name("maleHeadCustomizations.tri") if male else FACE
                    suffix="Male" if male else "Female"
                    paths=[RACE,head,COMMON/f"{group}Races_Slider.ini"]+[COMMON/name for name in (
                        f"baseHead{suffix}.tri",f"CME_Head{suffix}.tri","ECE_HeadMale.tri" if male else "ECEHeadFemale.tri",
                        f"RANs_Head{suffix}.tri",suffix.lower()+"head.tri")]
                    for relative in paths:
                        source=inputs
                        for component in relative.parts:
                            source,=[p for p in source.iterdir() if p.name.lower()==component.lower()]
                        dest=root/"Data"/relative
                        dest.parent.mkdir(parents=True,exist_ok=True)
                        shutil.copyfile(source,dest)
                    if case=="world_named_step":
                        (root/"Data"/RACE.parent/"SliderScale.ini").write_bytes(Path(os.environ["SKYRIM_TEST_ECE_SCALE_AND_STEP"]).read_bytes())
                    if case=="world_named_bad_option":
                        (root/"Data"/RACE.parent/"SliderScale.ini").write_bytes(b"sliderScale=2\n")
                    if case in ("world_named_x2","world_named_limited"):
                        (root/"Data"/RACE.parent/"SliderScale.ini").write_bytes(b"#\r\n\r\nsliderScale=2\r\n\r\n")
                    def oracle(tripath,positive_name,negative_name):
                        tri=tripath.read_bytes()
                        h=struct.unpack_from("<8s14I",tri)
                        n=h[1]*3
                        offset=64+h[1]*12+h[2]*24+h[6]*8
                        found={}
                        for _ in range(h[8]):
                            length,=struct.unpack_from("<I",tri,offset)
                            key=tri[offset+4:offset+3+length].decode("ascii").lower()
                            scale,*raw=struct.unpack_from(f"<f{n}h",tri,offset+4+length)
                            found[key]=(scale,raw)
                            offset+=8+length+2*n
                        def f32(x):
                            return struct.unpack("<f",struct.pack("<f",x))[0]
                        right,up=found[positive_name]
                        left,down=(0.,[0]*n) if negative_name is None else found[negative_name]
                        positive=[f32(x*f32(right*.5)) for x in up]
                        negative=[f32(f32(y-x*f32(right*.5))+z*f32(left*(1.5 if case in ("world_named_x2","world_named_step") else .5))) for x,y,z in zip(up,positive,down)]
                        return tri,struct.pack(f"<{n*2}f",*positive,*negative)
                    tri,expected=oracle(root/"Data"/COMMON/("RANs_HeadMale.tri" if male else "CME_HeadFemale.tri"),
                        "rans_foreheadforward" if male else "cme_nosedownward","rans_foreheadback" if male else "cme_noseupward")
                    (root/"named-expected").write_bytes(expected)
                    if "eye" in case:
                        (root/"named-expected").write_bytes(bytes(2*996*3*4))
                        names=("eyesfemalechargen.tri","baseEyesFemale.tri","CME_EyesFemale.tri",
                            "ECEEyesFemale.tri","RANs_EyesFemale.tri","eyesfemale.tri")
                        for j,name in enumerate(names):
                            source=next(p for p in inputs.rglob("*.tri") if p.name.lower()==name.lower())
                            dest=root/"Data"/(COMMON if j else FACE.parent)/name
                            dest.parent.mkdir(parents=True,exist_ok=True)
                            shutil.copyfile(source,dest)
                        _,eyes=oracle(root/"Data"/COMMON/"CME_EyesFemale.tri","cme_eyeballbig","cme_eyeballsmall")
                        (root/"mouth-expected").write_bytes(eyes)
                    if "multipart" in case:
                        names=("mouthhumanfchargen.tri","baseMouthhumanFemale.tri","CME_MouthhumanFemale.tri",
                            "ECEMouthhumanFemale.tri","RANs_MouthhumanFemale.tri","mouthhumanf.tri")
                        for j,name in enumerate(names):
                            source=next(p for p in inputs.rglob("*.tri") if p.name.lower()==name.lower() and
                                (j!=0 or p.parent.name.lower()=="mouth"))
                            dest=root/"Data"/(FACE.parent/"mouth" if not j else COMMON)/name
                            dest.parent.mkdir(parents=True,exist_ok=True)
                            shutil.copyfile(source,dest)
                        source=root/"Data"/COMMON/"CME_MouthhumanFemale.tri"
                        _,mouth=oracle(source,"cme_nosedownward",None)
                        (root/"mouth-expected").write_bytes(mouth)
                        if case.endswith("_tampered"):
                            source.write_bytes(source.read_bytes()[:-1]+b"x")
                    if case=="world_named_bad_source":
                        dest=root/"Data"/COMMON/"CME_HeadFemale.tri"
                        dest.write_bytes(tri[:-1]+bytes([tri[-1]^1]))
                if case.startswith("face_"):
                    fields = (IDS[0], IDS[1], IDS[4]) if case == "face_sparse" else IDS
                    preset = SLOT[:SLOT.rfind(b"12,")] + b"".join(f"{field}, 0.75\n".encode() for field in fields)
                if case.startswith("face_vertex"):
                    preset += b"-800, 996\n800, 0\n-10000, 16678783\n"
                race_id = head_id = 0
                if case.startswith("world_named"):
                    key="darkelf" if "elf" in case else "orc" if "orc" in case else "imperial"
                    _,race_id,head_id=RACES[key]
                    if case.endswith("_male"):
                        head_id=MALE_HEADS[key]
                if case.startswith("face_race_"):
                    key = case[len("face_race_"):].removesuffix("_male")
                    name, race_id, head_id = RACES[key]
                    if case.endswith("_male"):
                        head_id = ((race_id & 0xff000000) | 0xbf85) if name=="YgNord" else MALE_HEADS[key]
                    preset = preset.replace(b"# character race: Nord", f"# character race: {name}".encode()) + (b"1, 0\n" if case.endswith("_male") else b"1, 1\n")
                    if name == "YgNord":
                        plugin = Path(os.environ["SKYRIM_TEST_ECE_YGNORD_ESP"])
                        if case == "face_race_wrong_winner":
                            (root / "Data/EnhancedCharacterEdit.esp").write_bytes(b"wrong")
                        else:
                            shutil.copyfile(plugin, root / "Data/EnhancedCharacterEdit.esp")
                    if name in ("Dark Elf", "High Elf", "Wood Elf", "Orc"):
                        group = "Orc" if name == "Orc" else "Elf"
                        source = next(p for p in Path(os.environ["SKYRIM_TEST_ECE_DEFAULT_DATA"]).rglob("*.ini")
                                      if p.name.lower() == f"{group}Races_Slider.ini".lower())
                        dest = root / "Data" / COMMON / source.name
                        dest.parent.mkdir(parents=True, exist_ok=True)
                        shutil.copyfile(source, dest)
                if copy_for_race or case in ("face_racemenu_copy", "face_racemenu_copy_male", "face_racemenu_mismatch_male"):
                    if not copy_for_race and case.endswith("_male"):
                        race_id, head_id = 0x13746, 0x5162f
                    values = [(-1 if i % 2 else 1) * (i + 1) / 32 for i in range(18)]
                    document = {"morphs": {"default": {"morphs": values + [0.875], "presets": [2, 1, 0, 3]},
                                           "custom": [{"unused": 99}]}, "headParts": [{"formId": 123}]}
                    source = (root / "Authored.jslot")
                    original = json.dumps(document).encode()
                    source.write_bytes(original)
                    copy_command = "--copy-male-jslot" if case.endswith("_male") and case != "face_racemenu_mismatch_male" else "--copy-jslot"
                    recipient = 0x13746 if case == "face_race_wrong_source" else race_id or 0x13746
                    subprocess.run([self.driver, copy_command, str(recipient)], input=source.read_bytes(), cwd=tmp,
                                   check=True, timeout=10)
                    self.assertEqual(source.read_bytes(), original)
                    preset = imported.read_bytes()
                    self.assertIn(b"# SkyrimIOS sex: " + (b"0" if copy_command == "--copy-male-jslot" else b"1"), preset.splitlines())
                    rows = [r.split(b",") for r in preset.splitlines() if not r.startswith(b"#")]
                    self.assertEqual([(int(i), float(x)) for i, x in rows], list(zip(IDS, values)))
                else:
                    imported.write_bytes(preset)
                if case=="face_vertex":
                    imported.with_name("_2_commonTriRaces.slot").write_bytes(
                        preset.replace(b"-10000, 16678783",b"-10000, 11632511"))
                bundled.write_bytes(SLOT.replace(b"0.75", b"0.750"))
                chosen = bundled if case == "bundled" else imported
                digest = hashlib.sha256(chosen.read_bytes()).hexdigest()
                marker = root / "profile/.ece-edit-pending"
                if case == "existing":
                    marker.touch()
                run=subprocess.run([self.driver, sys.executable, case, digest, mode, str(race_id), str(head_id)], timeout=15,
                                   cwd=tmp, capture_output=True, text=True)
                self.assertEqual(run.returncode, 0, run.stderr)
                records=[s for s in run.stderr.splitlines() if s.startswith("IOS_ECE_EDIT ")]
                if mode=="success" or case in ("unchanged","missing","partial"):
                    expected=6 if mode=="success" else {"unchanged":7,"missing":8,"partial":13}[case]
                    self.assertEqual(records,[f"IOS_ECE_EDIT schema=1 status={expected}"])
                for rec in records:
                    self.assertRegex(rec,r"^IOS_ECE_EDIT schema=1 status=(?:[6-9]|1[0-7])$")
                if case in ("face_vertex_save","face_vertex_save_draft"):
                    self.assertEqual(records, ["IOS_ECE_EDIT schema=1 status=16", "IOS_ECE_EDIT schema=1 status=17"])
                self.assertEqual(marker.exists(), mode == "discard" or case == "existing")
                self.assertEqual(bundled.read_bytes(), SLOT.replace(b"0.75", b"0.750"))
                if case not in ("missing", "bytes"):
                    self.assertEqual(imported.read_bytes(), preset)

    def test_one_complete_menu_update(self):
        self.run_cases("success", "imported bundled")

    def test_no_writes(self):
        self.run_cases("before", "existing other_profile bytes value missing source unchanged cancel ticket "
                       "pre_load pre_reset pre_root pre_morphs pre_bits")

    def test_discard_incomplete_trial(self):
        self.run_cases("discard", "partial duplicate double_ui no_mark post_load post_reset post_root post_bits "
                       "post_npc post_shown post_pointer marker")

    def test_apply_existing_face_and_preserve_omitted_fields(self):
        self.run_cases("success", "face_all face_sparse face_draft face_racemenu_copy face_racemenu_copy_male")

    @unittest.skipUnless(os.getenv("SKYRIM_TEST_ECE_DEFAULT_DATA"), "real ECE race slider tables required")
    def test_copy_racemenu_standard_sliders_for_matching_base_race(self):
        recipients = ("breton", "imperial", "redguard", "darkelf", "highelf", "woodelf", "orc")
        self.run_cases("success", " ".join(f"face_race_{name}{sex}_from_jslot"
                       for name in recipients for sex in ("", "_male")))
        self.run_cases("before", "face_race_wrong_source_from_jslot face_race_wrong_head_from_jslot")

    def test_apply_only_the_matching_live_race_and_head(self):
        self.run_cases("success", "face_race_breton face_race_imperial face_race_redguard face_race_nordvampire "
                       "face_race_breton_male face_race_imperial_male face_race_redguard_male face_race_nordvampire_male")
        self.run_cases("before", "face_race_wrong_head face_race_wrong_source face_race_wrong_path")

    @unittest.skipUnless(os.getenv("SKYRIM_TEST_ECE_DEFAULT_DATA"), "owner's signed Elf and Orc slider tables required")
    def test_apply_with_owned_elf_and_orc_slider_tables(self):
        self.run_cases("success", "face_race_darkelf face_race_highelf face_race_woodelf face_race_orc "
                       "face_race_darkelf_male face_race_highelf_male face_race_woodelf_male face_race_orc_male")

    @unittest.skipUnless(os.getenv("SKYRIM_TEST_ECE_YGNORD_ESP"), "owner's optional ECE ygNord ESP required")
    def test_ygnord_resolves_actual_plugin_index_and_head(self):
        self.run_cases("success", "face_race_ygnord face_race_ygnord_male "
                       "face_race_ygnord_vampire face_race_ygnord_vampire_male")
        self.run_cases("before", "face_race_wrong_plugin face_race_wrong_winner")

    def test_face_requires_the_same_load_and_unambiguous_live_rows(self):
        self.run_cases("before", "face_other_save face_missing_slider face_duplicate face_tamper face_racemenu_mismatch_male")

    def test_world_fresh_fod_lifetime(self):
        self.run_cases("world","world")

    @unittest.skipUnless(os.getenv("SKYRIM_TEST_ECE_DEFAULT_DATA"), "owner's six original ECE 1.59 TRIs required")
    def test_named_morphs_preserve_authoritative_quest_and_live_fod(self):
        self.run_cases("world","world_named world_named_x2 world_named_limited world_named_bad_option world_named_elf world_named_orc world_named_male world_named_elf_male world_named_orc_male world_named_multipart world_named_multipart_tampered world_named_multipart_rollback world_named_eye world_named_eye_missing world_named_bad_source")

    @unittest.skipUnless(os.getenv("SKYRIM_TEST_ECE_DEFAULT_DATA") and os.getenv("SKYRIM_TEST_ECE_SCALE_AND_STEP"),
                         "owned More SliderMax and Step x2 setting required")
    def test_full_menu_authentic_step_and_width(self):
        self.run_cases("world","world_named_step")

    def test_vertex_save_requires_quest_readback_in_same_scope(self):
        self.run_cases("vertex", "face_vertex_save face_vertex_save_draft face_vertex_save_draft_mismatch "
                                 "face_vertex_save_reset face_vertex_save_other_player")

    def test_scoped_vertex_preview(self):
        self.run_cases("vertex", "face_vertex face_vertex_wrong_record face_vertex_no_write face_vertex_failed_after_write face_vertex_cannot_verify")

    def test_partial_face_stops_remaining_sliders(self):
        self.run_cases("discard", "face_partial")


if __name__ == "__main__":
    unittest.main()
