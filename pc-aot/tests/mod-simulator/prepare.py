"""Prepare a simulator-only Xcode project and deterministic authored UI inputs."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import plistlib
import re
import struct
import subprocess
import sys
import uuid
import zlib
from pathlib import Path
from xml.etree import ElementTree as ET
from zipfile import ZIP_DEFLATED, ZipFile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
PORT = ROOT / "ios/runtime-port"
APP_ID = "org.skyrimios.tests.modscreens"
APP = "ModScreensHost"
TEST = "ModScreensUITests"
SCHEME = "ModScreens"
DLL_PROBE = ROOT / "experiments/skse-plugin-vm"
COSAVE = ROOT / "experiments/skse-cosave"
ECE_SOURCE = ROOT / "experiments/classic-racemenu-apply"


def fixtures(directory):
    inputs = directory / "Imports"
    common = "interface/screens/shared.txt"
    folder_file = inputs / "AuthoredFolder" / "Data" / common
    folder_file.parent.mkdir(parents=True)
    folder_file.write_text("authored folder\n", encoding="utf-8")
    generated_file = inputs / "AuthoredGenerated" / "Data" / "meshes" / "authored" / "body.nif"
    generated_file.parent.mkdir(parents=True)
    generated_file.write_bytes(b"authored output fixture")
    plugin_body = struct.pack("<4sHfII", b"HEDR", 12, 1.7, 0, 0x800)
    plugin_header = struct.pack("<4sIIIIHH", b"TES4", len(plugin_body), 0, 0, 0, 43, 0)
    (inputs / "AuthoredGenerated/Data/AuthoredGenerated.esp").write_bytes(plugin_header + plugin_body)
    with ZipFile(inputs / "AuthoredZip.zip", "w", ZIP_DEFLATED) as archive:
        archive.writestr("Data/" + common, b"authored zip\n")
        archive.writestr("Data/AuthoredPrerequisite.esp", plugin_header + plugin_body)
        for name, pointers in (("se", 8), ("le", 4)):
            archive.writestr(f"Data/meshes/authored/{name}.hkx",
                             struct.pack("<IIII4BIIIII16sII", 0x57E0E057, 0x10C0C010, 0, 8, pointers, 1, 0, 1,
                                         3, 2, 0, 0, 75, b"hk_2010.2.0-r1" + bytes((0, 0xFF)), 0, 0xFFFFFFFF))
    if os.environ.get("SKYRIM_IOS_ENB") == "1":
        def chunk(kind, data):
            return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
        rgb = bytearray()
        for green in (0, 255):
            rgb.append(0)  # PNG row filter
            for blue in (0, 255):
                for red in (0, 255):
                    rgb.extend((red, green, blue))
        image = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">2I5B", 4, 2, 8, 2, 0, 0, 0)) +
                 chunk(b"IDAT", zlib.compress(rgb)) + chunk(b"IEND", b""))
        preset = {
            "enbseries/color/Fixture.png": image,
            "enbseries.ini": b"[EFFECT]\nEnableEffect=true\n",
            "enbseries/enbeffect.fx": b"float4 PS():COLOR { return 1; }\n"
                                   b"technique T { pass P { PixelShader=compile ps_3_0 PS(); } }\n",
            "enbseries/extra.dll": b"artificial bytes excluded from the preset",
            "d3d9.dll": b"artificial bytes excluded from the preset",
        }
        # Keep both preset samples above the floating Files tab bar in landscape.
        with ZipFile(inputs / "00 AuthoredEnb.zip", "w", ZIP_DEFLATED) as archive:
            for name, content in preset.items():
                archive.writestr("Preset/" + name, content)
        for name, content in preset.items():
            file = inputs / "01 AuthoredEnbFolder" / name
            file.parent.mkdir(parents=True, exist_ok=True)
            file.write_bytes(content)
    dlc_conditions = """<config><moduleName>Authored DLC check</moduleName><installSteps>
        <installStep name="Default DLC baseline"><visible operator="And">
            <fileDependency file="Dawnguard.esm" state="Active"/>
            <fileDependency file="Dragonborn.esm" state="Missing"/>
            <fileDependency file="HearthFires.esm" state="Missing"/>
        </visible><optionalFileGroups><group name="DLC" type="SelectAny"><plugins>
            <plugin name="Installed and enabled DLC only"/>
        </plugins></group></optionalFileGroups></installStep>
        <installStep name="Separate profile baseline"><visible operator="And">
            <fileDependency file="Dawnguard.esm" state="Missing"/>
            <fileDependency file="Dragonborn.esm" state="Missing"/>
            <fileDependency file="HearthFires.esm" state="Missing"/>
        </visible><optionalFileGroups><group name="DLC" type="SelectAny"><plugins>
            <plugin name="No DLC inherited from Default"/>
        </plugins></group></optionalFileGroups></installStep></installSteps></config>"""
    with ZipFile(inputs / "AuthoredDlcConditions.zip", "w", ZIP_DEFLATED) as archive:
        archive.writestr("fomod/ModuleConfig.xml", dlc_conditions)
    xml = """<config><moduleName>Authored installer</moduleName>
        <requiredInstallFiles><folder source="samples/empty" destination=""/></requiredInstallFiles><installSteps>
        <installStep name="Choose a colour"><optionalFileGroups><group name="Colour" type="SelectExactlyOne"><plugins>
        <plugin name="Red"><description>Install the red sample file.</description><files><file source="samples/red.txt" destination="interface/screens/choice.txt"/></files></plugin>
        <plugin name="Blue"><files><file source="samples/blue.txt" destination="interface/screens/choice.txt"/></files></plugin>
        </plugins></group><group name="Extras" type="SelectAny"><plugins>
        <plugin name="Unavailable sample"><files><file source="samples/not-in-package.txt" destination="interface/screens/missing.txt" priority="100"/></files></plugin>
        </plugins></group></optionalFileGroups></installStep></installSteps>
        <conditionalFileInstalls><patterns><pattern><dependencies operator="And">
        <fileDependency file="Skyrim.esm" state="Active"/>
        <fileDependency file="AuthoredPrerequisite.esp" state="Missing"/>
        </dependencies><files><file source="samples/profile.txt" destination="interface/screens/profile.txt"/>
        </files></pattern></patterns></conditionalFileInstalls></config>"""
    missing_required = xml.replace('</requiredInstallFiles>',
        '<file source="samples/required.txt" destination="interface/screens/missing.txt" priority="100"/></requiredInstallFiles>')
    for name, config in (("AuthoredInstaller.zip", xml), ("AuthoredMissingRequired.zip", missing_required)):
        with ZipFile(inputs / name, "w", ZIP_DEFLATED) as archive:
            archive.writestr("fomod/ModuleConfig.xml", config)
            archive.writestr("samples/red.txt", b"red\n")
            archive.writestr("samples/blue.txt", b"blue\n")
            archive.writestr("samples/profile.txt", b"authored prerequisite disabled in target profile\n")
            archive.writestr("samples/empty/", b"")
    expanded_xml = (xml.replace("Choose a colour", "Choose an expanded-folder sample")
                    .replace("screens/choice.txt", "screens/folder-choice.txt")
                    .replace("screens/profile.txt", "screens/folder-profile.txt"))
    for name in ("AuthoredFolderInstaller", "AuthoredCancelledInstaller", "AuthoredBrokenInstaller", "AuthoredMissingChoiceInstaller"):
        folder = inputs / name
        (folder / "fomod").mkdir(parents=True)
        (folder / "fomod/ModuleConfig.xml").write_text(
            "<incomplete" if name == "AuthoredBrokenInstaller" else expanded_xml, encoding="utf-8")
        (folder / "samples/empty").mkdir(parents=True)
        (folder / "samples/red.txt").write_bytes(b"expanded red\n")
        (folder / "samples/blue.txt").write_bytes(b"expanded blue\n")
        (folder / "samples/profile.txt").write_bytes(b"expanded target profile\n")
        bypass = folder / "Data/interface/screens/unselected-folder-file.txt"
        bypass.parent.mkdir(parents=True)
        bypass.write_bytes(b"only the installer may choose package files\n")
    if os.environ.get("SKYRIM_IOS_SKSE_DLL_PROBE") == "1":
        sys.path.insert(0, str(DLL_PROBE))
        from test_probe_directory import helper, primary
        with ZipFile(inputs / "AuthoredDLL.zip", "w", ZIP_DEFLATED) as archive:
            archive.writestr("Data/SKSE/Plugins/Paired.dll", primary())
            archive.writestr("Data/SKSE/Plugins/OwnedWorker.dll", helper())
        # Pre-upgrade packages. The old scanner counted DLLs in nested tools
        # and repeated occurrences of one PEX function as an SKSE dependency.
        repeated = b"GetNthChar"
        script = b"\xfa\x57\xc0\xde\x03\x02\x00\x01" + bytes(14) + struct.pack(">H", 3)
        script += (struct.pack(">H", len(repeated)) + repeated) * 3
        for name, files, old_report in (
            ("Earlier file check", {"Tools/SKSE/Plugins/Example.dll": b"tool", "Scripts/Names.pex": script},
             {"skseDlls": 1, "skseScripts": 1}),
            ("Earlier unchecked DLL", {"SKSE/Plugins/Paired.dll": primary()}, {"scanVersion": 1, "skseDlls": 0}),
        ):
            pid = str(uuid.uuid5(uuid.NAMESPACE_URL, name))
            package = directory / "LegacyFileCheck" / pid
            for relative, content in files.items():
                path = package / "Data" / relative
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(content)
            (package / "package.json").write_text(json.dumps({"id": pid, "name": name, "archive": name + ".zip",
                "files": len(files), "bytes": sum(map(len, files.values())), "plugins": [], "report": old_report}),
                encoding="utf-8")

    original = directory / "Original/Data/interface/screens/owned.txt"
    original.parent.mkdir(parents=True)
    original.write_bytes(b"synthetic base file\n")
    for name in ("Dawnguard.esm", "Dragonborn.esm"):
        (directory / "Original/Data" / name).write_bytes(
            struct.pack("<4sIIIIHH", b"TES4", len(plugin_body), 1, 0, 0, 43, 0) + plugin_body)
    (directory / "initial-plugins.txt").write_bytes(b"# authored baseline\r\nDawnguard.esm\r\nDragonborn.esm\r\nHearthFires.esm\r\n")
    (directory / "initial-mod-state.json").write_text(json.dumps({
        "version": 1, "next": "default", "profiles": [{"id": "default", "name": "Default", "dir": "Profile",
            "packages": [], "plugins": [{"name": "Dragonborn.esm", "on": False}]}]}), encoding="utf-8")
    def wstr(value):
        return struct.pack("<H", len(value)) + value
    header = (struct.pack("<II", 9, 1) + wstr(b"Fixture") + struct.pack("<I", 1)
              + wstr(b"Room") + wstr(b"Day 1") + wstr(b"Fixture")
              + struct.pack("<HffQII", 0, 0, 1, 0, 1, 1))
    plugins = b"\x03" + wstr(b"Dawnguard.esm") + wstr(b"HearthFires.esm") + wstr(b"UnavailableFixture.esp")
    save = (b"TESV_SAVEGAME" + struct.pack("<I", len(header)) + header + b"\0"*3
            + bytes([74]) + struct.pack("<I", len(plugins)) + plugins)
    (directory / "Authored Save.ess").write_bytes(save)
    if os.environ.get("SKYRIM_IOS_CLASSIC_SKSE") == "1":
        companion = b"SKSE" + struct.pack("<10I", 1, 0x01070030, 0x09200000, 1, 0x4242, 1, 13, 0x41544144, 1, 1)
        (directory / "Authored Save.skse").write_bytes(companion + b"X")
        if os.environ.get("SKYRIM_TEST_ECE_TRIAL_UI") == "1":
            # Full authored LE change form with a compressed player face. The
            # ordinary header-only save still exercises the missing-plugin UI.
            sys.path.insert(0, str(ECE_SOURCE))
            try:
                from test_ece_ess_face import entry, face, save as classic_save
            finally:
                sys.path.pop(0)
            (directory / "Authored Face.ess").write_bytes(classic_save([entry(face(-0.375), compressed=True)]))
            sys.path.insert(0, str(HERE.parent))
            try:
                from test_mesh_opt import build_nif, shape_block, shape_data
                from test_mod_hdt_xml import SKELETON, binding_xml, skeleton
            finally:
                sys.path.pop(0)
            # The UI hands a real local NIF URL to the system share sheet.
            # The fixture provides this authored triangle at the game boundary.
            head = build_nif([("NiTriShape", shape_block(1, -1, -1, -1)),
                              ("NiTriShapeData", shape_data(3, [(0, 1, 2)]))])
            (directory / "Authored Head.nif").write_bytes(head)
        slots = directory / "FacePresets"
        slots.mkdir()
        header = b"# CharacterMakingExtender face data\n# 'uniqueID, value' pair\n"
        # The simulator edits IDs 12 and 51 in separate numbered copies.
        # Preserve the other stock row, the extension row and the comment.
        (slots / "_1_commonTriRaces.slot").write_bytes(header + b"# version: 2.0\n"
            b"13, +0.375000\n12, -0.25\n# authored extension setting\n501, +0.125000\n51, 0.00000\n")
        (slots / "_40_commonTriRaces.slot").write_bytes(header + b"# version: 9.0\n12, 0.75\n")
        # A second profile has only loose presets. The last package wins.
        state = json.loads((directory / "initial-mod-state.json").read_text(encoding="utf-8"))
        pid = "ECED0001-0000-4000-8000-000000000001"
        packages = []
        plugins = []
        for i, value in enumerate((b"0.25", b"-0.75"), 1):
            mid = f"ECED0002-0000-4000-8000-{i:012d}"
            package = directory / "EceMods" / mid
            preset = package / "Data/meshes/CharacterMakingExtender/Presets/Nordpreset1.slot"
            preset.parent.mkdir(parents=True)
            preset.write_bytes(header + b"# version: 2.0\n12, " + value + b"\n13, 0.375\n")
            metadata = {"id": mid, "name": f"Face {i}", "files": 1, "bytes": preset.stat().st_size}
            if i == 1 and os.environ.get("SKYRIM_TEST_ECE_TRIAL_UI") == "1":
                plugin = package / "Data/EnhancedCharacterEdit.esp"
                plugin.write_bytes(plugin_header + plugin_body)
                metadata.update(plugins=[plugin.name], files=2, bytes=metadata["bytes"] + plugin.stat().st_size)
                skse = package / "Data/SKSE/Plugins"
                skse.mkdir(parents=True)
                # Only the filename is used by the feature inventory. No executable is loaded.
                (skse / "hdtPhysicsExtensions.dll").write_bytes(b"fixture")
                xml = binding_xml()
                (skse / "hdtPhysicsExtensionsDefaultBBP.xml").write_bytes(xml)
                rig = package / "Data" / SKELETON
                rig.parent.mkdir(parents=True, exist_ok=True)
                rig.write_bytes(skeleton(["Root", "A", "B"], [[1, 2], [], []]))
                metadata["files"] += 3
                metadata["bytes"] += len(xml) + len(b"fixture") + rig.stat().st_size
                plugins.append({"name": plugin.name, "on": True})
            if os.environ.get("SKYRIM_TEST_RACEMENU_UI") == "1":
                for kind, height in ([("Elf", -0.375), ("Nord", 0.125)] if i == 1 else [("nord", 0.75)]):
                    file = package / "Data/SKSE/Plugins/CharGen/Presets" / kind / "Shared.jslot"
                    file.parent.mkdir(parents=True, exist_ok=True)
                    file.write_text(json.dumps({"morphs": {"default": {
                        "morphs": [0.25, height] + [0.0] * 15 + [-0.5, 0.875], "presets": [1, 2, 3, 4]}}}))
                    metadata["files"] += 1
                    metadata["bytes"] += file.stat().st_size
            (package / "package.json").write_text(json.dumps(metadata), encoding="utf-8")
            packages.append({"id": mid, "on": True})
        state["profiles"].append({"id": pid, "name": "ECE Test", "dir": f"Profiles/{pid}",
                                  "packages": packages, "plugins": plugins})
        state["next"] = pid
        (directory / "ece-mod-state.json").write_text(json.dumps(state), encoding="utf-8")
        if os.environ.get("SKYRIM_TEST_RACEMENU_UI") == "1" and os.environ.get("SKYRIM_TEST_ECE_TRIAL_UI") == "1":
            trial_id = "ECED0003-0000-4000-8000-000000000001"
            state["profiles"].append(dict(state["profiles"][-1], id=trial_id, name="Stock slider test",
                                          dir=f"Profiles/{trial_id}", eceTrialId=trial_id, eceSourceId=pid))
            state["next"] = trial_id
            (directory / "race-stock-state.json").write_text(json.dumps(state), encoding="utf-8")


def stable_id(name):
    return hashlib.sha256(name.encode()).hexdigest()[:24].upper()


def plist_string(value):
    """Serialize the small OpenStep property-list subset used by Xcode."""
    if isinstance(value, list):
        return "(" + ", ".join(plist_string(x) for x in value) + ")"
    if isinstance(value, dict):
        pairs = (f"{plist_string(k)} = {plist_string(v)};" for k, v in value.items())
        return "{\n" + "\n".join(pairs) + "\n}"
    return json.dumps(str(value), ensure_ascii=False)


def scheme(path):
    base = path / "xcshareddata/xcschemes"
    base.mkdir(parents=True)
    root = ET.Element("Scheme", LastUpgradeVersion="1600", version="1.7")
    def reference(parent, target):
        extension = "app" if target == APP else "xctest"
        ET.SubElement(parent, "BuildableReference", BuildableIdentifier="primary",
                      BlueprintIdentifier=stable_id(target), BuildableName=f"{target}.{extension}",
                      BlueprintName=target, ReferencedContainer="container:ModScreens.xcodeproj")
    action = ET.SubElement(root, "BuildAction", parallelizeBuildables="YES", buildImplicitDependencies="YES")
    entries = ET.SubElement(action, "BuildActionEntries")
    for target in (APP, TEST):
        entry = ET.SubElement(entries, "BuildActionEntry", buildForTesting="YES",
                              buildForRunning="YES" if target == APP else "NO",
                              buildForProfiling="NO", buildForArchiving="NO", buildForAnalyzing="NO")
        reference(entry, target)
    test = ET.SubElement(root, "TestAction", buildConfiguration="Debug",
                         selectedDebuggerIdentifier="Xcode.DebuggerFoundation.Debugger.LLDB",
                         selectedLauncherIdentifier="Xcode.DebuggerFoundation.Launcher.LLDB",
                         shouldUseLaunchSchemeArgsEnv="YES")
    item = ET.SubElement(ET.SubElement(test, "Testables"), "TestableReference", skipped="NO")
    reference(item, TEST)
    reference(ET.SubElement(test, "MacroExpansion"), APP)
    ET.ElementTree(root).write(base / f"{SCHEME}.xcscheme", encoding="utf-8", xml_declaration=True)


def project(work, sdl_prefix, archive_prefix):
    work.mkdir(parents=True, exist_ok=True)
    fixture_dir = work / "Fixtures"
    fixtures(fixture_dir)
    project_dir = work / "ModScreens.xcodeproj"
    project_dir.mkdir()
    app_info = {
        "CFBundleIdentifier": "$(PRODUCT_BUNDLE_IDENTIFIER)", "CFBundleName": "$(PRODUCT_NAME)",
        "CFBundleExecutable": "$(EXECUTABLE_NAME)", "CFBundlePackageType": "APPL",
        "CFBundleShortVersionString": "1.0", "CFBundleVersion": "1", "CFBundleInfoDictionaryVersion": "6.0",
        "CFBundleDisplayName": "MOD Screen Test", "CFBundleDevelopmentRegion": "en",
        "LSRequiresIPhoneOS": True, "LSSupportsOpeningDocumentsInPlace": True, "UIFileSharingEnabled": True,
        "UILaunchScreen": {}, "UISupportedInterfaceOrientations": ["UIInterfaceOrientationLandscapeLeft",
                                                                   "UIInterfaceOrientationLandscapeRight"],
        "UIApplicationSceneManifest": {"UIApplicationSupportsMultipleScenes": False,
            "UISceneConfigurations": {"UIWindowSceneSessionRoleApplication": [
                {"UISceneConfigurationName": "Settings", "UISceneDelegateClassName": "SKFixtureScene"}]}}}
    (work / "HostInfo.plist").write_bytes(plistlib.dumps(app_info))

    objects = {}
    def obj(identifier, isa, **values):
        key = stable_id(identifier)
        assert key not in objects
        objects[key] = dict(isa=isa, **values)
        return key
    def configs(label, values):
        config = obj(label+"Debug", "XCBuildConfiguration", name="Debug", buildSettings=values)
        return obj(label+"Configs", "XCConfigurationList", buildConfigurations=[config],
                   defaultConfigurationIsVisible=0, defaultConfigurationName="Debug")

    refs = []
    def buildfile(path, filetype):
        ref = obj("ref:"+str(path), "PBXFileReference", lastKnownFileType=filetype,
                  path=str(path), sourceTree="<absolute>")
        refs.append(ref)
        entry = obj("build:"+str(path), "PBXBuildFile", fileRef=ref)
        if path == ECE_SOURCE / "ece_stock_part_preview.c":
            objects[entry]["settings"] = {"COMPILER_FLAGS": "-ffp-contract=off"}
        return entry
    def source_phase(name, sources):
        files = []
        types = {".m": "sourcecode.c.objc", ".c": "sourcecode.c.c", ".swift": "sourcecode.swift"}
        for source in sources:
            if not source.is_file():
                raise ValueError(f"Missing simulator input: {source}")
            files.append(buildfile(source, types[source.suffix]))
        return obj(name+"Sources", "PBXSourcesBuildPhase", files=files,
                   buildActionMask=2147483647, runOnlyForDeploymentPostprocessing=0)
    app_sources = [
        "mobile_ui.m", "settings_home.m", "mobile_core.c", "lightweight_core.c", "ui_language.m", "benchmark.c", "game_language.c", "diagnostic_upload.m",
        "performance_metrics.c", "present_pacing_core.c", "lock_metrics.c", "mod_manager.m", "mod_fomod.m",
        "mod_browser.m", "mod_plugins.c", "mod_archive.c", "mod_deploy.c",
        "mod_analyze.c", "mod_save_transfer.c", "mod_optimize.c", "mesh_opt_core.c", "mesh_opt_verify.c", "bsa_classic.c", "mesh_pack.c",
        "mod_libarchive.c", "mod_translate.swift",
    ]
    dll_enabled = os.environ.get("SKYRIM_IOS_SKSE_DLL_PROBE") == "1"
    dll_sources = [DLL_PROBE / p for p in [
        "pe_image.c", "x86_call.c", "x86_heap.c", "x86_winthread.c", "x86_wintext.c", "x86_winfile.c", "x86_winsync.c",
        "x86_winenv.c", "papyrus_trial.c",
        "x86_skse_records.c", "dependency_plan.c", "plugin_trial.c",
        "probe_local_file.c", "probe_directory.c", "probe_asset_file.c", "mod_dll_probe.m"
    ]] if dll_enabled else []
    if dll_enabled:
        app_sources.append("mod_hook_catalog.c")
    classic_enabled = os.environ.get("SKYRIM_IOS_CLASSIC_SKSE") == "1"
    if classic_enabled:
        app_sources.extend(("mod_requirements.c", "mod_features.c", "mod_hdt_xml.c", "mod_ece_slot.c", "mod_ece_profile.c", "mod_ece_save_slot.c",
                            "mod_ece_editor.m", "mod_ece_preview.m"))
        app_sources.extend(ECE_SOURCE / name for name in ("ece_stock_part_preview.c", "ece_tri_file.c", "ece_slot_vertices.c", "ece_sculpt.c"))
    racemenu_enabled = os.environ.get("SKYRIM_TEST_RACEMENU_UI") == "1"
    if racemenu_enabled:
        if not classic_enabled:
            raise SystemExit("The RaceMenu UIKit fixture requires Classic support")
        app_sources.append("mod_racemenu_preset.c")
    # UIKit-only capability. The app uses the real menu request and
    # trial code, without a game framework or runtime hook selection.
    ece_enabled = os.environ.get("SKYRIM_TEST_ECE_TRIAL_UI") == "1"
    if ece_enabled:
        if not classic_enabled:
            raise SystemExit("SKYRIM_TEST_ECE_TRIAL_UI requires the Classic ece-presets fixture")
        app_sources.extend((ECE_SOURCE / "ece_quest_face.c", ECE_SOURCE / "ece_extra_preview.c","mod_ece_named_parts.c"))
        app_sources.extend(("mod_ece_request.c", "mod_ece_trial.c", "mod_ece_shortcut.c", "mod_ece_named_editor.m"))
        app_sources.append("mod_ece_head_file.c")
        # PcGuestModHooksABI.h uses pointer types. No generated guest
        # headers, executable, layout or function table belongs here.
        opaque = work / "UIBoundary"
        opaque.mkdir()
        (opaque / "x86.h").write_text("#pragma once\ntypedef struct CPU CPU;\n", encoding="ascii")
        (opaque / "rt_table.h").write_text("#pragma once\ntypedef struct FnEntry FnEntry;\n", encoding="ascii")
    enb_enabled = os.environ.get("SKYRIM_IOS_ENB") == "1"
    if enb_enabled:
        if not classic_enabled:
            raise SystemExit("The ENB preset simulator requires Classic support")
        app_sources.extend(("enb_ini.c", "enb_fx.c", "enb_preset.c", "enb_color_lut.c"))
    if classic_enabled or dll_enabled:
        dll_sources.append(DLL_PROBE / "classic_pex.c")
    if classic_enabled and dll_enabled:
        app_sources.append("mod_papyrus_inputs.c")
    cosave_sources = [COSAVE / p for p in ("copy_pair.c", "inspect.c", "records.c")]
    app_source_phase = source_phase(APP, [
        HERE/"host.m", HERE/"guest_boundary.m", *(PORT/p for p in app_sources), *dll_sources, *cosave_sources
    ])
    test_source_phase = source_phase(TEST, [HERE/"screens.m"])
    if not (sdl_prefix / "include/SDL2/SDL.h").is_file():
        raise SystemExit("Simulator host requires real public SDL headers from the prepared dependency prefix")
    static_libs = [archive_prefix / "lib" / name for name in ("libarchive.a", "liblzma.a")]
    if not all(p.is_file() for p in static_libs):
        raise SystemExit("Simulator libarchive and liblzma must be built for iphonesimulator")
    for codec, h in (("bcdec", "bcdec.h"), ("stb", "stb_dxt.h")):
        if not (ROOT/"vendor"/codec/h).is_file():
            raise SystemExit("Run scripts/fetch-mod-codecs.sh first")

    localized = [buildfile(PORT / "localization" / (language + ".lproj"), "folder") for language in ("ja", "ar", "es", "fr")]
    resources = obj("Resources", "PBXResourcesBuildPhase", files=[buildfile(fixture_dir, "folder"), *localized],
                    buildActionMask=2147483647, runOnlyForDeploymentPostprocessing=0)
    app_product = obj("appProduct", "PBXFileReference", explicitFileType="wrapper.application",
                      path=APP+".app", sourceTree="BUILT_PRODUCTS_DIR")
    test_product = obj("testProduct", "PBXFileReference", explicitFileType="wrapper.cfbundle",
                       path=TEST+".xctest", sourceTree="BUILT_PRODUCTS_DIR")
    products = obj("Products", "PBXGroup", children=[app_product, test_product], name="Products", sourceTree="<group>")
    group = obj("Group", "PBXGroup", children=refs+[products], sourceTree="<group>")
    project_settings = configs("project", {
        "SDKROOT":"iphonesimulator", "SUPPORTED_PLATFORMS":"iphonesimulator", "IPHONEOS_DEPLOYMENT_TARGET":"18.0",
        "CLANG_ENABLE_MODULES":"YES", "CLANG_ENABLE_OBJC_ARC":"YES", "TARGETED_DEVICE_FAMILY":"1",
        "GCC_C_LANGUAGE_STANDARD":"gnu11", "ONLY_ACTIVE_ARCH":"YES", "CODE_SIGN_STYLE":"Automatic"})
    frameworks = ["Foundation","UIKit","QuartzCore","UniformTypeIdentifiers","WebKit","SwiftUI","Translation"]
    classic_defines = ["SKYRIM_IOS_CLASSIC_SKSE=1"] if classic_enabled else []
    if racemenu_enabled:
        classic_defines.append("SKYRIM_TEST_RACEMENU_UI=1")
    if ece_enabled:
        classic_defines.extend(("SKYRIM_IOS_ECE_PRESET_EDIT=1", "SKYRIM_IOS_ECE_HEAD_EXPORT=1"))
    dll_defines = ["SKYRIM_IOS_SKSE_DLL_PROBE=1"] if dll_enabled else []
    enb_defines = ["SKYRIM_IOS_ENB=1"] if enb_enabled else []
    app_configs = configs(APP, {
        "PRODUCT_NAME":APP, "PRODUCT_BUNDLE_IDENTIFIER":APP_ID, "INFOPLIST_FILE":str(work/"HostInfo.plist"),
        "SWIFT_VERSION":"6.0", "SWIFT_STRICT_CONCURRENCY":"complete",
        "HEADER_SEARCH_PATHS":[str(PORT),str(ROOT/"ios/private-abi"),str(sdl_prefix/"include"),str(archive_prefix/"include"),
                               str(COSAVE), *([str(DLL_PROBE)] if dll_enabled or classic_enabled else []),
                               *([str(ECE_SOURCE)] if classic_enabled else []),
                               *([str(opaque),
                                  str(ROOT/"experiments"/"classic-loading-menu"),
                                  str(ROOT/"experiments"/"fuz-voice")] if ece_enabled else [])],
        "SYSTEM_HEADER_SEARCH_PATHS":[str(ROOT/"vendor/bcdec"),str(ROOT/"vendor/stb"),
                                      *(["$(SDKROOT)/usr/include/libxml2"] if classic_enabled else [])],
        "GCC_PREPROCESSOR_DEFINITIONS":["$(inherited)", "SKYRIM_HAVE_LIBARCHIVE=1", "SKYRIM_IOS_TOUCH_MENU_FIXTURE=1",
                                        *classic_defines, *dll_defines, *enb_defines],
        "OTHER_LDFLAGS":["$(inherited)",*map(str,static_libs),"-lz","-liconv",*(["-lxml2"] if classic_enabled else []),
                         *[arg for name in frameworks for arg in ("-framework", name)]]})
    test_configs = configs(TEST, {
        "PRODUCT_NAME":TEST, "PRODUCT_BUNDLE_IDENTIFIER":APP_ID+".uitests", "GENERATE_INFOPLIST_FILE":"YES",
        "GCC_PREPROCESSOR_DEFINITIONS":["$(inherited)", *classic_defines, *dll_defines, *enb_defines],
        "TEST_TARGET_NAME":APP, "ENABLE_TESTING_SEARCH_PATHS":"YES", "OTHER_LDFLAGS":["$(inherited)","-framework","XCTest"],
        "LD_RUNPATH_SEARCH_PATHS":["$(inherited)","@executable_path/Frameworks","@loader_path/Frameworks"]})
    def target(name, config, phases, dependencies, product, kind):
        return obj(name, "PBXNativeTarget", buildConfigurationList=config, buildPhases=phases,
                   buildRules=[], dependencies=dependencies, name=name, productName=name,
                   productReference=product, productType=kind)
    aid = target(APP, app_configs, [app_source_phase,resources], [], app_product, "com.apple.product-type.application")
    proxy = obj("testProxy", "PBXContainerItemProxy", containerPortal=stable_id("Project"), proxyType=1,
                remoteGlobalIDString=aid, remoteInfo=APP)
    dependency = obj("appDependency", "PBXTargetDependency", target=aid, targetProxy=proxy)
    tid = target(TEST, test_configs, [test_source_phase], [dependency], test_product,
                 "com.apple.product-type.bundle.ui-testing")
    proj = obj("Project", "PBXProject", attributes={"LastUpgradeCheck":"1600",
             "TargetAttributes":{aid:{"CreatedOnToolsVersion":"16.0"},tid:{"CreatedOnToolsVersion":"16.0","TestTargetID":aid}}},
             buildConfigurationList=project_settings, compatibilityVersion="Xcode 14.0", developmentRegion="en",
             hasScannedForEncodings=0, knownRegions=["en","ja","ar","es","fr","Base"], mainGroup=group, productRefGroup=products,
             projectDirPath="", projectRoot="", targets=[aid,tid])
    structure = {"archiveVersion":1,"classes":{},"objectVersion":56,"objects":objects,"rootObject":proj}
    (project_dir/"project.pbxproj").write_text("// !$*UTF8*$!\n"+plist_string(structure)+"\n", encoding="utf-8")
    scheme(project_dir)


def choose_device():
    def sim_list(kind):
        data = subprocess.check_output(["xcrun","simctl","list",kind,"--json"], text=True)
        return json.loads(data)[kind]
    runtimes = [r for r in sim_list("runtimes") if r.get("isAvailable") and
                r["identifier"].startswith("com.apple.CoreSimulator.SimRuntime.iOS-")]
    runtimes.sort(key=lambda r: tuple(map(int,re.findall(r"\d+",r["version"]))),reverse=True)
    existing = sim_list("devices")
    for runtime in runtimes:
        if int(runtime["version"].split(".")[0]) < 18:
            continue
        types = [d.get("deviceTypeIdentifier","") for d in existing.get(runtime["identifier"],[])
                 if d.get("isAvailable") and "iPhone" in d.get("deviceTypeIdentifier","")]
        if not types:
            types = [d["identifier"] for d in runtime.get("supportedDeviceTypes",[]) if "iPhone" in d["identifier"]]
        if types:
            kind = next((t for t in types if t.endswith("Pro-Max")), types[0])
            return subprocess.check_output(["xcrun","simctl","create",f"Skyrim-Mod-Screens-{uuid.uuid4().hex[:8]}",
                                            kind,runtime["identifier"]],text=True).strip()
    raise SystemExit("Simulator check requires an installed, available iOS 18+ iPhone runtime")


def verify_original(container, assets, summary):
    result = json.loads(summary.read_text())
    if result.get("result") != "Passed" or result.get("passedTests",0) < 1 or result.get("failedTests",1) != 0:
        raise ValueError("The real UI test did not run to a passing conclusion")
    base = container/"Library/Application Support/SkyrimIOS"
    def contents(root):
        return {p.relative_to(root).as_posix():p.read_bytes() for p in root.rglob("*") if p.is_file()}
    assert contents(container/"Documents/Skyrim") == contents(assets/"Original")
    assert (base/"Profile/Documents/Skyrim/plugins.txt").read_bytes() == (assets/"initial-plugins.txt").read_bytes()
    assert (base/"Profile/Documents/My Games/Skyrim/Saves/Authored Save.ess").read_bytes() == (assets/"Authored Save.ess").read_bytes()
    companion = assets / "Authored Save.skse"
    if companion.is_file():
        assert (base/"Profile/Documents/My Games/Skyrim/Saves/Authored Save.skse").read_bytes() == companion.read_bytes()
        for slot in (assets / "FacePresets").iterdir():
            assert (base/"Profile/Documents/My Games/Skyrim/CME_save"/slot.name).read_bytes() == slot.read_bytes()
    return base


def verify_settings(container, assets, summary):
    verify_original(container, assets, summary)
    if json.loads(summary.read_text())["passedTests"] != 2:
        raise ValueError("Expected both the settings and compact native controls tests to pass")
    prefs = plistlib.loads((container / "Library/Preferences" / (APP_ID + ".plist")).read_bytes())
    settings = prefs["mobile-settings-v1"]
    if (settings["resolution"], settings["language"]) != (576, 2):
        raise ValueError("The chosen render resolution and Arabic language did not survive relaunch")

    events = (container / "Documents/settings-menu-requests.txt").read_text().splitlines()
    paused = False
    opened = resumed = foregrounded_while_paused = 0
    for offset in range(0, len(events), 2):
        pair = events[offset:offset + 2]
        if pair == ["metrics 0", "lifecycle 0"] and not paused:
            paused = True
            opened += 1
        elif pair == ["lifecycle 0", "metrics 0"] and paused:
            foregrounded_while_paused += 1
        elif pair == ["lifecycle 1", "metrics 1"]:
            # UIKit can also report activation before the first tap on each launch.
            if paused:
                resumed += 1
            paused = False
        else:
            raise ValueError(f"Unexpected lifecycle at event {offset}: {events}")
    if paused or opened != 2 or resumed != 2 or not foregrounded_while_paused:
        raise ValueError(f"Expected two settings visits and one foreground return while paused: {events}")


def verify(container, assets, summary):
    base = verify_original(container, assets, summary)
    state = json.loads((base/"mods-state.json").read_text())
    profiles = {p["name"]:p for p in state["profiles"]}
    active = profiles["Trial Two"]
    imported = profiles["Trial Two (imported)"]
    assert active["id"] == state["next"] and active["id"] != imported["id"]
    saves = base / "Profiles" / active["id"] / "Documents/My Games/Skyrim/Saves"
    expected_saves = {"Authored Save.ess"}
    if (assets / "Authored Save.skse").is_file():
        expected_saves.add("Authored Save.skse")
    assert {item.name for item in saves.iterdir()} == expected_saves
    for name in expected_saves:
        assert (saves / name).read_bytes() == (assets / name).read_bytes()
    imported_saves = base / "Profiles" / imported["id"] / "Documents/My Games/Skyrim/Saves"
    assert not imported_saves.exists() or not any(imported_saves.iterdir())
    assert imported["packages"] == active["packages"][:-1]
    assert len(active["packages"]) == 5 and all(p["on"] for p in active["packages"])
    default_enabled = {p["id"] for p in profiles["Default"]["packages"] if p["on"]}
    assert len(default_enabled) == 2
    default_plugins = {row["name"]: row["on"] for row in profiles["Default"]["plugins"]}
    assert default_plugins["Dragonborn.esm"] is False
    assert "Dawnguard.esm" not in default_plugins and "HearthFires.esm" not in default_plugins
    assert len({p["id"] for p in imported["packages"]} - default_enabled) == 2
    exported = json.loads((container/"Documents/UI Samples/Trial Two.skyrimios-modlist.json").read_text())
    assert exported["format"]=="skyrimios-modlist" and exported["name"] == "Trial Two" and len(exported["packages"]) == 4
    view_data = base / "Views" / active["id"] / "Data"
    view = view_data / "interface/screens"
    assert (view/"shared.txt").read_bytes()==b"authored folder\n"
    assert (view/"choice.txt").read_bytes()==b"red\n"
    assert (view/"profile.txt").read_bytes()==b"authored prerequisite disabled in target profile\n"
    assert (view/"folder-choice.txt").read_bytes()==b"expanded blue\n"
    assert (view/"folder-profile.txt").read_bytes()==b"expanded target profile\n"
    assert not (view/"unselected-folder-file.txt").exists()
    assert not (view/"missing.txt").exists()
    packages = [json.loads(path.read_text()) for path in (base/"Mods").glob("*/package.json")]
    names = {"AuthoredZip", "AuthoredFolder", "AuthoredInstaller", "AuthoredFolderInstaller", "AuthoredGenerated"}
    if os.environ.get("SKYRIM_IOS_SKSE_DLL_PROBE") == "1":
        names.add("AuthoredDLL")
        assert "DLL Trial" in profiles
        verify_dll_package(base, assets)
    assert {p["name"] for p in packages} == names
    assert len(packages) == len(names) and not list((base/"Mods").glob(".staging-*"))
    generated = next(p for p in packages if p["name"] == "AuthoredGenerated")
    assert active["packages"][-1] == {"id": generated["id"], "on": True}
    ids = [p["id"] for p in active["packages"][:-1] if p["on"]]
    active_plugins = {row["name"]: row["on"] for row in active["plugins"]}
    assert active_plugins["AuthoredGenerated.esp"] and not active_plugins["AuthoredPrerequisite.esp"]
    assert generated["generatedFor"] == {
        "profile": active["id"],
        "packagesSHA256": hashlib.sha256(",".join(ids).encode()).hexdigest(),
        "pluginsSHA256": hashlib.sha256(b"authoredprerequisite.esp").hexdigest(),
    }
    for relative in (Path("Data/meshes/authored/body.nif"), Path("Data/AuthoredGenerated.esp")):
        source = assets / "Imports/AuthoredGenerated" / relative
        assert (base / "Mods" / generated["id"] / relative).read_bytes() == source.read_bytes()
        assert not (base / "Views" / active["id"] / relative).exists()
    authored_zip = next(p for p in packages if p["name"] == "AuthoredZip")
    assert authored_zip["report"]["hkx64"] == 1
    with ZipFile(assets / "Imports/AuthoredZip.zip") as source:
        for name in ("se", "le"):
            relative = f"meshes/authored/{name}.hkx"
            assert (view_data / relative).read_bytes() == source.read("Data/" + relative)
    shared = authored_zip["id"]
    assert shared in default_enabled
    assert profiles["Archive Reuse"]["packages"] == [{"id": shared, "on": False}]
    assert profiles["Archive Reuse"]["plugins"] == [
        {"name": "Dragonborn.esm", "on": False},
        {"name": "AuthoredPrerequisite.esp", "on": True},
    ]
    assert next(p for p in packages if p["name"] == "AuthoredFolderInstaller")["installer"] is True
    print("Real simulator UI result, original game/profile, conflict winner, archive and folder installers, and export verified.")


def verify_dll_package(base, assets):
    packages = [p for p in (base / "Mods").glob("*/package.json")
                if json.loads(p.read_text())["name"] == "AuthoredDLL"]
    assert len(packages) == 1
    package = packages[0]
    metadata = json.loads(package.read_text())
    assert metadata["name"] == "AuthoredDLL" and metadata["report"]["skseDlls"] == 2
    with ZipFile(assets / "Imports/AuthoredDLL.zip") as fixture:
        assert len(fixture.namelist()) == 2
        for name in fixture.namelist():
            assert (package.parent / name).read_bytes() == fixture.read(name)
    print("Installed MOD DLL diagnosis and unchanged original game, profile and imported DLL bytes verified.")


def verify_dll(container, assets, summary):
    base = verify_original(container, assets, summary)
    assert len(list((base / "Mods").glob("*/package.json"))) == 3
    for original in (assets / "LegacyFileCheck").rglob("*"):
        if original.is_file():
            assert (base / "Mods" / original.relative_to(assets / "LegacyFileCheck")).read_bytes() == original.read_bytes()
    verify_dll_package(base, assets)


def verify_enb(container, assets, summary):
    base = verify_original(container, assets, summary)
    state = json.loads((base / "mods-state.json").read_text())
    profile, = state["profiles"]
    assert state["next"] == profile["id"] == "default"
    assert profile["plugins"] == [{"name": "Dragonborn.esm", "on": False}]
    assert len(profile["packages"]) == 2 and all(p["on"] for p in profile["packages"])
    names = set()
    allowed = {"enbseries.ini", "enbseries/enbeffect.fx", "enbseries/color/Fixture.png"}
    with ZipFile(assets / "Imports/00 AuthoredEnb.zip") as fixture:
        for package in profile["packages"]:
            root = base / "Mods" / package["id"]
            metadata = json.loads((root / "package.json").read_text())
            assert metadata["enbPresetOnly"] is True and metadata["plugins"] == [] and metadata["files"] == len(allowed)
            if metadata["name"] == "00 AuthoredEnb":
                assert profile["enbColorLut"] == {"package": package["id"], "file": "enbseries/color/Fixture.png"}
            names.add(metadata["name"])
            assert not any((root / "Data").iterdir())
            assert {p.relative_to(root / "EnbPreset").as_posix() for p in (root / "EnbPreset").rglob("*")
                    if p.is_file()} == allowed
            for name in allowed:
                assert (root / "EnbPreset" / name).read_bytes() == fixture.read("Preset/" + name)
    assert names == {"00 AuthoredEnb", "01 AuthoredEnbFolder"}
    assert not (base / "Views").exists() and not (base / "launch.json").exists()
    print("Bare ENB ZIP and folder import, original launch path, and unchanged game, saves and plugins verified.")


def verify_edited_ece_slot(original, edited):
    before = original.read_bytes().splitlines(keepends=True)
    after = edited.read_bytes().splitlines(keepends=True)
    assert len(before) == len(after)
    index, = [i for i, (a, b) in enumerate(zip(before, after)) if a != b]
    height = re.compile(rb"[ \t]*12[ \t]*,[ \t]*([+-]?[0-9]+(?:\.[0-9]+)?)[ \t]*(?:\r?\n)?")
    old_value, new_value = height.fullmatch(before[index]), height.fullmatch(after[index])
    assert old_value and float(old_value[1]) == -0.25
    assert new_value and 0.5 < float(new_value[1]) <= 1


def verify_ece_slot_from_authored_save(slot):
    lines = slot.read_bytes().decode("ascii").splitlines()
    assert lines[0] == "# CharacterMakingExtender face data" and "# version: 2.0" in lines
    rows = [line.split(",") for line in lines if line.strip() and not line.startswith("#")]
    assert len(rows) == 18 and all(len(parts) == 2 for parts in rows)
    expected = dict.fromkeys((13, 12, 15, 14, 16, 17, 18, 28, 29, 35, 36, 37, 39, 40, 41, 42, 43, 30), 0.0)
    expected.update({13: 0.5, 12: -0.375})
    assert {int(key): float(value) for key, value in rows} == expected


if __name__ == "__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    sub=parser.add_subparsers(dest="action",required=True)
    p=sub.add_parser("project")
    for arg in ("work","sdl","archive"):
        p.add_argument(arg,type=lambda s:Path(s).resolve())
    sub.add_parser("device")
    for action in ("verify", "verify-settings", "verify-dll", "verify-enb", "verify-ece"):
        v=sub.add_parser(action)
        for arg in ("container","assets","summary"):
            v.add_argument(arg,type=Path)
    opts=parser.parse_args()
    if opts.action=="project":
        project(opts.work,opts.sdl,opts.archive)
    elif opts.action=="device":
        print(choose_device())
    elif opts.action=="verify":
        verify(opts.container,opts.assets,opts.summary)
    elif opts.action=="verify-settings":
        verify_settings(opts.container,opts.assets,opts.summary)
    elif opts.action=="verify-dll":
        verify_dll(opts.container,opts.assets,opts.summary)
    elif opts.action=="verify-ece":
        base = verify_original(opts.container, opts.assets, opts.summary)
        source = opts.assets / "FacePresets"
        stored = base / "Profile/Documents/My Games/Skyrim/CME_save"
        assert {p.name for p in source.iterdir()} == {p.name for p in stored.iterdir()}
        saves = stored.parent / "Saves"
        assert {p.name for p in saves.iterdir()} == {"Authored Save.ess", "Authored Save.skse"}
        launch = json.loads((opts.assets / "ece-mod-state.json").read_text(encoding="utf-8"))
        trial = launch["profiles"][-1]
        folder = base / "Profiles" / trial["id"] / "Documents/My Games/Skyrim"
        if os.environ.get("SKYRIM_TEST_ECE_TRIAL_UI") == "1":
            state = json.loads((base / "mods-state.json").read_text(encoding="utf-8"))
            copy, = [p for p in state["profiles"] if p.get("eceTrialId")]
            assert state["next"] == copy["eceSourceId"] == trial["id"]
            assert copy["id"] == copy["eceTrialId"] != trial["id"] and copy["name"] == "ECE"
            assert str(uuid.UUID(copy["id"])).upper() == copy["id"].upper()
            assert copy["packages"] == trial["packages"] and copy["plugins"] == trial["plugins"]
            expected_saves = {"Authored Save.ess", "Authored Save.skse", "Authored Face.ess"}
            assert {p.name for p in (folder / "Saves").iterdir()} == expected_saves
            for name in expected_saves:
                assert (folder / "Saves" / name).read_bytes() == (opts.assets / name).read_bytes()
            for item in source.iterdir():
                assert (folder / "CME_save" / item.name).read_bytes() == item.read_bytes()
            edited = folder / "CME_save/_2_commonTriRaces.slot"
            from_save = folder / "CME_save/_3_commonTriRaces.slot"
            named = folder / "CME_save/_4_commonTriRaces.slot"
            assert {p.name for p in (folder / "CME_save").iterdir()} == {p.name for p in source.iterdir()} | {edited.name, from_save.name, named.name}
            original = (source / "_1_commonTriRaces.slot").read_bytes()
            assert original.count(b"51, 0.00000") == 1
            assert named.read_bytes() == original.replace(b"51, 0.00000", b"51, 0.10")
            verify_edited_ece_slot(source / "_1_commonTriRaces.slot", edited)
            verify_ece_slot_from_authored_save(from_save)
            copied = base / "Profiles" / copy["id"]
            assert (copied / ".ece-edit-pending").is_file()
            assert (copied / "ECE Exports/Authored Head.nif").read_bytes() == (opts.assets / "Authored Head.nif").read_bytes()
            assert not (base / "Profiles" / trial["id"] / "ECE Exports").exists()
            assert not any(copied.rglob("*.slot")) and not any(copied.rglob("*.skse"))
            chosen, = copied.rglob("*.ess")
            assert chosen.relative_to(copied).as_posix() == "Documents/My Games/Skyrim/Saves/Authored Face.ess"
            assert chosen.read_bytes() == (opts.assets / chosen.name).read_bytes()
            print("Verified edited and save-derived slots, original bytes, profile isolation, trial selection and interruption fallback.")
        else:
            assert not any(folder.rglob("*.slot")) and not any(folder.rglob("*.ess"))
            print("Skipped trial UI. Set SKYRIM_TEST_ECE_TRIAL_UI=1 to exercise the additional screens.")
        relative = Path("Data/meshes/CharacterMakingExtender/Presets/Nordpreset1.slot")
        for row in trial["packages"]:
            expected = (opts.assets / "EceMods" / row["id"] / relative).read_bytes()
            assert (base / "Mods" / row["id"] / relative).read_bytes() == expected
        assert (base / "Views" / trial["id"] / relative).read_bytes() == expected
    else:
        verify_enb(opts.container,opts.assets,opts.summary)
