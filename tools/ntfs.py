"""Minimal read-only NTFS extractor: walks the master file table and writes every file out.

usage: python3 -I ntfs.py VOLUME.img OUTDIR
"""
import struct
import sys
from pathlib import Path

ATTRIBUTE_LIST, FILE_NAME, DATA, REPARSE = 0x20, 0x30, 0x80, 0xC0
ROOT = 5


class Volume:
    def __init__(self, path):
        self.f = open(path, "rb")
        boot = self.f.read(512)
        if boot[3:11] != b"NTFS    ":
            raise ValueError("not NTFS")
        sector, per_cluster = struct.unpack_from("<HB", boot, 11)
        self.cluster = sector * per_cluster
        raw = struct.unpack_from("<b", boot, 0x40)[0]
        self.record = 1 << -raw if raw < 0 else raw * self.cluster
        mft_at = struct.unpack_from("<Q", boot, 0x30)[0] * self.cluster
        self.f.seek(mft_at)
        first = self.fixup(bytearray(self.f.read(self.record)))
        self.mft = self.content([a for a in self.attributes(first) if a["type"] == DATA])

    def fixup(self, rec):
        """The last two bytes of each 512-byte sector are swapped out on disk."""
        if rec[:4] != b"FILE":
            return None
        offset, count = struct.unpack_from("<HH", rec, 4)
        for i in range(1, count):
            end = 512 * i
            if rec[end - 2:end] != rec[offset:offset + 2]:
                raise ValueError("torn record")
            rec[end - 2:end] = rec[offset + 2 * i:offset + 2 * i + 2]
        return bytes(rec)

    def attributes(self, rec):
        pos = struct.unpack_from("<H", rec, 0x14)[0]
        while pos + 8 <= len(rec):
            kind, length = struct.unpack_from("<II", rec, pos)
            if kind == 0xFFFFFFFF or length == 0:
                return
            body = rec[pos:pos + length]
            non_resident, name_len, name_off, flags = struct.unpack_from("<BBHH", body, 8)
            attr = {"type": kind, "flags": flags,
                    "name": body[name_off:name_off + 2 * name_len].decode("utf-16-le")}
            if non_resident:
                attr["first_vcn"] = struct.unpack_from("<Q", body, 0x10)[0]
                run_off, unit = struct.unpack_from("<HH", body, 0x20)
                attr["unit"] = unit
                attr["size"], attr["valid"] = struct.unpack_from("<QQ", body, 0x30)
                attr["runs"] = self.runs(body[run_off:])
            else:
                size, off = struct.unpack_from("<IH", body, 0x10)
                attr["value"] = body[off:off + size]
            yield attr
            pos += length

    @staticmethod
    def runs(data):
        """[(cluster count, first cluster or None for a hole)]"""
        out, pos, lcn = [], 0, 0
        while data[pos]:
            ln, on = data[pos] & 15, data[pos] >> 4
            pos += 1
            count = int.from_bytes(data[pos:pos + ln], "little")
            pos += ln
            if on:
                lcn += int.from_bytes(data[pos:pos + on], "little", signed=True)
                pos += on
                out.append((count, lcn))
            else:
                out.append((count, None))
        return out

    def content(self, pieces):
        """The bytes of one stream, given its attribute pieces (more than one if the file
        needed an attribute list)."""
        if "value" in pieces[0]:
            return pieces[0]["value"]
        pieces = sorted(pieces, key=lambda a: a["first_vcn"])
        head = pieces[0]
        runs = [r for a in pieces for r in a["runs"]]
        if head["flags"] & 0x4000:
            raise ValueError("encrypted stream")
        if head["flags"] & 0x00FF:
            data = self.decompress_units(runs, 1 << head["unit"])
        else:
            data = b"".join(self.clusters(count, lcn) for count, lcn in runs)
        data = data[:head["size"]].ljust(head["size"], b"\0")
        return data[:head["valid"]] + bytes(head["size"] - head["valid"])

    def clusters(self, count, lcn):
        if lcn is None:
            return bytes(count * self.cluster)
        self.f.seek(lcn * self.cluster)
        return self.f.read(count * self.cluster)

    def decompress_units(self, runs, unit):
        flat = []
        for count, lcn in runs:
            flat.extend([None] * count if lcn is None else range(lcn, lcn + count))
        out = bytearray()
        for i in range(0, len(flat), unit):
            part = flat[i:i + unit]
            real = b"".join(self.clusters(1, c) for c in part if c is not None)
            size = len(part) * self.cluster
            if not real:
                out += bytes(size)  # hole
            elif len(real) == size:
                out += real  # stored uncompressed
            else:
                out += lznt1(real)[:size].ljust(size, b"\0")
        return bytes(out)

    def files(self):
        """Yields (record number, is_directory, [(parent, name)], {stream: pieces}, reparse)."""
        records = {}
        for number in range(len(self.mft) // self.record):
            rec = self.fixup(bytearray(self.mft[number * self.record:(number + 1) * self.record]))
            if rec and struct.unpack_from("<H", rec, 0x16)[0] & 1:
                records[number] = rec
        for number, rec in records.items():
            if struct.unpack_from("<Q", rec, 0x20)[0]:
                continue  # extension record, read through its base
            attrs = list(self.attributes(rec))
            listing = [a for a in attrs if a["type"] == ATTRIBUTE_LIST]
            if listing:
                data, pos, extra = self.content(listing), 0, set()
                while pos + 26 <= len(data):
                    length = struct.unpack_from("<H", data, pos + 4)[0]
                    extra.add(struct.unpack_from("<Q", data, pos + 16)[0] & (1 << 48) - 1)
                    pos += length
                for other in sorted(extra - {number}):
                    attrs += self.attributes(records[other])
            names, streams, reparse = [], {}, None
            for a in attrs:
                if a["type"] == FILE_NAME:
                    v = a["value"]
                    if v[65] != 2:  # skip DOS 8.3 aliases
                        names.append((int.from_bytes(v[:6], "little"),
                                      v[66:66 + 2 * v[64]].decode("utf-16-le")))
                elif a["type"] == DATA:
                    streams.setdefault(a["name"], []).append(a)
                elif a["type"] == REPARSE:
                    reparse = a
            yield number, bool(struct.unpack_from("<H", rec, 0x16)[0] & 2), names, streams, reparse


def lznt1(data):
    out, pos = bytearray(), 0
    while pos + 2 <= len(data):
        header = struct.unpack_from("<H", data, pos)[0]
        if not header:
            break
        pos += 2
        end = pos + (header & 0x0FFF) + 1
        if not header & 0x8000:
            out += data[pos:end]
        else:
            start = len(out)
            while pos < end:
                flags = data[pos]
                pos += 1
                for bit in range(8):
                    if pos >= end:
                        break
                    if not flags >> bit & 1:
                        out.append(data[pos])
                        pos += 1
                        continue
                    token = struct.unpack_from("<H", data, pos)[0]
                    pos += 2
                    offset_bits = max(4, (len(out) - start - 1).bit_length())
                    length_bits = 16 - offset_bits
                    distance = (token >> length_bits) + 1
                    for _ in range((token & (1 << length_bits) - 1) + 3):
                        out.append(out[-distance])
        pos = end
    return bytes(out)


def main():
    volume, out = Volume(sys.argv[1]), Path(sys.argv[2])
    entries = list(volume.files())
    parents = {n: names[0] for n, is_dir, names, _, _ in entries if is_dir and names}

    def directory(number, depth=0):
        if number == ROOT:
            return Path()
        if depth > 64:
            raise ValueError("directory loop")
        parent, name = parents[number]
        return directory(parent, depth + 1) / safe(name)

    def safe(name):
        if name in ("", ".", "..") or "/" in name or "\0" in name:
            raise ValueError(f"unsafe name {name!r}")
        return name

    out.mkdir(parents=True)
    counts = {"files": 0, "directories": 0, "reparse points": 0, "bytes": 0}
    other_streams, failed = {}, []
    for number, is_dir, names, streams, reparse in sorted(entries, key=lambda e: e[0]):
        if number < 24 or not names:  # NTFS's own metadata files
            continue
        for stream in streams:
            if stream:
                other_streams[stream] = other_streams.get(stream, 0) + 1
        if reparse:
            counts["reparse points"] += 1
        data = None
        for parent, name in names:  # one pass per hard link
            try:
                path = out / directory(parent) / safe(name)
                if is_dir:
                    path.mkdir(parents=True, exist_ok=True)
                    counts["directories"] += 1
                    continue
                if data is None:
                    data = volume.content(streams[""]) if "" in streams else b""
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(data)
                counts["files"] += 1
                counts["bytes"] += len(data)
            except (ValueError, KeyError, IndexError, OSError) as e:
                failed.append(f"{name}: {e}")
    print(counts)
    print("named streams:", dict(sorted(other_streams.items(), key=lambda i: -i[1])[:10]))
    print(len(failed), "failures", failed[:5])


if __name__ == "__main__":
    main()
