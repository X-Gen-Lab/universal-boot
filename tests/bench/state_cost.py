"""Compare device storage calls on identical signed F103/Direct and F407/Swap upgrades."""
import argparse
import csv
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(ROOT / "tools" / "image"))
import uff_image

BOARDS = ("nucleo-f103rb", "stm32f407g-disc1")
METRICS = ("reads", "read_bytes", "programs", "program_bytes", "erases", "erase_bytes", "syncs")


def generate_boards(source, directory, public):
    profiles = {}
    for board in BOARDS:
        out = directory / board
        subprocess.run([sys.executable, source / "tools/config/board_config.py", "--board",
                        source / "boards" / board / "board.toml", "--out", out,
                        "--public-key", public, "--key-id", "1"], check=True)
        profiles[board] = json.loads((out / "host.json").read_text())
    return profiles


def signed_fixtures(profile, directory, private):
    geometry = profile["partitions"]
    for generation, fraction in ((1, 2), (2, 3)):
        size = geometry["primary"][1] * fraction // 4 - profile["envelope_size"]
        pattern = bytes((i + generation) % 251 for i in range(251))
        payload = bytearray((pattern * ((size + 250) // 251))[:size])
        address = profile["addresses"]["primary"]
        struct.pack_into("<4I", payload, 0, profile["sram_base"] + 4096, address + 17,
                         address + 19, address + 21)
        payload[16:22] = b"\x00\xbf" * 3
        image = uff_image.pack_image(
            private, payload, version=f"{generation}.0.0", counter=generation, key_id=1,
            vendor=profile["vendor_id"], product=profile["product_id"],
            component=profile["component_id"], link_address=address,
            envelope_size=profile["envelope_size"])
        (directory / f"{generation}.ufi").write_bytes(image)
    return {
        "strategy": profile["strategy"], "partition_bytes": geometry,
        "program_unit_bytes": profile["program_unit"], "sector_boundaries": profile["sector_boundaries"],
        "old_image_bytes": (directory / "1.ufi").stat().st_size,
        "new_image_bytes": (directory / "2.ufi").stat().st_size,
        "candidate_payload_sha256": hashlib.sha256(payload).hexdigest(),
    }


def measure(executable, directory):
    csv_text = subprocess.check_output([executable, directory / "1.ufi", directory / "2.ufi"], text=True)
    phases = {}
    wear = {}
    for phase, scope, *values in csv.reader(csv_text.splitlines()):
        if phase == "wear":
            wear[scope] = int(values[0])
        else:
            phases.setdefault(phase, {})[scope] = dict(zip(METRICS, map(int, values), strict=True))
    journal = {m: sum(phase[page][m] for phase in phases.values() for page in ("state0", "state1"))
               for m in METRICS}
    return {"phases": phases, "journal_total": journal, "sector_erases_by_byte_offset": wear,
            "hottest_sector_erases": max(wear.values())}


def arm_frames(cc, source, build, cpu):
    flags = [f"-mcpu={cpu}", "-mthumb", "-mfloat-abi=soft", "-ffreestanding", "-ffunction-sections",
             "-fdata-sections", "-fno-unwind-tables", "-fno-asynchronous-unwind-tables", "-Os",
             "-DNDEBUG", "-std=c11", "-fstack-usage"]
    obj = build / f"{cpu}.o"
    subprocess.run([cc, *flags, "-I", source / "include", "-c", source / "src/storage/state.c",
                    "-o", obj], check=True)
    frames = {}
    for line in obj.with_suffix(".su").read_text().splitlines():
        location, size, qualifier = line.split("\t")
        frames[location.rsplit(":", 1)[1]] = {"bytes": int(size), "qualifier": qualifier}
    size_tool = subprocess.check_output([cc, "-print-prog-name=size"], text=True).strip()
    sizes = subprocess.check_output([size_tool, obj], text=True).splitlines()[-1].split()
    return {"compiler": subprocess.check_output([cc, "--version"], text=True).splitlines()[0],
            "flags": flags, "function_frames": frames,
            "object_bytes": dict(zip(("text", "data", "bss"), map(int, sizes[:3]), strict=True))}


def build_and_measure(source, build, profiles, fixtures, arm_cc):
    subprocess.run(["cmake", "-S", HERE, "-B", build, "-DCMAKE_BUILD_TYPE=Release",
                    f"-DUFF_SOURCE={source}", f"-DUFF_PROFILES={profiles}"], check=True)
    subprocess.run(["cmake", "--build", build, "--parallel", os.getenv("CMAKE_BUILD_PARALLEL_LEVEL", "2")],
                   check=True)
    result = {
        "version": (source / "VERSION").read_text().strip(),
        "state_c_sha256": hashlib.sha256((source / "src/storage/state.c").read_bytes()).hexdigest(),
        "boards": {board: measure(build / board, fixtures / board) for board in BOARDS},
    }
    if arm_cc:
        result["state_arm"] = {cpu: arm_frames(arm_cc, source, build, cpu)
                               for cpu in ("cortex-m3", "cortex-m4")}
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--baseline-source", required=True, type=Path)
    parser.add_argument("--candidate-source", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--arm-cc", default=shutil.which("arm-none-eabi-gcc"),
                        help="GNU ARM compiler for optional per-function static stack and object sizes")
    parser.add_argument("--check-rc2", action="store_true", help="require the RC2 comparison gates")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="uff-state-cost-") as scratch:
        tmp = Path(scratch)
        private, public = tmp / "signer.pem", tmp / "signer.sec1"
        uff_image.keygen(private, public)
        sources = {"baseline": args.baseline_source.resolve(), "candidate": args.candidate_source.resolve()}
        profiles = {label: tmp / f"{label}-profiles" for label in sources}
        configs = {label: generate_boards(source, profiles[label], public) for label, source in sources.items()}
        for board in BOARDS:
            baseline, candidate = (configs[label][board] for label in sources)
            if {k: v for k, v in baseline.items() if k != "boot_version"} != {
                    k: v for k, v in candidate.items() if k != "boot_version"}:
                raise ValueError(f"{board} assemblies differ, select equivalent geometries for comparison")
        fixtures = profiles["candidate"]
        geometry = {b: signed_fixtures(configs["candidate"][b], fixtures / b, private) for b in BOARDS}
        report = {
            "model": "Native NOR with generated board assemblies, synthetic signed vectors, no physical timing",
            "sync_scope": "A device-wide fence is counted against its preceding mutation",
            "workload": "Start confirmed; cold boot, reset after one sector + 73 bytes, resume, install, trial and confirm",
            "profiles": geometry,
        }
        for label, source in sources.items():
            report[label] = build_and_measure(source, tmp / label, profiles[label], fixtures, args.arm_cc)
        gates = {}
        for board in BOARDS:
            old, new = (report[label]["boards"][board] for label in sources)
            a, b = old["journal_total"], new["journal_total"]
            gates[board] = {
                "fewer_journal_reads": b["reads"] < a["reads"],
                "same_verified_read_volume": b["read_bytes"] == a["read_bytes"],
                "same_journal_writes_and_barriers": all(b[m] == a[m] for m in
                    ("programs", "program_bytes", "erases", "erase_bytes", "syncs")),
                "same_per_sector_wear": old["sector_erases_by_byte_offset"] == new["sector_erases_by_byte_offset"],
            }
        report["rc2_comparison_gates"] = gates
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + "\n")
    if args.check_rc2 and not all(result for board in gates.values() for result in board.values()):
        raise SystemExit("RC2 state cost comparison failed")


if __name__ == "__main__":
    main()
