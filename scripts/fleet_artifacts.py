"""Shared reader profiles and bundle validation."""

from dataclasses import dataclass
import hashlib
import json
import re
import struct


@dataclass(frozen=True)
class Board:
    env: str
    chip: str
    tag: str
    app: int


BOARDS = {
    "x3": Board("default", "esp32c3", "x4", 0x10000),
    "x4pro": Board("x4pro", "esp32s3", "x4pro", 0x10000),
    "x4c": Board("x4c", "esp32s3", "x4c", 0x10000),
    "picco": Board("picco", "esp32s3", "picco", 0xE0000),
}
TABLE_OFFSET = 0x8000
SECTOR = 4096
FLASH_BYTES = 16 * 1024 * 1024


def require(condition, message):
    if not condition:
        raise ValueError(message)


def inspect_artifact(name, data, table):
    board = BOARDS[name]
    entries = partition_entries(table)
    chip_id = {"esp32c3": 5, "esp32s3": 9}[board.chip]
    require(len(data) > 32 and data[0] == 0xE9 and struct.unpack_from("<H", data, 12)[0] == chip_id,
            "application is for a different ESP chip")
    require(data[23] == 1 and hashlib.sha256(memoryview(data)[:-32]).digest() == data[-32:],
            "invalid ESP application digest")
    require(f"CROSSPOINT-BOARD-V1:{board.tag};".encode() in data, "application board tag differs")
    address, size = entries.get((0, 0x10), (0, 0))
    require(address == board.app and 0 < len(data) <= size, "application does not fit the expected slot")
    require((1, 0) in entries and entries[(1, 0)][1] == 2 * SECTOR, "unexpected OTA metadata layout")
    slots = {subtype for kind, subtype in entries if kind == 0 and 0x10 <= subtype <= 0x1f}
    require(slots == ({0x10} if name == "picco" else {0x10, 0x11}), "unexpected OTA slot layout")
    return entries


def partition_entries(table):
    entries = {}
    require(32 <= len(table) <= SECTOR, "unexpected partition table size")
    for position in range(0, min(len(table), 0xC00), 32):
        entry = table[position:position + 32]
        require(len(entry) == 32, "short partition entry")
        if entry[:2] == b"\xeb\xeb":
            require(entry[2:16] == b"\xff" * 14
                    and entry[16:] == hashlib.md5(table[:position]).digest(), "invalid partition table digest")
            require(all(byte == 255 for byte in table[position + 32:]), "unexpected partition table trailer")
            return entries
        magic, kind, subtype, address, size, _, flags = struct.unpack("<HBBII16sI", entry)
        key = kind, subtype
        require(magic == 0x50AA and key not in entries and size > 0 and
                address >= TABLE_OFFSET + SECTOR and address % SECTOR == 0 and
                size % SECTOR == 0 and address + size <= FLASH_BYTES,
                "invalid or duplicate flash partition")
        require(flags == 0, "unsupported partition flags")
        require(all(address + size <= start or address >= start + length for start, length in entries.values()),
                "overlapping flash partitions")
        entries[key] = address, size
    raise ValueError("partition table has no checksum")


def read_bundle(bundle, expected_digest=None):
    raw = (bundle / "manifest.json").read_bytes()
    require(expected_digest is None or hashlib.sha256(raw).hexdigest() == expected_digest, "bundle manifest changed")
    manifest = json.loads(raw)
    require(re.fullmatch(r"[0-9a-f]{40}|[0-9a-f]{64}", manifest["commit"]), "invalid Git commit")
    require(set(manifest["boards"]) == set(BOARDS), "bundle must contain all four profiles")
    artifacts = {}
    for name, hashes in manifest["boards"].items():
        directory = bundle / name
        data = (directory / "firmware.bin").read_bytes()
        table = (directory / "partitions.bin").read_bytes()
        entries = inspect_artifact(name, data, table)
        require(hashlib.sha256(data).hexdigest() == hashes["firmware"]
                and hashlib.sha256(table).hexdigest() == hashes["partitions"], "bundle digest mismatch")
        artifacts[name] = data, table, entries
    return artifacts
