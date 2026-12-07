"""Measure two authored x87 workloads with the pinned source-lock translator."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import platform
import statistics
import struct
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(ROOT / "tests"))
import test_call_flag_traffic as lift_tools
import test_x87_top as x87


def output(*args):
    return subprocess.check_output([str(a) for a in args], text=True).strip()


def assemble(temp, cc):
    # The same ELF32 object format on macOS and Linux; only our fixed loops.s.in
    # is ever opened. Local branches and calls must already be resolved.
    obj = temp / "loops.o"
    subprocess.run([cc, "-target", "i386-unknown-linux-gnu", "-x", "assembler", "-c", HERE / "loops.s.in", "-o", obj], check=True)
    data = obj.read_bytes()
    assert data[:6] == b"\x7fELF\x01\x01"
    offset = struct.unpack_from("<I", data, 32)[0]
    size, n, names_index = struct.unpack_from("<HHH", data, 46)
    sections = [struct.unpack_from("<10I", data, offset + size*i) for i in range(n)]

    def contents(section):
        return data[section[4]:section[4] + section[5]]

    def string(table, index):
        return table[index:table.index(0, index)].decode("ascii")

    names = contents(sections[names_index])
    named = {string(names, s[0]): s for s in sections}
    assert not any(s[1] in (4, 9) and s[5] for s in sections), "unresolved assembly relocation"
    table = named[".symtab"]
    strings = contents(sections[table[6]])
    symbols = {string(strings, name): 0x401000 + value
               for name, value, _, _, _, section in struct.iter_unpack("<IIIBBH", contents(table))
               if section == sections.index(named[".text"])}
    funcs = {}
    blocks = (("weighted", "weighted_ret", "weighted_end"),
              ("choose", "choose_after", "choose_ret", "choose_end"),
              ("adjust", "add_value", "subtract", "adjust_end"))
    for labels in blocks:
        bounds = [symbols[label] for label in labels]
        funcs[hex(bounds[0])] = list(zip(bounds, bounds[1:]))
    lift_tools.synthetic_pe(temp, funcs, contents(named[".text"]))
    return {labels[0]: symbols[labels[0]] for labels in blocks}


def benchmark(temp, cc):
    symbols = assemble(temp, cc)
    # Use the very same patched tree, toggling only its supported x87 switch.
    tree = lift_tools.build_tree(temp / "lifter", x87.NEW_PATCHES)
    flags = ["-std=gnu11", "-O1", "-fno-strict-aliasing", "-fwrapv", "-fsigned-char",
             "-fno-builtin", "-g0", "-DLB_STRICT_ORDER", "-DGAME_SKYRIM"]
    if platform.machine() == "arm64":
        flags.append("-mcpu=apple-a12")
    objects, declarations = [], []
    generated = {}
    for route, switch in (("off", "0"), ("on", "1")):
        out = temp / route
        lift_tools.lift(sys.executable, tree, temp, out, LIFT_X87TOP=switch)
        unit = out / "exe_00.c"
        source = unit.read_bytes()
        assert (b"top_ = c->top" in source) == (route == "on")
        generated[route] = sha256(source).hexdigest()
        rename = [f"-Df_{addr:X}={route}_{name}" for name, addr in symbols.items()]
        declarations.extend(f"void {route}_{name}(CPU *);" for name in ("weighted", "choose"))
        obj = temp / (route + ".o")
        subprocess.run([cc, *flags, *rename, "-w", "-I", tree / "runtime", "-I", out, "-c", unit, "-o", obj], check=True)
        objects.append(obj)
    (temp / "bench_entries.h").write_text("\n".join(declarations) + "\n")
    binary = temp / "run"
    subprocess.run([cc, *flags, "-I", tree / "runtime", "-I", temp, HERE / "bench.c", *objects, "-lm", "-o", binary], check=True)
    rows = [list(map(int, line.split())) for line in output(binary).splitlines()]
    result = dict(scope="authored-x87-cpu-loops", cpu=platform.machine(), system=platform.platform(),
                  compiler=output(cc, "--version").splitlines()[0], flags=flags, source=lift_tools.PIN,
                  generated_sha256=generated, initial_equivalence_cases=512, pairs={})
    if sys.platform == "darwin":
        result["cpu_model"] = output("/usr/sbin/sysctl", "-n", "machdep.cpu.brand_string")
    for kind, name in enumerate(("weighted", "choose")):
        pairs = [dict(index=p, first=("off", "on")[first], items=count, off_ns=off, on_ns=on)
                 for k, p, first, count, off, on in rows if k == kind]
        assert len(pairs) == 24 and sum(p["first"] == "off" for p in pairs) == 12
        deltas = [100 * (p["on_ns"] / p["off_ns"] - 1) for p in pairs]
        quartiles = statistics.quantiles(deltas, method="inclusive")
        result["pairs"][name] = dict(windows=pairs, off_ns_per_item=statistics.median(p["off_ns"]/p["items"] for p in pairs),
                                     on_ns_per_item=statistics.median(p["on_ns"]/p["items"] for p in pairs),
                                     median_paired_pct=statistics.median(deltas), iqr_pct=[quartiles[0], quartiles[2]],
                                     range_pct=[min(deltas), max(deltas)])
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="clang")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--require-apple", action="store_true")
    args = parser.parse_args()
    if args.require_apple and (sys.platform != "darwin" or platform.machine() != "arm64"):
        parser.error("an arm64 macOS Python and host are required")
    with tempfile.TemporaryDirectory(prefix="authored-x87-") as scratch:
        report = benchmark(Path(scratch), args.cc)
    args.output.write_text(json.dumps(report, indent=2) + "\n")
    for name, values in report["pairs"].items():
        print(name, {k: v for k, v in values.items() if k != "windows"}, flush=True)
