#!/usr/bin/env python3
"""Deploy a validated four-board bundle to available enrolled USB readers."""

import argparse
from concurrent.futures import ThreadPoolExecutor, as_completed
from contextlib import contextmanager
import fcntl
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile
import zlib

from fleet_artifacts import BOARDS, SECTOR, TABLE_OFFSET, read_bundle, require


MAC_PATTERN = re.compile(r"(?:[0-9a-f]{2}:){5}[0-9a-f]{2}")


@contextmanager
def lock(path, nonblocking=False):
    with path.open("a") as stream:
        flags = fcntl.LOCK_EX | (fcntl.LOCK_NB if nonblocking else 0)
        fcntl.flock(stream, flags)
        yield


def parallel(tasks, action):
    failed = False
    with ThreadPoolExecutor(max_workers=len(tasks)) as pool:
        pending = {pool.submit(action, name, value): name for name, value in tasks.items()}
        for future in as_completed(pending):
            name = pending[future]
            try:
                print(f"{name}: {future.result()}", flush=True)
            except Exception as error:
                failed = True
                print(f"{name}: FAILED: {error}", file=sys.stderr, flush=True)
    return not failed


def active_app(entries, otadata):
    require(len(otadata) == 2 * SECTOR, "short OTA metadata read")
    sequences = []
    for offset in (0, SECTOR):
        record = otadata[offset:offset + 32]
        if record in (b"\xff" * 32, b"\x00" * 4 + b"\xff" * 28):
            continue
        sequence, state, crc = struct.unpack("<I20xII", record)
        require(0 < sequence < 0xFFFFFFFF and zlib.crc32(record[:4], 0xFFFFFFFF) == crc,
                "invalid OTA selection")
        # Never overwrite a trial slot or depend on bootloader rollback policy.
        require(state in (2, 3, 4, 0xFFFFFFFF), "OTA update is pending")
        if state in (2, 0xFFFFFFFF):
            sequences.append(sequence)
    if not sequences:
        require((0, 0) not in entries and otadata == b"\xff" * (2 * SECTOR),
                "bootloader selection does not prove an active OTA application")
        return entries[(0, 0x10)]
    slots = sorted(subtype for kind, subtype in entries if kind == 0 and 0x10 <= subtype <= 0x1F)
    return entries[(0, slots[(max(sequences) - 1) % len(slots)])]


def discover(devices):
    from serial.tools.list_ports import comports

    ports = {}
    for port in comports():
        if (port.vid, port.pid) == (0x303A, 0x1001) and port.serial_number:
            ports.setdefault(port.serial_number.lower(), []).append(port.device)
    connected = {}
    for name, mac in devices.items():
        matches = ports.get(mac, [])
        require(len(matches) <= 1, f"{name}: ambiguous USB identity {mac}")
        if matches:
            connected[name] = (mac, matches[0])
        else:
            print(f"{name}: unavailable on USB", flush=True)
    require(len({port for _, port in connected.values()}) == len(connected), "duplicate USB port")
    return connected


def validate_app(esptool, board, data):
    chip = esptool.targets.CHIP_DEFS[board.chip]
    image = esptool.bin_image.LoadFirmwareImage(board.chip, data)
    image.verify()
    require(image.chip_id == chip.IMAGE_CHIP_ID and image.data_length + 32 == len(data)
            and image.checksum == image.calculate_checksum() and image.append_digest
            and image.stored_digest == image.calc_digest, "invalid ESP application")
    tags = re.findall(rb"CROSSPOINT-BOARD-V1:([a-z0-9_-]+);", data)
    require(tags == [board.tag.encode()], "installed or candidate application board tag differs")


def read_installed_app(read, address, size):
    # The ESP image length is not stored in its header. Walk its segment headers
    # before reading and authenticating the complete application within the slot.
    header = read(address, 24)
    require(len(header) == 24 and header[0] == 0xe9 and 0 < header[1] <= 16 and header[23] == 1,
            "active application has no complete ESP image header")
    offset = 24
    for _ in range(header[1]):
        require(offset + 8 <= size, "installed application segment is outside the slot")
        _, length = struct.unpack("<II", read(address + offset, 8))
        offset += 8 + length
    length = (offset // 16 + 1) * 16 + 32
    require(length <= size, "installed application extends beyond the active slot")
    data = read(address, length)
    require(len(data) == length, "incomplete installed application read")
    return data


def sync_directory(path):
    fd = os.open(path, os.O_RDONLY)
    try:
        os.fsync(fd)
    finally:
        os.close(fd)


def record_pending(path, intent):
    temp = path.with_suffix(".tmp")
    with temp.open("w") as stream:
        json.dump(intent, stream, sort_keys=True)
        stream.flush()
        os.fsync(stream.fileno())
    temp.replace(path)
    sync_directory(path.parent)


def usb_worker(args):
    name, mac, _ = args.usb_target
    require(name in BOARDS and MAC_PATTERN.fullmatch(mac), "invalid USB worker identity")
    directory = Path(tempfile.gettempdir()) / f"crosspoint-fleet-locks-{os.getuid()}"
    directory.mkdir(mode=0o700, exist_ok=True)
    require(not directory.is_symlink() and directory.stat().st_uid == os.getuid()
            and directory.stat().st_mode & 0o077 == 0, "unsafe USB lock directory")
    with lock(directory / f"{mac.replace(':', '')}.lock", nonblocking=True):
        return deploy_reader(args)


def deploy_reader(args):
    import esptool

    name, mac, port = args.usb_target
    require(discover({name: mac}).get(name) == (mac, port), "USB reader changed before opening the port")
    data, table, entries = read_bundle(args.bundle, args.manifest_digest)[name]
    board = BOARDS[name]
    validate_app(esptool, board, data)
    chip = esptool.targets.CHIP_DEFS[board.chip]
    with esptool.connect_esp(port=port, chip=board.chip, before="default-reset",
                             connect_attempts=4, open_port_attempts=2) as rom:
        security = rom.get_security_info()
        flags = security["parsed_flags"]
        require(":".join(f"{byte:02x}" for byte in rom.read_mac()) == mac
                and rom.IMAGE_CHIP_ID == security["chip_id"] == chip.IMAGE_CHIP_ID,
                "ROM identity differs from the selected reader")
        require(not flags["SECURE_BOOT_EN"] and not flags["SECURE_DOWNLOAD_ENABLE"]
                and security["flash_crypt_cnt"].bit_count() % 2 == 0, "protected flash requires recovery tooling")
        target = esptool.run_stub(rom)
        pending = args.logs / f"{name}-{mac.replace(':', '')}.pending.json"
        try:
            esptool.attach_flash(target)
            require(esptool.detect_flash_size(target) == "16MB", "unexpected flash capacity")

            def read(address, size):
                return esptool.read_flash(target, address, size, no_progress=True)

            live = read(TABLE_OFFSET, SECTOR)
            require(live == table.ljust(SECTOR, b"\xff"), "installed partition table differs from the bundle")
            ota, length = entries[(1, 0)]
            selected = read(ota, length)
            address, size = active_app(entries, selected)
            require(len(data) <= size, "application is too large for the active slot")
            intent = dict(board=name, mac=mac, manifest_sha256=args.manifest_digest, address=address, slot_size=size,
                          image_sha256=hashlib.sha256(data).hexdigest(), table_sha256=hashlib.sha256(live).hexdigest(),
                          selector_sha256=hashlib.sha256(selected).hexdigest())
            retry = pending.exists()
            if retry:
                require(json.loads(pending.read_text()) == intent,
                        f"interrupted deployment differs from current bundle or live selection: {pending}")
            digest = hashlib.md5(data).hexdigest()
            if target.flash_md5sum(address, len(data)) == digest:
                print(f"Already installed and verified at {address:#x}")
            else:
                require(not args.verify_only, "installed application differs from the bundle")
                target.change_baud(921600)
                require(read(TABLE_OFFSET, SECTOR) == live, "post-baud partition table read differs")
                if not retry:
                    validate_app(esptool, board, read_installed_app(read, address, size))
                    record_pending(pending, intent)
                esptool.write_flash(target, [(address, data)], compress=True)
                require(target.flash_md5sum(address, len(data)) == digest, "flash readback differs from the bundle")
                print(f"Application written and verified at {address:#x}")
            if pending.exists():
                pending.replace(pending.with_name(f"{name}-{intent['image_sha256']}.verified.json"))
                sync_directory(pending.parent)
        except Exception:
            if not pending.exists():
                try:
                    esptool.reset_chip(target)
                except Exception as reset_error:
                    print(f"{name}: reset after preflight failed: {reset_error}", file=sys.stderr)
            raise
        esptool.reset_chip(target)
    return True


def deploy(args):
    require(args.bundle.is_dir(), "bundle directory does not exist")
    raw = (args.bundle / "manifest.json").read_bytes()
    require(args.commit and re.fullmatch(r"[a-f0-9]{40}|[a-f0-9]{64}", args.commit)
            and json.loads(raw)["commit"] == args.commit, "expected full Git commit differs from bundle")
    digest = hashlib.sha256(raw).hexdigest()
    read_bundle(args.bundle, digest)
    devices = {}
    for item in args.device:
        name, _, mac = item.lower().partition("=")
        require(name in BOARDS and MAC_PATTERN.fullmatch(mac), f"invalid board=MAC entry: {item}")
        require(name not in devices and mac not in devices.values(), "duplicate board or MAC")
        devices[name] = mac
    connected = discover(devices)
    require(connected, "none of the selected readers are available on USB")

    def run(name, device):
        log = args.logs / f"{name}.log"
        with log.open("w") as stream:
            command = [sys.executable, __file__, "--manifest-digest", digest, "--bundle", str(args.bundle.resolve()),
                       "--logs", str(args.logs.resolve()), "--usb-target", name, *device]
            if args.verify_only:
                command.append("--verify-only")
            result = subprocess.run(command, stdout=stream, stderr=subprocess.STDOUT)
        require(result.returncode == 0, f"USB operation failed, see {log}")
        return f"application verified, see {log}"

    args.logs.mkdir(parents=True, exist_ok=True)
    with lock(args.logs / "deploy.lock", nonblocking=True):
        return parallel(connected, run)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bundle", type=Path, required=True)
    parser.add_argument("--commit", help="expected full Git commit of the bundle (required for deployment)")
    parser.add_argument("--logs", type=Path, default=Path("fleet-logs"))
    choice = parser.add_mutually_exclusive_group(required=True)
    choice.add_argument("--device", action="append", metavar="BOARD=MAC")
    choice.add_argument("--usb-target", nargs=3, help=argparse.SUPPRESS)
    parser.add_argument("--manifest-digest", help=argparse.SUPPRESS)
    parser.add_argument("--verify-only", action="store_true", help="enter download mode and verify without writing")
    args = parser.parse_args()
    try:
        return usb_worker(args) if args.usb_target else deploy(args)
    except Exception as error:
        print(f"fleet: {error}", file=sys.stderr)
        return False


if __name__ == "__main__":
    sys.exit(0 if main() else 1)
