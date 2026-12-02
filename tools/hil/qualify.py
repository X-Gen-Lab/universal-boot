"""Collect one bounded physical power-cut observation from an authorized station."""
import argparse
import base64
import csv
import hashlib
import io
import json
import os
import re
import signal
import subprocess
import sys
from datetime import datetime, timezone
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
for name in ("config", "image", "update"):
    sys.path.insert(0, str(ROOT / "tools" / name))
import board_config
import factory
import uff_image
import uff_update

CASES = ("download-start", "download-checkpoint", "state-marker", "trial", "swap-copy")
INSTRUMENTS = {"debug_probe", "supply", "scope", "uart"}
OBSERVATIONS = ("before", "restart", "final")
MAX_CAPTURE = 4 * 1024 * 1024


def require(value, reason):
    if not value:
        raise ValueError(reason)


def text(value, name):
    require(isinstance(value, str) and 0 < len(value.strip()) <= 240, name)
    return value


def number(value, name, low, high):
    require(type(value) is int and low <= value <= high, name)
    return value


def checkpoints(profile, length):
    slot = "primary" if profile["strategy"] == "direct" else "secondary"
    base = profile["partitions"][slot][0]
    return [edge - base for edge in profile["sector_boundaries"] if base < edge < base + length]


def board_cases(strategy, interior):
    return [case for case in CASES if (case != "swap-copy" or strategy == "swap")
            and (case != "download-checkpoint" or interior)]


def load_station(path):
    station = json.loads(factory.bounded(path, 65536))
    require(isinstance(station, dict) and type(station.get("schema")) is int
            and station["schema"] == 1 and station.get("kind") in ("physical", "model"),
            "invalid station schema/kind")
    for name in ("station_id", "board", "device", "pcb_revision", "authorization",
                 "vdd_testpoint", "trigger_source"):
        text(station.get(name), name)
    uid = station.get("dut_uid")
    require(isinstance(uid, str) and re.fullmatch(r"[0-9a-f]{24}", uid)
            and uid not in ("0" * 24, "f" * 24), "expected a specific STM32 96-bit UID")
    instruments = station.get("instruments")
    require(isinstance(instruments, dict) and set(instruments) == INSTRUMENTS,
            "debug_probe, supply, scope and uart identities are required")
    for value in instruments.values():
        text(value, "instrument identity")
    argv = station.get("adapter")
    require(isinstance(argv, list) and 0 < len(argv) <= 32
            and all(isinstance(arg, str) and arg for arg in argv), "adapter argv")
    number(station.get("timeout_s"), "timeout_s", 1, 600)
    low = number(station.get("off_max_mv"), "off_max_mv", 0, 5000)
    number(station.get("on_min_mv"), "on_min_mv", low + 1, 6000)
    number(station.get("off_min_us"), "off_min_us", 1, 600_000_000)
    number(station.get("max_sample_gap_us"), "max_sample_gap_us", 1, station["off_min_us"])
    return station


def inputs(args):
    public = factory.bounded(args.public_key, 65)
    root = factory.bounded(args.root_public_key, 65) if args.root_public_key else None
    profile, _ = board_config.inputs(args.board, public, args.key_id, root, args.root_key_id)
    facts = factory.verify_directory(args.factory, profile, public, args.key_id,
                                     root, args.boot_sha256)
    candidate = factory.bounded(args.image, profile["partitions"]["primary"][1])
    factory.checked_payload(profile, "primary", candidate, public, args.key_id, root)
    new = uff_image.inspect_image(candidate)
    record = next(r for r in facts["segments"] if r["partition"] == "primary")
    with (args.factory / factory.BINARY).open("rb") as stream:
        stream.seek(record["address"] - facts["base"])
        old_bytes = stream.read(record["size"])
    require(factory.digest(old_bytes) == record["sha256"], "factory changed during verification")
    old = uff_image.inspect_image(old_bytes)
    require(new["security_counter"] >= old["security_counter"]
            and old["manifest_digest"] != new["manifest_digest"],
            "expected distinct authorized candidate above the factory floor")
    boot = next(r for r in facts["segments"] if r["partition"] == "boot")
    return {"boot_address": boot["address"], "boot_size": boot["size"],
            "partitions": {k: [facts["base"] + offset, size] for k, (offset, size)
                           in profile["partitions"].items()},
            "board": profile["board"], "device": profile["device"], "boot_version": profile["boot_version"],
            "strategy": profile["strategy"], "hardware_revision": profile["hardware_revision"],
            "board_sha256": factory.digest(args.board.read_bytes()),
            "factory_sha256": facts["sha256"], "boot_sha256": args.boot_sha256.lower(),
            "candidate_sha256": factory.digest(candidate), "candidate_size": len(candidate),
            "checkpoints": checkpoints(profile, len(candidate)),
            "old_manifest": old["manifest_digest"], "candidate_manifest": new["manifest_digest"],
            "candidate_counter": new["security_counter"], "candidate_version": new["version"]}, candidate


def invoke(station, request, output):
    # Separate files retain instrument failure output and avoid an unbounded pipe.
    action = request["action"]
    stdout = output / (action + ".json")
    stderr = output / (action + ".stderr")
    with stdout.open("xb") as out, stderr.open("xb") as err:
        child = subprocess.Popen(station["adapter"], stdin=subprocess.PIPE, stdout=out,
                                 stderr=err, start_new_session=True)
        try:
            child.communicate(json.dumps(request).encode(), timeout=station["timeout_s"])
        finally:
            if child.poll() is None:
                try:
                    os.killpg(child.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
                child.wait()
    require(child.returncode == 0, f"station {action} failed; see {stderr.name}")
    result = json.loads(factory.bounded(stdout, MAX_CAPTURE))
    require(isinstance(result, dict), "expected station JSON object")
    return result


def waveform(raw, limits):
    reader = csv.DictReader(io.StringIO(raw.decode("ascii"), newline=""))
    require(reader.fieldnames == ["t_us", "vdd_mv", "trigger"], "unexpected scope columns")
    samples = []
    edge = None
    for row in reader:
        require(len(samples) < 200_000, "too many scope samples")
        require(set(row) == set(reader.fieldnames) and None not in row.values(),
                "invalid scope row")
        t, mv, trigger = (int(row[k]) for k in reader.fieldnames)
        require(t >= 0 and 0 <= mv <= 10_000 and trigger in (0, 1), "invalid scope sample")
        if samples:
            require(0 < t - samples[-1][0] <= limits["max_sample_gap_us"], "scope sampling gap")
            if trigger and not samples[-1][2]:
                require(edge is None, "multiple trigger edges")
                edge = t
        samples.append((t, mv, trigger))
    require(len(samples) >= 4 and samples[0][2] == 0 and edge is not None
            and samples[0][1] >= limits["on_min_mv"]
            and samples[-1][1] >= limits["on_min_mv"], "missing powered baseline, trigger or restore")
    start = None
    dwell = 0
    for t, mv, _ in samples:
        if t < edge:
            require(mv >= limits["on_min_mv"], "rail fell before the specified trigger")
        elif mv <= limits["off_max_mv"]:
            if start is None:
                start = t
            dwell = max(dwell, t - start)
        else:
            start = None
    require(dwell >= limits["off_min_us"], "observed rail-off dwell too short")
    return {"samples": len(samples), "trigger_us": edge, "off_dwell_us": dwell,
            "min_mv": min(row[1] for row in samples), "max_mv": max(row[1] for row in samples)}


class CapturedStatus:
    """Adapt one raw request/reply pair to the production host status decoder."""
    def __init__(self, request, response):
        self.sent = uff_update.decode(request)
        self.received = uff_update.decode(response)

    def request(self, command):
        op, tag, body = self.sent
        reply, sequence, data = self.received
        require((op, body, reply, sequence) == (command, b"", command | 0x80, tag)
                and len(data) >= 4 and data[:4] == bytes(4), "unmatched or failed UART status")
        return data[4:]


def decode_blob(payload, maximum):
    require(isinstance(payload, str) and len(payload) <= ((maximum + 2) // 3) * 4,
            "oversized station observation")
    raw = base64.b64decode(payload, validate=True)
    require(0 < len(raw) <= maximum, "empty or oversized observation")
    return raw


def assess(reply, station, run, output):
    raw = decode_blob(reply["waveform"], 2 * 1024 * 1024)
    (output / "vdd.csv").write_bytes(raw)
    power = waveform(raw, station)
    trace = decode_blob(reply["trigger_trace"], 128 * 1024)
    (output / "trigger.bin").write_bytes(trace)
    states = {}
    for name in OBSERVATIONS:
        pair = reply["uart"][name]
        tx = decode_blob(pair["request"], 4096)
        rx = decode_blob(pair["response"], 4096)
        (output / (name + ".tx.bin")).write_bytes(tx)
        (output / (name + ".rx.bin")).write_bytes(rx)
        states[name] = uff_update.Client.status(CapturedStatus(tx, rx))
    before, restart, final = (states[k] for k in OBSERVATIONS)
    for obs in states.values():
        require(obs["transaction"] == run["transaction"]
                and obs["total"] == run["candidate_size"]
                and obs["manifest_digest"] == run["candidate_manifest"]
                and 0 <= obs["committed"] <= obs["received"] <= obs["total"],
                "UART observations belong to a different transaction/image or violate bounds")
    phases = {"download-start": "DOWNLOADING", "download-checkpoint": "DOWNLOADING", "trial": "TRIAL", "swap-copy": "INSTALLING"}
    if run["case"] in phases:
        require(before["phase"] == phases[run["case"]], "wrong pre-cut phase")
    if run["case"] in ("download-start", "download-checkpoint"):
        require(before["committed"] == 0 if run["case"] == "download-start"
                else before["committed"] in run["checkpoints"], "wrong physical download checkpoint")
        require(restart["received"] == restart["committed"] and
                restart["committed"] in [0, before["total"], *run["checkpoints"]]
                and restart["committed"] >= before["committed"], "durable checkpoint lost")
    if run["expect"] == "confirmed":
        require(final["phase"] == "IDLE" and final["last_result"] == "CONFIRMED"
                and final["confirmed_manifest_digest"] == run["candidate_manifest"]
                and final["security_floor"] >= run["candidate_counter"],
                "candidate confirmation or security floor mismatch")
    elif run["expect"] == "rolled-back":
        require(final["phase"] == "IDLE" and final["last_result"] == "ROLLED_BACK"
                and final["confirmed_manifest_digest"] == run["old_manifest"],
                "previous authenticated image was not restored")
    else:
        require(final["phase"] == "RECOVERY" and final["confirmed_slot"] is None,
                "expected an explicit recovery state")
    return power, states


def run_case(args):
    station = load_station(args.station)
    artifacts, image = inputs(args)
    require(args.case in board_cases(artifacts["strategy"], artifacts["checkpoints"]), "case unsupported by selected product strategy")
    require(args.expect != "rolled-back" or artifacts["strategy"] == "swap", "no old-image rollback")
    require(station["board"] == artifacts["board"] and station["device"] == artifacts["device"],
            "station and factory board mismatch")
    require(args.authorization == station["authorization"], "station authorization mismatch")
    number(args.transaction, "transaction", 2, 2**64 - 1)
    args.out.mkdir(parents=True, exist_ok=False)
    execution = dict(artifacts, case=args.case, expect=args.expect, transaction=args.transaction)
    identity = {k: station[k] for k in ("station_id", "kind", "board", "device", "dut_uid",
                                        "pcb_revision", "instruments", "vdd_testpoint", "trigger_source")}
    report = {"schema": 1, "began": datetime.now(timezone.utc).isoformat(),
              "authorization": args.authorization, "identity": identity, "run": execution,
              "physical_hil": "not_executed", "case_result": "incomplete",
              "limits": {k: station[k] for k in ("on_min_mv", "off_max_mv", "off_min_us", "max_sample_gap_us")}}
    nonce = os.urandom(16).hex()
    common = {"schema": 1, "nonce": nonce, "identity": identity, "authorization": args.authorization,
              "run": execution}
    try:
        identified = invoke(station, dict(common, action="identify"), args.out)
        require(identified.get("identity") == identity and identified.get("nonce") == nonce
                and identified.get("boot_sha256") == artifacts["boot_sha256"]
                and identified.get("confirmed_manifest") == artifacts["old_manifest"],
                "station identity, immutable boot readback or starting APP mismatch")
        if station["kind"] == "physical":
            report["physical_hil"] = "attempted"
        result = invoke(station, dict(common, action="capture", candidate=base64.b64encode(image).decode()), args.out)
        require(result.get("identity") == identity and result.get("nonce") == nonce
                and result.get("case") == args.case, "capture identity, run or trigger mismatch")
        report["power"], report["uart"] = assess(result, station, execution, args.out)
        report["case_result"] = "criteria_met" if station["kind"] == "physical" else "model_checked"
        if station["kind"] == "physical":
            report["physical_hil"] = "measured"
    except (OSError, ValueError, KeyError, TypeError, subprocess.SubprocessError) as err:
        report["error"] = str(err)
        raise
    finally:
        report["ended"] = datetime.now(timezone.utc).isoformat()
        report["runner_sha256"] = factory.digest(Path(__file__).read_bytes())
        report["evidence_sha256"] = {}
        for member in sorted(args.out.iterdir()):
            if member.is_file():
                with member.open("rb") as stream:
                    report["evidence_sha256"][member.name] = hashlib.file_digest(stream, "sha256").hexdigest()
        (args.out / "result.json").write_text(json.dumps(report, indent=2) + "\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="action", required=True)
    plan = sub.add_parser("plan")
    plan.add_argument("--board", type=Path, required=True)
    run = sub.add_parser("run")
    for flag in ("station", "board", "factory", "image", "public-key", "out"):
        run.add_argument("--" + flag, type=Path, required=True)
    run.add_argument("--key-id", type=lambda s: int(s, 0), required=True)
    run.add_argument("--root-public-key", type=Path)
    run.add_argument("--root-key-id", type=lambda s: int(s, 0))
    run.add_argument("--boot-sha256", required=True)
    run.add_argument("--case", choices=CASES, required=True)
    run.add_argument("--expect", choices=("confirmed", "rolled-back", "recovery"), required=True)
    run.add_argument("--transaction", type=int, required=True)
    run.add_argument("--authorization", required=True)
    args = parser.parse_args()
    try:
        if args.action == "plan":
            assembly = board_config.read_toml(args.board)
            require(board_config.BOARD_DEVICE.get(assembly.get("board")) == assembly.get("device")
                    and assembly.get("device") in board_config.BOARD_DEVICE.values(), "unknown board")
            profile = board_config.validate(assembly, board_config.read_toml(
                board_config.DEVICES / (assembly["device"] + ".toml")))
            print(json.dumps({"board": assembly["board"], "strategy": assembly["strategy"],
                              "cases": board_cases(profile["strategy"], checkpoints(profile, profile["partitions"]["primary"][1])),
                              "physical_hil": "not_executed"}))
        else:
            run_case(args)
    except (OSError, ValueError, KeyError, TypeError, subprocess.SubprocessError) as err:
        parser.exit(2, f"{err}\n")


if __name__ == "__main__":
    main()
