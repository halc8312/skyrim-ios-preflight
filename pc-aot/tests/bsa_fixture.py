"""Writes small classic Skyrim (version 104) BSA archives for tests. Hashes are zero: the reader does not use them."""
import struct
import zlib

BACKSLASH = chr(92)


def write_bsa(path, files, compress=False, embed_names=False, compress_only=()):
    """files: {'meshes/x/y.nif': bytes}. compress_only: paths whose compression is toggled against the archive default."""
    folders = {}
    for name, data in sorted(files.items()):
        folder, _, base = name.rpartition('/')
        folders.setdefault(folder.replace('/', BACKSLASH), []).append((base, data, name))
    flags = 0x3 | (0x4 if compress else 0) | (0x100 if embed_names else 0)
    names_block = b''.join(base.encode() + b'\0' for fl in folders.values() for base, _, _ in fl)
    header_size = 36
    folder_rec = len(folders) * 16
    block_size = sum(1 + len(f) + 1 + 16 * len(fl) for f, fl in folders.items())
    data_start = header_size + folder_rec + block_size + len(names_block)
    payloads, records, offset = [], [], data_start
    for f, fl in folders.items():
        for base, data, full in fl:
            toggled = full in compress_only
            comp = compress != toggled
            body = (struct.pack('<I', len(data)) + zlib.compress(data)) if comp else data
            if embed_names:
                nm = full.replace('/', BACKSLASH).encode()
                body = bytes([len(nm)]) + nm + body
            size = len(body) | (0x40000000 if toggled else 0)
            payloads.append(body)
            records.append((size, offset))
            offset += len(body)
    out = bytearray(b'BSA\0' + struct.pack('<IIIIIIIHH', 104, 36, flags, len(folders), len(files),
                                           sum(len(f) + 1 for f in folders), len(names_block), 0, 0))
    pos = header_size + folder_rec + len(names_block)
    for f, fl in folders.items():
        out += struct.pack('<QII', 0, len(fl), pos)
        pos += 1 + len(f) + 1 + 16 * len(fl)
    k = 0
    for f, fl in folders.items():
        out += bytes([len(f) + 1]) + f.encode() + b'\0'
        for base, data, full in fl:
            out += struct.pack('<QII', 0, records[k][0], records[k][1])
            k += 1
    out += names_block
    for p in payloads:
        out += p
    with open(path, 'wb') as fh:
        fh.write(out)
