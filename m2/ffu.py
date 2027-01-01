"""Reads a Full Flash Update (.ffu) file: checks its hashes and rebuilds the disk partitions.

Layout: security header, catalog, hash table | image header, manifest | store header,
block descriptors | payload. Each section is padded to the chunk size.

usage: python3 -I ffu.py IMAGE.ffu OUTDIR [PARTITION ...]
"""
import hashlib
import struct
import sys
from pathlib import Path

SECTOR = 512


def align(n, to):
    return (n + to - 1) // to * to


class Ffu:
    def __init__(self, path):
        self.f = open(path, "rb")
        size, sig, chunk_kb, alg, cat_len, table_len = struct.unpack("<I12sIIII", self.read(0, 32))
        if sig != b"SignedImage " or alg != 0x800C:
            raise ValueError("not a SHA-256 signed FFU")
        self.chunk = chunk_kb * 1024
        self.catalog = self.read(size, cat_len)
        self.hash_table = self.read(size + cat_len, table_len)
        self.image_start = align(size + cat_len + table_len, self.chunk)

        size, sig, manifest_len, _ = struct.unpack("<I12sII", self.read(self.image_start, 24))
        if sig != b"ImageFlash  ":
            raise ValueError("no image header")
        self.manifest = self.read(self.image_start + size, manifest_len).decode("latin-1")
        store = align(self.image_start + size + manifest_len, self.chunk)

        head = self.read(store, 248)
        self.platform = head[12:204].split(b"\0")[0].decode()
        (self.block, writes, write_len, _validates, validate_len) = struct.unpack_from("<5I", head, 204)
        table = self.read(store + 248 + validate_len, write_len)
        self.descriptors = []  # (block_count, [(access_method, block_index)])
        pos = 0
        for _ in range(writes):
            locations, blocks = struct.unpack_from("<II", table, pos)
            pos += 8
            self.descriptors.append(
                (blocks, [struct.unpack_from("<II", table, pos + 8 * i) for i in range(locations)]))
            pos += 8 * locations
        self.payload = align(store + 248 + validate_len + write_len, self.chunk)

    def read(self, offset, length):
        self.f.seek(offset)
        data = self.f.read(length)
        if len(data) != length:
            raise ValueError("file is truncated")
        return data

    def verify(self):
        """Every chunk from the image header to the end must match the hash table."""
        self.f.seek(self.image_start)
        count = len(self.hash_table) // 32
        for i in range(count):
            data = self.f.read(self.chunk)
            if hashlib.sha256(data).digest() != self.hash_table[32 * i:32 * i + 32]:
                raise ValueError(f"chunk {i} does not match its hash")
        if self.f.read(1):
            raise ValueError("data after the last hashed chunk")
        return count

    def blocks(self):
        """Yields (byte offset on the disk, block data). Blocks placed from the disk's end
        (the backup partition table) are skipped."""
        pos = self.payload
        for count, locations in self.descriptors:
            data = self.read(pos, count * self.block)
            pos += count * self.block
            for method, index in locations:
                if method == 0:
                    yield index * self.block, data


def partitions(disk_blocks):
    """GPT partitions as {name: (start byte, length in bytes)}."""
    start = disk_blocks[0]
    if start[SECTOR:SECTOR + 8] != b"EFI PART":
        raise ValueError("no GPT")
    entry_lba, count, entry_size = struct.unpack_from("<QII", start, SECTOR + 72)
    result = {}
    for i in range(count):
        entry = start[entry_lba * SECTOR + i * entry_size:][:entry_size]
        if len(entry) < 128 or entry[:16] == bytes(16):
            continue
        first, last = struct.unpack_from("<QQ", entry, 32)
        name = entry[56:128].decode("utf-16-le").split("\0")[0]
        result[name] = (first * SECTOR, (last - first + 1) * SECTOR)
    return result


def main():
    image, out, wanted = sys.argv[1], Path(sys.argv[2]), sys.argv[3:]
    ffu = Ffu(image)
    print(next(l for l in ffu.manifest.splitlines() if l.startswith("OSVersion")))
    print("platform", ffu.platform)
    print(f"{ffu.verify()} chunks match the hash table")
    out.mkdir(parents=True, exist_ok=True)
    (out / "catalog.cat").write_bytes(ffu.catalog)
    (out / "hashtable.bin").write_bytes(ffu.hash_table)

    # A flash can write block 0 more than once (a blank table first); the last copy with a
    # partition table wins.
    first = None
    for offset, data in ffu.blocks():
        if offset == 0 and data[SECTOR:SECTOR + 8] == b"EFI PART":
            first = data
    if first is None:
        raise ValueError("no GPT")
    table = partitions({0: first})
    for name, (start, length) in table.items():
        print(f"{name:24} {length / 1e6:10.1f} MB")
    for name in wanted:
        start, length = table[name]
        path = out / f"{name}.img"
        with open(path, "wb") as dst:  # sparse: unwritten blocks read as zero
            dst.truncate(length)
            for offset, data in ffu.blocks():
                lo, hi = max(offset, start), min(offset + len(data), start + length)
                if lo < hi:
                    dst.seek(lo - start)
                    dst.write(data[lo - offset:hi - offset])
        print("wrote", path)


if __name__ == "__main__":
    main()
