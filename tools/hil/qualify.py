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
import work_orders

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


def board_plan(path):
    assembly = board_config.read_toml(path)
    require(board_config.BOARD_DEVICE.get(assembly.get("board")) == assembly.get("device")
            and assembly.get("device") in work_orders.RCC_CSR, "unknown board")
    device_path = board_config.DEVICES / (assembly["device"] + ".toml")
    profile = board_config.validate(assembly, board_config.read_toml(device_path))
    parts = profile["partitions"]
    interior = checkpoints(profile, parts["primary"][1])
    csr, mask = work_orders.RCC_CSR[profile["device"]]
    return {"board": profile["board"], "device": profile["device"], "product_id": profile["product_id"],
            "strategy": profile["strategy"], "board_sha256": factory.digest(path.read_bytes()),
            "device_sha256": factory.digest(device_path.read_bytes()), "program_unit": profile["program_unit"],
            "max_attempts": profile["max_attempts"], "uart": {"port": "USART2", "baud": 115200, "format": "8N1"},
            "ranges": {k: [profile["flash_base"] + offset, size] for k, (offset, size) in parts.items()},
            "vector_addresses": profile["addresses"], "download_checkpoints": interior,
            "rcc_csr_address": csr, "power_reset_mask": mask,
            "cases": board_cases(profile["strategy"], interior),
            "work_orders": work_orders.orders(profile, parts["primary"][1]),
            "physical_hil": "not_executed"}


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
    boot = next(r for r in facts["segments"] if r["partition"] == "boot")
    with (args.factory / factory.BINARY).open("rb") as stream:
        boot_region = stream.read(profile["partitions"]["boot"][1])
        require(factory.digest(boot_region[:boot["size"]]) == boot["sha256"]
                and boot_region[boot["size"]:] == b"\xff" * (profile["partitions"]["boot"][1] - boot["size"]),
                "factory boot partition changed during verification")
        stream.seek(record["address"] - facts["base"])
        old_bytes = stream.read(record["size"])
    require(factory.digest(old_bytes) == record["sha256"], "factory changed during verification")
    old = uff_image.inspect_image(old_bytes)
    require(new["security_counter"] >= old["security_counter"]
            and old["manifest_digest"] != new["manifest_digest"],
            "expected distinct authorized candidate above the factory floor")
    run = {"boot_address": boot["address"], "boot_size": boot["size"],
            "partitions": {k: [facts["base"] + offset, size] for k, (offset, size)
                           in profile["partitions"].items()},
            "board": profile["board"], "device": profile["device"], "boot_version": profile["boot_version"],
            "strategy": profile["strategy"], "hardware_revision": profile["hardware_revision"],
            "max_attempts": profile["max_attempts"],
            "board_sha256": factory.digest(args.board.read_bytes()),
            "device_sha256": factory.digest((board_config.DEVICES / (profile["device"] + ".toml")).read_bytes()),
            "factory_sha256": facts["sha256"], "boot_sha256": args.boot_sha256.lower(),
            "boot_partition_sha256": factory.digest(boot_region), "app_key_sha256": factory.digest(public),
            "root_key_sha256": factory.digest(root) if root else None,
            "candidate_sha256": factory.digest(candidate), "candidate_size": len(candidate),
            "checkpoints": checkpoints(profile, len(candidate)),
            "old_manifest": old["manifest_digest"], "old_size": len(old_bytes),
            "old_counter": old["security_counter"], "old_sha256": record["sha256"],
            "candidate_manifest": new["manifest_digest"],
            "candidate_counter": new["security_counter"], "candidate_version": new["version"]}
    requested = getattr(args, "work_order", None)
    if requested:
        order = next((o for o in work_orders.orders(profile, len(candidate))
                      if o["id"] == requested and o["domain"] == "app"), None)
        require(order, "work order requires a matching APP assembly and candidate")
        run["work_order"] = order
    return run, candidate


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


class CapturedStatus(uff_update.Client):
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


def uart_pair(reply, name, output):
    pair = reply["uart"][name]
    tx = decode_blob(pair["request"], 4096)
    rx = decode_blob(pair["response"], 4096)
    (output / (name + ".tx.bin")).write_bytes(tx)
    (output / (name + ".rx.bin")).write_bytes(rx)
    return CapturedStatus(tx, rx)


def uart_status(reply, name, output):
    return uart_pair(reply, name, output).status()


def check_boot(reply, run, output):
    size = run["partitions"]["boot"][1]
    require("boot_partition" in reply, "missing protected boot readback")
    raw = decode_blob(reply["boot_partition"], size)
    output.write_bytes(raw)
    require(len(raw) == size and factory.digest(raw) == run["boot_partition_sha256"],
            "protected boot partition differs from the authorized factory bytes")


def check_primary(reply, run, output):
    candidate = run["expect"] == "confirmed"
    size = run["candidate_size"] if candidate else run["old_size"]
    digest = run["candidate_sha256"] if candidate else run["old_sha256"]
    raw = decode_blob(reply["primary_image"], size)
    output.write_bytes(raw)
    require(len(raw) == size and factory.digest(raw) == digest,
            "primary readback differs from the expected signed APP")


def reset_observation(reply, run, output):
    csr, mask = work_orders.RCC_CSR[run["device"]]
    values = {}
    for name in ("before", "restart"):
        raw = decode_blob(reply["rcc_csr_" + name], 4)
        (output / ("rcc-csr-" + name + ".bin")).write_bytes(raw)
        require(len(raw) == 4, "expected a complete RCC_CSR word")
        values[name] = int.from_bytes(raw, "little")
    require(not (values["before"] & mask) and values["restart"] & mask,
            "no newly observed power reset flag")
    return dict(values, rcc_csr_address=csr, power_reset_mask=mask)


def assess(reply, station, run, output):
    raw = decode_blob(reply["waveform"], 2 * 1024 * 1024)
    (output / "vdd.csv").write_bytes(raw)
    power = waveform(raw, station)
    trace = decode_blob(reply["trigger_trace"], 128 * 1024)
    (output / "trigger.bin").write_bytes(trace)
    states = {name: uart_status(reply, name, output) for name in OBSERVATIONS}
    before, restart, final = (states[k] for k in OBSERVATIONS)
    for obs in states.values():
        require(obs["transaction"] == run["transaction"]
                and obs["total"] == run["candidate_size"]
                and obs["manifest_digest"] == run["candidate_manifest"]
                and 0 <= obs["committed"] <= obs["received"] <= obs["total"],
                "UART observations belong to a different transaction/image or violate bounds")
    phases = {"download-start": "DOWNLOADING", "download-checkpoint": "DOWNLOADING", "trial": "TRIAL", "swap-copy": "INSTALLING"}
    if run["case"] == "swap-copy" and "work_order" in run and before["phase"] == "READY":
        # The reference board steps installation before servicing each UART byte.
        # A complete STATUS frame can outlast all steps. Bind READY to ACTIVATE
        # and to the physical write address rather than requiring a stalled CPU.
        command = uart_pair(reply, "activate", output)
        op, tag, body = command.sent
        require(op == uff_update.ACTIVATE and body == run["transaction"].to_bytes(8, "little")
                and command.received == (op | 0x80, tag, bytes(4)), "invalid pre-cut ACTIVATE evidence")
    elif run["case"] in phases:
        require(before["phase"] == phases[run["case"]], "wrong pre-cut phase")
    if run["case"] == "state-marker":
        require(before["phase"] in ("DOWNLOADING", "READY", "INSTALLING", "REVERTING", "TRIAL", "CONFIRMING"),
                "expected an active transaction before the marker cut")
    if run["case"] in ("download-start", "download-checkpoint"):
        require(before["committed"] == 0 if run["case"] == "download-start"
                else before["committed"] in run["checkpoints"], "wrong physical download checkpoint")
        require(restart["received"] == restart["committed"] and
                restart["committed"] in [0, before["total"], *run["checkpoints"]]
                and restart["committed"] >= before["committed"], "durable checkpoint lost")
        if "work_order" in run:
            expected_offset = 0 if run["case"] == "download-start" else run["checkpoints"][0]
            require(restart["phase"] == "DOWNLOADING" and
                    before["committed"] == restart["committed"] == expected_offset,
                    "unexpected phase or checkpoint immediately after the download cut")
    if run["expect"] == "confirmed":
        require(final["phase"] == "IDLE" and final["last_result"] == "CONFIRMED"
                and final["confirmed_manifest_digest"] == run["candidate_manifest"]
                and final["security_floor"] >= run["candidate_counter"],
                "candidate confirmation or security floor mismatch")
        if "work_order" in run:
            require(final["confirmed_slot"] == "PRIMARY" and final["security_floor"] == run["candidate_counter"]
                    and final["committed"] == final["received"] == final["total"],
                    "inconsistent final confirmed slot, checkpoint or floor")
    elif run["expect"] == "rolled-back":
        require(final["phase"] == "IDLE" and final["last_result"] == "ROLLED_BACK"
                and final["confirmed_slot"] is not None
                and final["confirmed_manifest_digest"] == run["old_manifest"]
                and final["security_floor"] == before["security_floor"] <= run["old_counter"],
                "previous authenticated image was not restored")
    else:
        require(final["phase"] == "RECOVERY" and final["confirmed_slot"] is None,
                "expected an explicit recovery state")
    if run.get("work_order", {}).get("id") == "direct-rescue-reinstall":
        require(final["last_result"] == "FAILED" and final["attempts"] == run["max_attempts"]
                and final["security_floor"] == before["security_floor"] == run["old_counter"],
                "expected trial budget exhaustion at the old security floor")
        repair = uart_status(reply, "repair", output)
        require(repair["transaction"] == run["repair_transaction"]
                and repair["phase"] == "IDLE" and repair["last_result"] == "CONFIRMED"
                and repair["confirmed_slot"] == "PRIMARY"
                and repair["manifest_digest"] == repair["confirmed_manifest_digest"] == run["old_manifest"]
                and repair["received"] == repair["committed"] == repair["total"] == run["old_size"]
                and repair["security_floor"] == run["old_counter"],
                "repair transaction did not confirm the signed factory APP")
        states["repair"] = repair
    if run.get("work_order", {}).get("id") == "swap-restore-old":
        require(final["attempts"] == run["max_attempts"] and final["confirmed_slot"] == "PRIMARY"
                and final["security_floor"] == run["old_counter"],
                "rollback did not restore the primary slot and factory floor after the trial budget")
    return power, states


def run_case(args):
    station = load_station(args.station)
    artifacts, image = inputs(args)
    case, expect = args.case, args.expect
    order = artifacts.get("work_order")
    if order:
        require(case in (None, order["case"]) and expect in (None, order["expect"]), "conflicting work order")
        case, expect = order["case"], order["expect"]
    require(case in board_cases(artifacts["strategy"], artifacts["checkpoints"]), "case unsupported by selected product strategy")
    require(expect in ("confirmed", "rolled-back", "recovery"), "expected APP outcome required")
    require(expect != "rolled-back" or artifacts["strategy"] == "swap", "no old-image rollback")
    require(station["board"] == artifacts["board"] and station["device"] == artifacts["device"],
            "station and factory board mismatch")
    require(args.authorization == station["authorization"], "station authorization mismatch")
    number(args.transaction, "transaction", 2, 2**64 - 1)
    execution = dict(artifacts, case=case, expect=expect, transaction=args.transaction)
    if order:
        if order["id"] in ("direct-rescue-reinstall", "swap-restore-old"):
            require(artifacts["candidate_counter"] > artifacts["old_counter"],
                    "trial failure work order requires a candidate above the factory floor")
        if order["id"] == "direct-rescue-reinstall":
            require(args.transaction < 2**64 - 1, "no later transaction available for repair")
            execution["repair_transaction"] = args.transaction + 1
    args.out.mkdir(parents=True, exist_ok=False)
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
        if order:
            check_boot(identified, execution, args.out / "boot-before.bin")
        if station["kind"] == "physical":
            report["physical_hil"] = "attempted"
        result = invoke(station, dict(common, action="capture", candidate=base64.b64encode(image).decode()), args.out)
        require(result.get("identity") == identity and result.get("nonce") == nonce
                and result.get("case") == case, "capture identity, run or trigger mismatch")
        if order:
            require(result.get("work_order") == order["id"], "captured another work order")
            address = number(result.get("trigger_address"), "trigger address", 0, 2**32 - 1)
            require(result.get("trigger_operation") == order["operation"], "wrong trigger operation")
            require(any(start <= address < start + size for start, size in order["address_windows"]),
                    "trigger address outside work order windows")
            report["trigger_address"] = address
            check_boot(result, execution, args.out / "boot-after.bin")
            check_primary(result, execution, args.out / "primary-final.ufi")
            report["reset"] = reset_observation(result, execution, args.out)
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
        if order:
            report["work_orders_sha256"] = factory.digest(Path(work_orders.__file__).read_bytes())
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
    run.add_argument("--work-order", help="APP work order from plan, including protected readbacks")
    run.add_argument("--case", choices=CASES)
    run.add_argument("--expect", choices=("confirmed", "rolled-back", "recovery"))
    run.add_argument("--transaction", type=int, required=True)
    run.add_argument("--authorization", required=True)
    args = parser.parse_args()
    try:
        if args.action == "plan":
            print(json.dumps(board_plan(args.board), indent=2))
        else:
            run_case(args)
    except (OSError, ValueError, KeyError, TypeError, subprocess.SubprocessError) as err:
        parser.exit(2, f"{err}\n")


if __name__ == "__main__":
    main()
