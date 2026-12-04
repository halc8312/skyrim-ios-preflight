"""Exercise a real third-person local composer on loose and packed bones."""
from hashlib import sha256
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

import stage_ece_body
from stage_ece_vertex_visit import stage_world
from stage_slider import function_span

HERE=Path(__file__).resolve().parent
PROJECT=HERE.parents[1]


class EceBodyTests(unittest.TestCase):
    def test_optional_skeleton_config(self):
        private=PROJECT/"private"
        private.mkdir(exist_ok=True)
        flags=["-std=gnu11","-O2","-Wall","-Wextra","-Werror"]
        if os.environ.get("SKYRIM_TEST_SANITIZERS")=="1":
            flags+=["-fsanitize=address,undefined","-fno-sanitize-recover=all"]
            if sys.platform.startswith("linux"): flags+=["-fno-pie","-no-pie"]
        with tempfile.TemporaryDirectory(dir=private) as tmp:
            exe=Path(tmp)/"config"
            cmd=[os.environ.get("CC","cc"),*flags,"-I",PROJECT/"ios/runtime-port","-I",HERE,
                 HERE/"test_ece_body_config.c",HERE/"ece_quest_face.c",HERE/"ece_slot_vertices.c","-lm","-o",exe]
            subprocess.run(cmd,check=True,timeout=60)
            source=os.environ.get("SKYRIM_TEST_OWNED_ECE_SKELETON_CONFIGS")
            inputs=[] if not source else [Path(source)/f"MBS_{g}races_slider.ini" for g in ("human","elf","orc")]+[Path(source)/"unSupportedRaces_slider.ini"]
            subprocess.run([exe,*inputs],check=True,timeout=30)

    def test_game_transform_and_quest_replay(self):
        owner=os.environ.get("SKYRIM_TEST_OWNED_CLASSIC_LIFT")
        if not owner: self.skipTest("Requires the owner's pinned Classic generation")
        root=Path(owner)
        gen=root/"gen"
        stage=stage_ece_body.stage(root,stage_world(root,{}),{})
        parts=[b'#include "funcs_exe.h"\n#include "lift_prelude.h"\n#include "PcGuestEceEdit.h"\nextern CPU *skyrim_ece_body_guest_cpu;\n']
        for name,addr,digest in (
            ("exe_37.c","4EC9C0",None),("exe_276.c","AB5370",None),("exe_277.c","ABDEC0",None),
            ("exe_11.c","447ED0","c861d31c200bce71a68a831fda43686433b26ce0b4d3efe438677cf2057d0d56"),
            ("exe_18.c","474CD0","4d4047b63d03af6beaf39c2fb8feac4498e5350776b438a9a515e9cf4f95096b")):
            data=stage[name] if name in stage else (gen/name).read_bytes()
            if digest and sha256(data).hexdigest()!=digest: raise ValueError("Unreviewed matrix helper")
            parts.append(data[slice(*function_span(data,addr))])
        private=PROJECT/"private"
        private.mkdir(exist_ok=True)
        if private.resolve()!=private: raise ValueError("Use project private/ for generated code")
        flags=["-std=gnu11","-O2","-Wall","-Wextra","-Werror","-pthread"]
        if os.environ.get("SKYRIM_TEST_SANITIZERS")=="1":
            flags+=["-fsanitize=address,undefined","-fno-sanitize-recover=all"]
            if sys.platform.startswith("linux"): flags+=["-fno-pie","-no-pie"]
        with tempfile.TemporaryDirectory(dir=private,prefix="ece-body-") as tmp:
            p=Path(tmp)
            (p/"body.inc").write_bytes(b"\n".join(parts))
            (p/"entry.c").write_text("#include <body.inc>\n",encoding="ascii")
            command=[os.environ.get("CC","cc"),*flags,"-isystem",p,"-isystem",gen,"-isystem",root/"source/runtime",
                     "-I",PROJECT/"ios/private-abi","-I",PROJECT/"ios/runtime-port","-I",HERE,
                     p/"entry.c",HERE/"test_ece_body.c",HERE/"ece_quest_face.c",HERE/"ece_slot_vertices.c",
                     "-lm","-o",p/"body"]
            subprocess.run(command,check=True,timeout=120)
            subprocess.run([p/"body"],check=True,timeout=20)
