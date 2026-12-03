"""Replay media written by the two released devices, or recapture RC2 from its source artifact."""

import argparse
import json
import os
from pathlib import Path
import shutil
import tarfile
import tempfile
from zipfile import ZIP_DEFLATED, ZipFile, ZipInfo

from candidate_qualification import native_device
from compatibility_matrix import build_checkpoint, compare_recoveries, sha256
import compatibility_worker as worker
import uff_update


FIXTURES = Path(__file__).resolve().parents[1] / "fixtures/recovery"
RC1 = "80816ea110b42855a0f8d4f79ba28f0a16803562"
RC2 = "5bf53b89bedd74c3869c762c857e80f12c39748c"
RC1_ZIP = "86b205665211b91628400fd70610d71299b4e00e99ea667ee0bcc70ac6ce3c56"
RC2_ZIP = "9b5a7433f102f5a6a5a346e31fa34ebfa872e03236265ece94ff46f4704c45b8"
RC2_READBACK = "142c0f8aa416f64d690ae38555eab4323d61cc6715fe38c81837e322fc74b478"
RC2_SOURCE = "8922c07ac6854442db6eeef82eb5662d92292bf63845782f428fa2216472fb9c"
TRANSACTION = 43
PUBLIC = ("image.sec1", "previous.ufi", "control.ufi")
EDGES = ("direct-begin", "direct-aborted", "copy-first", "copy-trial",
         "swap-reverse-scratch", "xip-trial", "xip-rolled-back")


def unpack(archive, expected, dest, members):
    worker.require(sha256(archive) == expected, f"fixture SHA-256 mismatch: {archive}")
    dest.mkdir()
    with ZipFile(archive) as reader:
        for name in members:
            (dest / name).write_bytes(reader.read(name))


def capture_edges(native, probe, samples):
    key, previous, image = (samples / name for name in PUBLIC)
    records = []
    flash = samples / "edges.nor"

    def save(label, phase, offset=0, step=0):
        target = samples / (label + ".nor")
        shutil.copyfile(flash, target)
        digest = sha256(target)
        status = worker.observe(probe, target, key, strategy=label.split("-")[0])
        worker.require((status["phase"], status["install_offset"], status["swap_step"],
                        status["transaction"]) == (phase, offset, step, TRANSACTION), (label, status))
        worker.require(sha256(target) == digest, f"observing {label} changed the medium")
        records.append({"checkpoint": label, "file": target.name, "status": status, "sha256": digest})

    for strategy in ("direct", "copy", "xip"):
        flash.unlink(missing_ok=True)
        command = worker.device_argv(native, key, flash, strategy=strategy, app="pass")
        with uff_update.open_client(command=command) as client:
            worker.require(client.device_info()["boot_version"] == "1.0.0-rc.2", "unexpected writer")
            worker.install(client, previous, 1)
            worker.confirmation(client, worker.image_fields(previous, key), 1)
            if strategy == "direct":
                client.begin(TRANSACTION, worker.envelope(image))
            else:
                client.prepare(image, transaction=TRANSACTION)
        if strategy == "direct":
            save("direct-begin", "DOWNLOADING")
            with uff_update.open_client(command=command) as client:
                client.abort(TRANSACTION)
            save("direct-aborted", "RECOVERY")
            continue
        worker.observe(probe, flash, key, "activate", strategy)
        if strategy == "copy":
            worker.observe(probe, flash, key, "step", strategy)
            save("copy-first", "INSTALLING", offset=4096)
            worker.observe(probe, flash, key, "trial", strategy)
            save("copy-trial", "TRIAL", offset=image.stat().st_size)
        else:
            worker.observe(probe, flash, key, "trial", strategy)
            save("xip-trial", "TRIAL")
            worker.observe(probe, flash, key, "rollback", strategy)
            save("xip-rolled-back", "IDLE")
    shutil.copyfile(samples / "trial.nor", flash)
    worker.observe(probe, flash, key, "rollback", "swap")
    worker.observe(probe, flash, key, "step", "swap")
    save("swap-reverse-scratch", "REVERTING", step=1)
    return {row["checkpoint"]: row for row in records}


def capture_rc2(source_archive, output, work, samples):
    worker.require(sha256(source_archive) == RC2_SOURCE, "unexpected RC2 source archive digest")
    with tarfile.open(source_archive) as archive:
        archive.extractall(work, filter="data")
    source = work / "universal-boot-v1.0.0-rc.2"
    native = native_device(source, work / "build")
    probe, provenance = build_checkpoint(source, work / "build/libuff.a", work)
    snapshots = worker.capture(native, probe, samples, TRANSACTION)
    edges = capture_edges(native, probe, samples)
    inputs = {"device": {"version": "1.0.0-rc.2", "commit": RC2, "sha256": sha256(native),
                          "source_archive_sha256": RC2_SOURCE}, "checkpoint": provenance}
    (samples / "capture.json").write_text(json.dumps({"inputs": inputs, "snapshots": snapshots},
                                                       sort_keys=True, indent=2) + "\n")
    (samples / "edges.json").write_text(json.dumps(edges, sort_keys=True, indent=2) + "\n")
    names = [row["file"] for row in [*snapshots, *edges.values()]]
    reference = FIXTURES / "rc2.zip"
    worker.require(sha256(reference) == RC2_ZIP, "frozen RC2 archive SHA-256 mismatch")
    with ZipFile(reference) as frozen:
        expected = json.loads(frozen.read("capture.json"))
        worker.require(expected["snapshots"] == snapshots and json.loads(frozen.read("edges.json")) == edges,
                       "recaptured statuses differ from the frozen RC2 histories")
        for name in names:
            worker.require(frozen.read(name) == (samples / name).read_bytes(),
                           f"recaptured RC2 medium differs at {name}")
    with tempfile.NamedTemporaryFile(dir=output.parent) as staged:
        with ZipFile(staged, "w") as archive:
            for name in sorted([*names, "capture.json", "edges.json"]):
                archive.writestr(ZipInfo(name), (samples / name).read_bytes(), compress_type=ZIP_DEFLATED)
        staged.flush()
        os.link(staged.name, output)
    print(f"Captured {len(snapshots)} Swap checkpoints and {len(edges)} strategy boundaries from {RC2}")


def replay_edges(native, samples):
    key, previous, image = (samples / name for name in PUBLIC)
    old, candidate = (worker.image_fields(path, key) for path in (previous, image))
    records = json.loads((samples / "edges.json").read_text())
    worker.require(set(records) == set(EDGES), "incomplete historical strategy coverage")
    for label in EDGES:
        row = records[label]
        source = samples / (label + ".nor")
        worker.require(sha256(source) == row["sha256"], f"damaged snapshot: {label}")
        flash = samples / "replay-edge.nor"
        shutil.copyfile(source, flash)
        strategy = label.split("-")[0]
        app = "rollback" if strategy == "xip" else "pass"
        command = worker.device_argv(native, key, flash, strategy=strategy, app=app)
        with uff_update.open_client(command=command) as client:
            status = client.status()
            worker.require(status["transaction"] == TRANSACTION
                           and status["manifest_digest"] == candidate["manifest_digest"], (label, status))
            if strategy == "direct":
                worker.require(status["phase"] == row["status"]["phase"] and
                               status["confirmed_slot"] is None and status["committed"] == 0, (label, status))
                client.abort(TRANSACTION)
                status = client.status()
                worker.require(status["phase"] == "RECOVERY" and status["last_result"] == "ABORTED"
                               and status["security_floor"] == old["security_counter"], (label, status))
                worker.install(client, image, TRANSACTION + 1)
                worker.confirmation(client, candidate, TRANSACTION + 1)
            elif strategy == "copy":
                worker.confirmation(client, candidate, TRANSACTION)
                worker.require(status["install_offset"] == status["total"] == image.stat().st_size, status)
            else:
                worker.require(status["phase"] == "IDLE" and status["last_result"] == "ROLLED_BACK" and
                               status["security_floor"] == old["security_counter"] and
                               status["confirmed_manifest_digest"] == old["manifest_digest"], (label, status))
                actual = client.query_image()
                worker.require(all(actual[field] == old[field] for field in actual), (label, actual))
                worker.require(status["confirmed_slot"] == "PRIMARY" and status["download_slot"] == "SECONDARY",
                               (label, status))
                if strategy == "swap":
                    worker.require(status["install_offset"] == client.slot_info("PRIMARY")["size"]
                                   and status["install_offset"] > status["total"], status)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="operation", required=True)
    replay = commands.add_parser("replay")
    replay.add_argument("native", type=Path)
    replay.add_argument("--version", help="expected device SemVer (defaults to this checkout)")
    capture = commands.add_parser("capture-rc2")
    capture.add_argument("source_archive", type=Path)
    capture.add_argument("output", type=Path)
    args = parser.parse_args()
    members = ["capture.json", *(name + ".nor" for name in worker.CHECKPOINTS)]
    with tempfile.TemporaryDirectory(prefix="uff-history-") as temp:
        work = Path(temp)
        rc1, rc2 = work / "rc1", work / "rc2"
        unpack(FIXTURES / "rc1.zip", RC1_ZIP, rc1, [*members, *PUBLIC])
        if args.operation == "capture-rc2":
            rc2.mkdir()
        else:
            unpack(FIXTURES / "rc2.zip", RC2_ZIP, rc2,
                   [*members, "edges.json", *(name + ".nor" for name in EDGES)])
        for name in PUBLIC:
            shutil.copyfile(rc1 / name, rc2 / name)
        if args.operation == "capture-rc2":
            capture_rc2(args.source_archive, args.output, work, rc2)
            return
        native = args.native.resolve()
        expected_version = args.version or (FIXTURES.parents[2] / "VERSION").read_text().strip()
        receipt = FIXTURES / "rc2-readback.json"
        worker.require(sha256(receipt) == RC2_READBACK, "original RC2 readback receipt SHA-256 mismatch")
        print(f"Native SHA-256 {sha256(native)}")
        for dest, revision, transaction in ((rc1, RC1, worker.TRANSACTION), (rc2, RC2, TRANSACTION)):
            capture = json.loads((dest / "capture.json").read_text())
            worker.require(capture["inputs"]["device"]["commit"] == revision, "wrong historical writer")
            results = worker.replay(native, dest, transaction)
            worker.require(all(row["boot_version"] == expected_version for row in results), "unexpected reader version")
            if revision == RC1:
                compare_recoveries(json.loads(receipt.read_text()), results, expected_version)
            print(f"{revision[:7]}: {len(results)} durable checkpoints resumed and confirmed by {expected_version}")
        replay_edges(native, rc2)
        print(f"{RC2[:7]}: {len(EDGES)} recovery boundaries passed ({', '.join(EDGES)})")


if __name__ == "__main__":
    main()
