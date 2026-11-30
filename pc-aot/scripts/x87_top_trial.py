"""Apply the reviewed patch 0009 pass after Classic and MOD staging."""
from hashlib import sha256
import os
from pathlib import Path
import re
from tempfile import NamedTemporaryFile


PATCH = Path(__file__).resolve().parents[1] / "patches/skydream/0009-keep-x87-top-in-a-local.patch"
FUNCTION = re.compile(rb"^void f_([0-9A-F]+)\(CPU \*c\) \{\n.*?^\}\n", re.MULTILINE | re.DOTALL)
ALREADY_APPLIED = re.compile(rb"\b(?:ST87|FPUSH87|FPOP87|FSTATUS87)\(")


def load_pass():
    # Read the already tracked patch. The trial uses its exact pass and macros,
    # so there is only one implementation of the x87 stack rules to review.
    patch = PATCH.read_bytes()
    additions = "\n".join(line[1:] for line in patch.decode("utf-8").splitlines()
                          if line.startswith("+") and not line.startswith("+++"))
    first = "# ---- Patch 0009:"
    last = "# ---- end of patch 0009 ----"
    macro_start = "/* x87 stack position kept"
    macro_end = "#define FSTATUS87() fstatus_at(c, top_)"
    for anchor in (first, last, macro_start, macro_end):
        if additions.count(anchor) != 1:
            raise ValueError("Patch 0009 has an unexpected trial boundary")
    code = additions[additions.index(first):additions.index(last)]
    macros = additions[additions.index(macro_start):additions.index(macro_end) + len(macro_end)]
    namespace = {"re": re}
    exec(compile(code, str(PATCH), "exec"), namespace)
    header = ('#pragma once\n#include "lift_prelude.h"\n#ifndef ST87\n' + macros + "\n#endif\n").encode()
    return namespace["x87_pass"], header, sha256(patch).hexdigest()


def rewrite_unit(data, transform):
    if ALREADY_APPLIED.search(data):
        raise ValueError("The x87 trial requires a baseline without patch 0009 applied")

    def rewrite(match):
        if not any(token in match[0] for token in (b"ST(", b"fpush(", b"fpop(", b"fstatus(")):
            return match[0]
        address = int(match[1], 16)
        body = match[0].removesuffix(b"\n").decode("utf-8").split("\n")
        converted, _ = transform({address: body})
        return ("\n".join(converted[address]) + "\n").encode("utf-8")

    return FUNCTION.sub(rewrite, data)


def write_trial_file(path, data):
    if not path.exists():
        stream = NamedTemporaryFile(dir=path.parent, prefix=".x87-", delete=False)
        temporary = Path(stream.name)
        try:
            with stream:
                stream.write(data)
            try:
                # Publish the closed file in one step without overwriting a
                # completed output from a concurrent invocation.
                os.link(temporary, path)
                return
            except FileExistsError:
                pass
        finally:
            temporary.unlink()
    if path.read_bytes() != data:
        raise ValueError(f"Different x87 trial output already exists: {path.name}")


def prepare_sources(sources, destination, protected_names):
    """Protect all staged units and rewrite only the remaining generated functions."""
    transform, header_bytes, patch_digest = load_pass()
    destination.mkdir(parents=True, exist_ok=True)
    replacements = {}
    preserved = {}
    for source in sources:
        raw = source.read_bytes()
        if source.name in protected_names or source.name == "exe_table.c":
            preserved[source.name] = sha256(raw).hexdigest()
            continue
        new = rewrite_unit(raw, transform)
        if new != raw:
            trial = destination / source.name
            write_trial_file(trial, new)
            replacements[source.name] = sha256(new).hexdigest()
    if not replacements:
        raise ValueError("The x87 trial changed no non-protected translation units")
    header = destination / "trial_prelude.h"
    write_trial_file(header, header_bytes)
    evidence = {"patch_sha256": patch_digest, "header_sha256": sha256(header_bytes).hexdigest(),
                "preserved_units": preserved, "changed_units": replacements}
    return [destination / source.name if source.name in replacements else source for source in sources], header, evidence
