"""Verify two releases of the native bootloader, offline tools and online host.

Inputs are already-built native programs and wheels. No checkout is imported by
any test process. A JSON report and a replay ZIP with signed RC1 artifacts and
seven durable NOR snapshots are written next to one another. Use --help for inputs.
"""

import argparse
from email.parser import BytesParser
import hashlib
import itertools
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import venv
from zipfile import ZIP_DEFLATED, ZipFile

VERSIONS = ("baseline", "candidate")
PARTS = ("device", "tools", "host")
WORKER = Path(__file__).with_name("compatibility_worker.py").resolve()
CHECKPOINT_SOURCE = WORKER.with_name("native_checkpoint.c")
CHECKPOINTS = ("downloading", "ready", "install-start", "swap-scratch", "swap-primary", "trial", "confirming")
PUBLIC_INPUTS = ("release.sec1", "image.sec1", "site.json", "release.ufr",
                 "control.ufi", "supply.ufi", "previous.ufi", "wrong-product.ufi")


def sha256(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def wheel_version(path, distribution):
    with ZipFile(path) as wheel:
        names = [p for p in wheel.namelist() if p.endswith(".dist-info/METADATA")]
        if len(names) != 1:
            raise ValueError(f"invalid wheel metadata in {path}")
        data = BytesParser().parsebytes(wheel.read(names[0]))
    if data["Name"] != distribution or not data["Version"]:
        raise ValueError(f"expected {distribution} distribution in {path}")
    return data["Version"]


def run(python, *arguments, cwd):
    result = subprocess.run([python, "-I", *arguments], cwd=cwd, text=True,
                            capture_output=True, timeout=120)
    if result.returncode:
        raise RuntimeError(f"{arguments}: {result.stderr or result.stdout}")
    return result.stdout.strip()


def accepts_tools(host_wheel, tools_version):
    from packaging.requirements import Requirement

    with ZipFile(host_wheel) as wheel:
        meta, = (name for name in wheel.namelist() if name.endswith(".dist-info/METADATA"))
        fields = BytesParser().parsebytes(wheel.read(meta))
    requirements = [Requirement(r) for r in fields.get_all("Requires-Dist", [])]
    return all(req.specifier.contains(tools_version, prereleases=True)
               for req in requirements if req.name == "universal-boot-tools")


def install(directory, tools, host, expected, wheelhouse):
    venv.EnvBuilder(with_pip=True).create(directory)
    python = directory / "bin" / "python"
    run(python, "-m", "pip", "--isolated", "--disable-pip-version-check", "install",
        "--no-index", *(["--find-links", wheelhouse] if wheelhouse else []), tools, host, cwd=directory)
    actual = json.loads(run(python, WORKER, "versions", cwd=directory))
    if actual != expected:
        raise ValueError(f"installed wheel versions {actual} differ from {expected}")
    return python


def load_commits(path):
    if path is None:
        return None
    commits = json.loads(path.read_text())
    if set(commits) != set(VERSIONS):
        raise ValueError("expected baseline and candidate source revisions")
    for revisions in commits.values():
        if set(revisions) != set(PARTS) or any(
                not re.fullmatch(r"[0-9a-f]{40}", rev) for rev in revisions.values()):
            raise ValueError("expected full device, tools and host Git commit hashes")
    return commits


def collect_inputs(args):
    report = {}
    files = {}
    commits = load_commits(args.source_commits)
    for generation in VERSIONS:
        report[generation], files[generation] = {}, {}
        for part in PARTS:
            option = "native" if part == "device" else part
            path = getattr(args, f"{generation}_{option}").resolve(strict=True)
            version = (getattr(args, f"{generation}_{part}_version")
                       or getattr(args, f"{generation}_version"))
            files[generation][part] = path
            item = {"filename": path.name, "sha256": sha256(path), "version": version}
            if part != "device":
                item["distribution_version"] = wheel_version(path, f"universal-boot-{part}")
            if commits:
                item["commit"] = commits[generation][part]
            report[generation][part] = item
    return files, report


def write_fixture(archive, samples, snapshots, provenance):
    # Explicit allowlist. The temporary signing keys never enter the archive.
    with ZipFile(archive, "w", compression=ZIP_DEFLATED) as out:
        for name in PUBLIC_INPUTS:
            out.write(samples / name, name)
        for snapshot in snapshots:
            out.write(samples / snapshot["file"], snapshot["file"])
        out.writestr("capture.json", json.dumps({"inputs": provenance, "snapshots": snapshots},
                                               sort_keys=True, indent=2) + "\n")


def build_checkpoint(source, library, work):
    source = source.resolve(strict=True)
    library = library.resolve(strict=True)
    port = source / "ports/native"
    version = (source / "VERSION").read_text().strip()
    binary = work / "baseline-checkpoint"
    subprocess.run(["cc", "-std=c11", "-O2", "-D_POSIX_C_SOURCE=200809L", f'-DUFF_BOOT_VERSION="{version}"',
                    "-I", source, "-I", source / "include", CHECKPOINT_SOURCE, port / "file_flash.c",
                    port / "ota.c", port / "can_link.c", library, "-o", binary], check=True)
    return binary, {"source_sha256": sha256(CHECKPOINT_SOURCE), "native_library_sha256": sha256(library),
                    "binary_sha256": sha256(binary), "boot_version": version,
                    "confirming_fault": "primary read I/O after durable APP confirmation intent"}


def replay_archive(archive, dest, python, native, boot_version, package):
    dest.mkdir()
    names = {*PUBLIC_INPUTS, "capture.json", *(label + ".nor" for label in CHECKPOINTS)}
    with ZipFile(archive) as source:
        entries = source.infolist()
        if (len(entries) != len(names) or {e.filename for e in entries} != names or
                any(e.file_size > 1024 * 1024 for e in entries)):
            raise ValueError("unexpected members or sizes in retained Native fixture")
        source.extractall(dest)
    if sha256(dest / "release.ufr") != package["sha256"]:
        raise ValueError("retained signed release differs from its original receipt")
    manifest = json.loads(run(python, "-m", "uff_release", "verify", dest / "release.ufr",
                              "--deployment", dest / "site.json", cwd=dest))
    if manifest != package["manifest"]:
        raise ValueError("retained release manifest differs from its receipt")
    for role in ("release", "image"):
        if sha256(dest / (role + ".sec1")) != package["public_key_sha256"][role]:
            raise ValueError(f"retained {role} public key differs from its receipt")
    results = json.loads(run(python, WORKER, "replay", native, dest, cwd=dest))
    if tuple(r["checkpoint"] for r in results) != CHECKPOINTS:
        raise ValueError("incomplete snapshot replay")
    if any(r["boot_version"] != boot_version for r in results):
        raise ValueError("unexpected candidate device SemVer during snapshot replay")
    return results


def compare_recoveries(previous, results, boot_version):
    historical = previous["recoveries"]
    historical_version = previous["inputs"]["candidate"]["device"]["version"]
    if any(row.get("boot_version") != historical_version for row in historical):
        raise ValueError("historical device SemVer differs from its recorded input")
    if any(row.get("boot_version") != boot_version for row in results):
        raise ValueError("replay device SemVer differs from the candidate under qualification")
    # Compare every observation in order. Only the identity of the reader can change.
    expected = [dict(row, boot_version=boot_version) for row in historical]
    if results != expected:
        raise ValueError("retained snapshots disagree with the originally observed device transitions")


def retained_replay(receipt, work, python, native, boot_version):
    previous = json.loads(receipt.read_text())
    file = previous["baseline_fixture"]
    name = file["filename"]
    if (Path(name).name != name or not name.endswith(".replay.zip") or
            not re.fullmatch(r"[0-9a-f]{64}", file["sha256"])):
        raise ValueError("invalid retained replay file reference")
    archive = receipt.parent / name
    if sha256(archive) != file["sha256"]:
        raise ValueError("retained replay ZIP differs from its recorded digest")
    results = replay_archive(archive, work / "retained", python, native, boot_version,
                             previous["packages"]["baseline"])
    compare_recoveries(previous, results, boot_version)
    return {"receipt_sha256": sha256(receipt), "filename": name, "sha256": file["sha256"],
            "recoveries": results}


def qualify(args, work, staging):
    files, inputs = collect_inputs(args)
    checkpoint, capture_provenance = build_checkpoint(args.baseline_source, args.baseline_library, work)
    if inputs["baseline"]["device"]["version"] != capture_provenance["boot_version"]:
        raise ValueError("baseline checkpoint source version differs from the requested native version")
    runtimes = {}
    incompatible = []
    for tools, host in itertools.product(VERSIONS, repeat=2):
        expected = {part: {field: inputs[gen][part][field] for field in ("version", "distribution_version")}
                    for part, gen in (("tools", tools), ("host", host))}
        if not accepts_tools(files[host]["host"], expected["tools"]["distribution_version"]):
            if tools == host:
                raise ValueError(f"{host} Host rejects the matching Tools distribution")
            incompatible.append({"tools": tools, "host": host, "reason": "Requires-Dist"})
            continue
        runtimes[tools, host] = install(work / f"env-{tools}-{host}", files[tools]["tools"],
                                         files[host]["host"], expected, args.wheelhouse)

    samples = {}
    packages = {}
    for producer in VERSIONS:
        samples[producer] = work / producer
        samples[producer].mkdir()
        packages[producer] = json.loads(run(runtimes[producer, producer], WORKER, "sign",
                                             samples[producer], cwd=work))
        for verifier in VERSIONS:
            manifest = json.loads(run(runtimes[verifier, verifier], "-m", "uff_release", "verify",
                samples[producer] / "release.ufr", "--deployment", samples[producer] / "site.json",
                cwd=work))
            if manifest != packages[producer]["manifest"]:
                raise ValueError(f"{verifier} verifier disagrees with {producer} signed manifest")
        packages[producer]["verified_by"] = list(VERSIONS)

    matrix = []
    for device, producer, host in itertools.product(VERSIONS, repeat=3):
        case = work / f"run-{device}-{producer}-{host}"
        case.mkdir()
        # The producer is independent of the SDK that the receiving Host can install.
        # Both release parsers have independently verified the signed input above.
        runtime_tools = producer if (producer, host) in runtimes else host
        row = json.loads(run(runtimes[runtime_tools, host], WORKER, "deploy", files[device]["device"],
                             samples[producer], case, cwd=work))
        if row["boot_version"] != inputs[device]["device"]["version"]:
            raise ValueError(f"{device} reported unexpected device SemVer {row['boot_version']}")
        if row["bundle_sha256"] != packages[producer]["sha256"]:
            raise ValueError(f"{host} deployed a different package from {producer}")
        matrix.append(dict(device=device, tools=producer, host=host, installed_tools=runtime_tools, **row))

    snapshots = json.loads(run(runtimes["baseline", "baseline"], WORKER, "capture", files["baseline"]["device"],
                               checkpoint, samples["baseline"], cwd=work))
    archive = staging / "baseline.zip"
    write_fixture(archive, samples["baseline"], snapshots, dict(inputs["baseline"], checkpoint=capture_provenance))
    # Run the replay from the artifact, once all baseline device processes are closed.
    python = runtimes["candidate", "candidate"]
    native = files["candidate"]["device"]
    version = inputs["candidate"]["device"]["version"]
    recoveries = replay_archive(archive, work / "replay", python, native, version, packages["baseline"])
    digest = sha256(archive)
    name = f"{args.output.stem}.{digest[:16]}.replay.zip"
    archive.rename(staging / name)
    report = {"schema": 1, "model": "file-backed-native", "physical": "not_executed",
              "inputs": inputs, "packages": packages, "incompatible_installs": incompatible, "matrix": matrix, "recoveries": recoveries,
              "baseline_fixture": {"filename": name, "sha256": digest, "checkpoint": capture_provenance}}
    if args.retained_report:
        report["retained_fixture"] = retained_replay(args.retained_report, work, python, native, version)
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for generation, version in zip(VERSIONS, ("1.0.0-rc.1", "1.0.0-rc.2")):
        for option in ("native", "tools", "host"):
            parser.add_argument(f"--{generation}-{option}", required=True, type=Path)
        parser.add_argument(f"--{generation}-version", default=version,
                            help="default expected SemVer for all three inputs")
        for part in PARTS:
            parser.add_argument(f"--{generation}-{part}-version", help="per-repository SemVer override")
    parser.add_argument("--source-commits", type=Path, help="baseline/candidate → device/tools/host Git SHAs")
    parser.add_argument("--baseline-source", type=Path, required=True, help="extracted historical Native source with its layout")
    parser.add_argument("--baseline-library", type=Path, required=True, help="libuff.a from the same Native build")
    parser.add_argument("--retained-report", type=Path, help="also replay the exact fixtures named by a previous receipt")
    parser.add_argument("--output", type=Path, required=True, help="write JSON and sibling .replay.zip")
    parser.add_argument("--wheelhouse", type=Path, help="offline third-party runtime dependencies")
    args = parser.parse_args()
    args.output = args.output.resolve()
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="uff-compat-") as temporary, tempfile.TemporaryDirectory(
            prefix=".uff-evidence-", dir=args.output.parent) as staged:
        staging = Path(staged)
        report = qualify(args, Path(temporary), staging)
        receipt = staging / "receipt.json"
        receipt.write_text(json.dumps(report, indent=2, sort_keys=True) + "\n")
        archive = staging / report["baseline_fixture"]["filename"]
        # The receipt always names immutable bytes, including across an interrupted rerun.
        archive.replace(args.output.parent / archive.name)
        receipt.replace(args.output)
    print(f"{len(report['matrix'])} release combinations and {len(report['recoveries'])} retained snapshots passed")


if __name__ == "__main__":
    main()
