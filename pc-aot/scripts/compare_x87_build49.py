#!/usr/bin/env python3
"""Relink Build 49 and an x87-only variant from private Windows build records."""

import argparse
from concurrent.futures import ThreadPoolExecutor, as_completed
from hashlib import sha256
import json
from pathlib import Path
import sys
from tempfile import mkdtemp

from build_title_guest import command, digest, import_symbols, link_command, output, toolchain
from x87_top_trial import prepare_sources


GUEST_SHA256 = "4781ea86d95a6be5ec6d7722936aeb900fec65f9b3e9b08242cbe9101059c686"
TABLE_SHA256 = "36f090d8a1793bb98114f7a53f420ef9089affa18c7789182c91391d862fad14"
DECLARATIONS_SHA256 = "f9471cecd68614211a1d3dabfd31d5700d0b751ee782039263e4c65e45e24b53"
RECORDS = {
    "menu-focus-relink.json": "237408e427559765e09c65e5e563f9931a3542069640090d919044e3df8c6df3",
    "assembly-ready/compile-contract.json": "71c4cae0e60a72bd402c8da332deb3cec181bbdb636c8475cfc2bc12efb7dac3",
    "objects.rsp": "34f2da3e91940564be9be6aac89ac2cb836e1c0f2a2bae4105695dafd01d91fc",
    "exports.txt": "4b40f448d6f2f1c3373fb1b2d32b44552229c0e5e6118c782eddf959231c4056",
}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def verify_file(path, expected):
    actual = digest(path)
    require(actual == expected, f"Build 49 input differs: {path}")
    return actual


def write_json(path, value):
    path.write_text(json.dumps(value, indent=2) + "\n", encoding="utf-8")


def load_baseline(reference, llvm_bin):
    for name, expected in RECORDS.items():
        verify_file(reference / name, expected)
    receipt = json.loads((reference / "menu-focus-relink.json").read_bytes())
    contract = json.loads((reference / "assembly-ready/compile-contract.json").read_bytes())
    require(receipt["sha256"] == GUEST_SHA256, "Expected the guest shipped in Build 49")
    verify_file(reference / "SkyrimGuest.framework/SkyrimGuest", GUEST_SHA256)

    tool = toolchain(llvm_bin, Path(contract["toolchain"]["headers_path"]))
    require(tool["identity"] == contract["toolchain"] and
            output([tool["clang"], "--version"]) == contract["compiler"],
            "Build 49 compiler, linker or public headers differ")
    flags = contract["flags"]
    offset = len(tool["compile_flags"])
    runtime, generated, abi = map(Path, flags[offset + 1:-1:2])
    require(flags == [*tool["compile_flags"], "-I", str(runtime), "-I", str(generated),
                      "-I", str(abi), "-mcpu=apple-a12"], "Build 49 compile flags differ")
    for name, expected in contract["headers"].items():
        verify_file(runtime / name, expected)
    verify_file(generated / "funcs_exe.h", DECLARATIONS_SHA256)

    objects = [Path(line).resolve() for line in (reference / "objects.rsp").read_text(encoding="utf-8").splitlines()]
    require(len(objects) == receipt["translation_units"] == len({obj.name for obj in objects}),
            "Missing or duplicate Build 49 object")
    directories = {obj.parent for obj in objects if obj.parent != reference}
    require(len(directories) == 1, "Expected one Build 49 base object directory")
    base_objects = directories.pop()
    base = base_objects.parent
    overlays = {}
    for layer in ("classic-sources", "mod-hook-sources"):
        overlays.update({p.name: p for p in (base / layer).glob("exe_*.c")})
    performance = contract["guest_performance"]
    staged = sha256()
    for name, source in sorted(overlays.items()):
        staged.update(name.encode("ascii") + b"\0" + bytes.fromhex(digest(source)))
    require(len(overlays) == performance["preserved_units"] and
            staged.hexdigest() == performance["staged_units_sha256"], "Build 49 Classic/MOD sources differ")
    menu_unit = reference / "exe_263.c"
    overlays[menu_unit.name] = menu_unit
    table = generated / "exe_table.c"
    overlays[table.name] = table
    originals = []
    source_hashes = {}
    object_hashes = {}
    for obj in objects:
        if obj.parent == reference:
            object_hashes[obj.name] = verify_file(obj, receipt["new_objects"][obj.name])
            if obj.stem == menu_unit.stem:
                originals.append(menu_unit)
                source_hashes[menu_unit.name] = verify_file(menu_unit, receipt["menu_focus_advance_source_sha256"])
            continue
        stamp = json.loads(obj.with_suffix(".json").read_bytes())
        require(stamp["generated_declarations_sha256"] == DECLARATIONS_SHA256,
                f"Build 49 object used different declarations: {obj.name}")
        object_hashes[obj.name] = verify_file(obj, stamp["object_sha256"])
        name = obj.with_suffix(".c").name
        if name.startswith("exe_"):
            source = overlays.get(name, base / "combined-sources" / name)
            originals.append(source)
        else:
            source = abi / name
        source_hashes[name] = verify_file(source, stamp["source_sha256"])
    optimized = {name: expected for name, expected in performance["optimized_units"].items() if name != menu_unit.name}
    combined = {p.name: source_hashes[p.name] for p in originals if p.name not in overlays}
    require(combined == optimized and source_hashes[table.name] == TABLE_SHA256 and
            len(originals) == len(objects) - 3 and set(overlays) <= {p.name for p in originals},
            "Incomplete or altered Build 49 generated source map")
    return tool, flags, receipt, objects, originals, set(overlays), source_hashes, object_hashes


def link_variant(tool, build, objects, reference, receipt):
    build.mkdir(exist_ok=True)
    response = build / "objects.rsp"
    response.write_text("\n".join(map(str, objects)) + "\n", encoding="utf-8")
    imports, unexpected = import_symbols(tool, objects)
    write_json(build / "imports.json", {"system_imports": imports, "unexpected": unexpected})
    require(not unexpected and imports == receipt["system_imports"], "Build 49 system imports differ")
    framework = build / "SkyrimGuest.framework"
    framework.mkdir()
    binary = framework / "SkyrimGuest"
    command(link_command(tool, build, response, reference / "exports.txt", binary, imports), build / "link.log", 600)
    (framework / "Info.plist").write_bytes((reference / "SkyrimGuest.framework/Info.plist").read_bytes())
    result = {key: receipt[key] for key in ("schema", "translation_units", "target", "source_commit", "candidate_sha256",
                                           "discovery_sha256", "classic_skse_experiment", "mod_hook_groups")}
    result.update(framework=str(framework), sha256=digest(binary), bytes=binary.stat().st_size,
                  strict_link_succeeded=True, system_imports=imports, public_headers_only=True,
                  official_apple_sdk_used=False, signed=False, game_executed=False, physical_iphone_verified=False)
    write_json(build / "result.json", result)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reference", type=Path, help="Private Build 49 menu-focus relink directory")
    parser.add_argument("output_root", type=Path, help="Private parent directory for a separate comparison run")
    parser.add_argument("--llvm-bin", type=Path)
    parser.add_argument("--jobs", type=int, choices=range(1, 9), default=4)
    args = parser.parse_args()
    if sys.platform != "win32" or sys.version_info < (3, 12):
        parser.error("Use Windows and Python 3.12+ for the Build 49 toolchain")
    reference = args.reference.resolve()
    output_root = args.output_root.resolve()
    if any("private" not in {part.lower() for part in path.parts} for path in (reference, output_root)):
        parser.error("Reference and output directories must be under a private folder")
    output_root.mkdir(parents=True, exist_ok=True)
    work = Path(mkdtemp(prefix="build49-x87-", dir=output_root))
    print(f"Comparison directory: {work}", flush=True)
    tool, flags, receipt, objects, originals, protected, source_hashes, object_hashes = load_baseline(reference, args.llvm_bin)
    a = link_variant(tool, work / "A", objects, reference, receipt)
    require(a["sha256"] == GUEST_SHA256, "A relink did not reproduce the shipped Build 49 guest")
    print("A: exact Build 49 guest reproduced", flush=True)

    converted, header, trial = prepare_sources(originals, work / "B" / "sources", protected)
    changed = trial["changed_units"]
    require(changed.keys().isdisjoint(protected) and trial["preserved_units"] ==
            {name: source_hashes[name] for name in protected}, "A protected Build 49 unit changed")
    write_json(work / "source-comparison.json", {"reference": RECORDS, "A_sources": source_hashes,
                                                  "A_objects": object_hashes, "compile_flags": flags,
                                                  "compiler": output([tool["clang"], "--version"]),
                                                  "toolchain": tool["identity"], "x87_top_trial": trial})
    b_objects = work / "B" / "objects"
    b_objects.mkdir()
    b_logs = work / "B" / "logs"
    b_logs.mkdir()

    def compile_one(source):
        obj = b_objects / (source.stem + ".o")
        command([tool["clang"], *flags, "-include", header, "-c", source, "-o", obj], b_logs / (source.stem + ".log"))
        return obj

    print(f"B: compiling {len(changed)} modified units with {args.jobs} jobs", flush=True)
    replacements = {}
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        futures = [pool.submit(compile_one, s) for s in converted if s.name in changed]
        try:
            for count, future in enumerate(as_completed(futures), 1):
                obj = future.result()
                replacements[obj.name] = obj
                if count % 32 == 0 or count == len(futures):
                    print(f"B: {count}/{len(futures)} compiled", flush=True)
        except BaseException:
            for future in futures:
                future.cancel()
            raise
    b = link_variant(tool, work / "B", [replacements.get(obj.name, obj) for obj in objects], reference, receipt)
    require(a["sha256"] != b["sha256"], "The x87 trial should produce a different guest")
    write_json(work / "result.json", {"A": a, "B": b, "baseline_matches_build49": True,
                                     "strict_link_succeeded": True, "unexpected_imports": [],
                                     "changed_sources": len(changed), "protected_sources": len(protected),
                                     "reused_objects": len(objects) - len(replacements),
                                     "recompiled_objects": {name: digest(obj) for name, obj in sorted(replacements.items())}})
    print(f"B: strict link and original imports verified. Results: {work / 'result.json'}", flush=True)


if __name__ == "__main__":
    main()
