"""Notify the host after the two LE task drains used by classic SKSE."""
from hashlib import sha256

from stage_slider import function_span


SITES = (
    ("exe_105.c", "fd98819fa0b94c2ac57c5b1b6be5268efd5532b0998ac2144e9486b6bc022904", "6910F0", "69110B"),
    ("exe_107.c", "c0a140d6fe5a3c86e3f0c970e669c8911f787ce14a72ff7da352e1c0c82e85d7", "69CBD0", "69D14D"),
)


def stage(root, prior):
    result = {}
    for name, expected, owner, ret in SITES:
        source = (root / "gen" / name).read_bytes()
        if sha256(source).hexdigest() != expected:
            raise ValueError(f"{name}: unreviewed LE task queue")
        staged = prior.get(name, source)
        stock = source[slice(*function_span(source, owner))]
        begin, end = function_span(staged, owner)
        anchor = f"    esp -= 4; M32(esp) = 0x{ret}u; SPILL(); f_6A0B30(c); RELOAD();\n".encode()
        if stock != staged[begin:end] or stock.count(anchor) != 1:
            raise ValueError(f"{name}: changed task queue caller")
        notice = (b"    if (skyrim_ece_nose_commit_selected) "
                  b"skyrim_ece_nose_commit_notify(c, SkyrimEceCommitTaskQueue, 0, NULL);\n")
        result[name] = (b'#include "PcGuestEceEdit.h"\n' + staged[:begin] +
                        stock.replace(anchor, anchor + notice) + staged[end:])
    return result
