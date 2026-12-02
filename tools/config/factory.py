"""Assemble or verify a virgin-device factory image without opening a probe."""
import argparse
import hashlib
import json
import os
import struct
import sys
import tempfile
from pathlib import Path

import board_config as board

sys.path.insert(0, str(board.ROOT / "tools/image"))
import uff_image

PLAN = "factory.json"
BINARY = "factory.bin"


def digest(data):
    return hashlib.sha256(data).hexdigest()


def bounded(path, maximum):
    with path.open("rb") as stream:
        data = stream.read(maximum + 1)
    if not 0 < len(data) <= maximum:
        raise ValueError(f"{path.name}: empty or too large")
    return data


def check_vectors(payload, address, profile):
    if len(payload) < 16:
        raise ValueError("truncated Cortex-M vector table")
    stack, *handlers = struct.unpack_from("<IIII", payload)
    ram = profile["sram_base"]
    if stack % 8 or not ram < stack <= ram + profile["sram_size"] - 2048:
        raise ValueError("invalid initial stack for selected board")
    for handler in handlers:
        pos = (handler & ~1) - address
        if not handler & 1 or pos < 16 or pos + 2 > len(payload):
            raise ValueError("invalid Reset/NMI/HardFault entry")
        if payload[pos + 1] & 0xf8 >= 0xe8 and pos + 4 > len(payload):
            raise ValueError("truncated initial Thumb-2 instruction")


def checked_payload(profile, name, data, app_key, app_key_id, root_key):
    root = name in ("stage1a", "stage1b")
    manifest = uff_image.verify_image(data, root_key if root else app_key)
    address = profile["addresses"][name]
    if (len(data) > profile["partitions"][name][1] or
            manifest["link_address"] != address or manifest["kind"] != (2 if root else 1)
            or manifest["key_id"] != (profile["root_key_id"] if root else app_key_id)
            or manifest["envelope_size"] != profile["envelope_size"]
            or any(manifest[k] != profile[k] for k in ("vendor_id", "product_id", "component_id"))
            or not manifest["hardware_min"] <= profile["hardware_revision"] <= manifest["hardware_max"]
            or uff_image.parse_semver(manifest["minimum_boot"]) > uff_image.parse_semver(profile["boot_version"])):
        raise ValueError(f"{name}: signed policy or link address does not match board")
    if root and manifest["security_counter"] > profile["partitions"]["root_floor"][1]:
        raise ValueError("Stage 1 counter exceeds the board software floor capacity")
    payload = data[manifest["envelope_size"]:]
    check_vectors(payload, address, profile)
    if root and payload[512:552] != board.build_identity(profile, app_key, app_key_id):
        raise ValueError(f"{name}: embedded layout/key identity mismatch")
    return payload


def build(segments, profile, app_key, app_key_id, root_key, boot_hash):
    parts = profile["partitions"]
    required = {"boot", "primary"} | ({"stage1a", "stage1b"} if "stage1a" in parts else set())
    if set(segments) != required:
        raise ValueError(f"required factory segments: {sorted(required)}")
    image = bytearray(b"\xff" * profile["total_flash"])
    records = []
    expected_identity = board.build_identity(profile, app_key, app_key_id)
    for name, data in sorted(segments.items(), key=lambda pair: parts[pair[0]][0]):
        offset, capacity = parts[name]
        if not 0 < len(data) <= capacity:
            raise ValueError(f"{name}: empty input or partition overflow")
        address = profile["flash_base"] + offset
        if name == "boot":
            if digest(data) != boot_hash.lower():
                raise ValueError("root Boot binary differs from authorized SHA-256")
            check_vectors(data, address, profile)
            if data[512:552] != expected_identity:
                raise ValueError("root Boot embedded layout/key identity mismatch")
        else:
            checked_payload(profile, name, data, app_key, app_key_id, root_key)
        image[offset:offset + len(data)] = data
        records.append({"partition": name, "address": profile["flash_base"] + offset,
                        "size": len(data), "sha256": digest(data)})
    plan = {"schema": 1, "mode": "virgin-device", "board": profile["board"],
            "device": profile["device"], "boot_version": profile["boot_version"],
            "base": profile["flash_base"], "size": len(image),
            "sha256": digest(image), "segments": records}
    return bytes(image), plan


def verify_directory(directory, profile, pub, key_id, root, boot_hash):
    plan = json.loads(bounded(directory / PLAN, 65536))
    flash = bounded(directory / BINARY, profile["total_flash"])
    if not isinstance(plan, dict) or not isinstance(plan.get("segments"), list):
        raise ValueError("malformed factory plan")
    segments = {}
    for record in plan["segments"]:
        name = record["partition"]
        if name not in profile["partitions"] or name in segments:
            raise ValueError("invalid or duplicate factory partition")
        offset, capacity = profile["partitions"][name]
        length = board.number(record["size"], "segment length", 1, capacity)
        segments[name] = flash[offset:offset + length]
    rebuilt, facts = build(segments, profile, pub, key_id, root, boot_hash)
    if flash != rebuilt or plan != facts:
        raise ValueError("factory bytes or plan differ from verified reconstruction")
    return facts


def stage1_plan(image, profile, app_key, app_key_id, root_key):
    if "stage1_staging" not in profile["partitions"]:
        raise ValueError("selected board has no Stage 1 work area")
    metadata = uff_image.inspect_image(image)
    bank = next((b for b in ("stage1a", "stage1b") if
                 profile["addresses"][b] == metadata["link_address"]), None)
    if bank is None:
        raise ValueError("Stage 1 must be linked for a declared bank")
    checked_payload(profile, bank, image, app_key, app_key_id, root_key)
    offset, size = profile["partitions"]["stage1_staging"]
    if len(image) > size:
        raise ValueError("Stage 1 staging overflow")
    return {"schema": 1, "mode": "stage1-maintenance", "board": profile["board"],
            "device": profile["device"], "staging_address": profile["flash_base"] + offset,
            "erase_limit": size, "target_bank": bank, "size": len(image),
            "sha256": digest(image), "file": "stage1.ufi"}


def maintain(args, profile, app_key, root_key):
    if args.action == "stage1":
        if not args.stage1 or args.out.exists():
            raise ValueError("supply --stage1 and a fresh output directory")
        image = bounded(args.stage1, profile["partitions"]["stage1_staging"][1])
        plan = stage1_plan(image, profile, app_key, args.key_id, root_key)
        args.out.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=args.out.parent) as temp:
            result = Path(temp) / "staging"
            result.mkdir()
            (result / "stage1.ufi").write_bytes(image)
            (result / "stage1.json").write_text(json.dumps(plan, indent=2) + "\n")
            os.rename(result, args.out)
    stored = bounded(args.out / "stage1.ufi", profile["partitions"]["stage1_staging"][1])
    actual = stage1_plan(stored, profile, app_key, args.key_id, root_key)
    if json.loads(bounded(args.out / "stage1.json", 65536)) != actual:
        raise ValueError("Stage 1 maintenance plan failed verification")
    print(f"{actual['target_bank']} through staging {actual['staging_address']:#x} sha256 {actual['sha256']}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=["build", "verify", "stage1", "verify-stage1"])
    parser.add_argument("--board", type=Path, required=True)
    parser.add_argument("--public-key", type=Path, required=True)
    parser.add_argument("--key-id", type=lambda n: int(n, 0), required=True)
    parser.add_argument("--root-public-key", type=Path)
    parser.add_argument("--root-key-id", type=lambda n: int(n, 0))
    parser.add_argument("--boot-sha256", help="approved digest of the raw root binary")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--stage1", type=Path, help="signed Stage 1 maintenance input")
    for name in ("boot", "primary", "stage1a", "stage1b"):
        parser.add_argument("--" + name, type=Path)
    args = parser.parse_args()
    try:
        pub = bounded(args.public_key, 65)
        root = bounded(args.root_public_key, 65) if args.root_public_key else None
        prof, _ = board.inputs(args.board, pub, args.key_id, root, args.root_key_id)
        if args.action in ("stage1", "verify-stage1"):
            maintain(args, prof, pub, root)
            return
        if not args.boot_sha256:
            raise ValueError("supply the independently approved --boot-sha256")
        if args.action == "build":
            segments = {}
            for name in ("boot", "primary", "stage1a", "stage1b"):
                path = getattr(args, name)
                if path:
                    segments[name] = bounded(path, prof["partitions"][name][1])
            data, manifest = build(segments, prof, pub, args.key_id, root, args.boot_sha256)
            # Publish a fresh pair together; refusing a pre-existing path
            # avoids mixing outputs from two configurations.
            args.out.parent.mkdir(parents=True, exist_ok=True)
            if args.out.exists():
                raise ValueError("choose a new factory output directory")
            with tempfile.TemporaryDirectory(dir=args.out.parent) as temp:
                result = Path(temp) / "verified"
                result.mkdir()
                (result / BINARY).write_bytes(data)
                (result / PLAN).write_text(json.dumps(manifest, indent=2) + "\n")
                verify_directory(result, prof, pub, args.key_id, root, args.boot_sha256)
                os.rename(result, args.out)
        facts = verify_directory(args.out, prof, pub, args.key_id, root, args.boot_sha256)
        print(f"{facts['board']} {facts['size']} bytes sha256 {facts['sha256']}")
    except (OSError, ValueError, KeyError, TypeError) as err:
        parser.exit(2, f"{err}\n")


if __name__ == "__main__":
    main()
