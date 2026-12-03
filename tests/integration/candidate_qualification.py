"""Qualify the candidate against pinned public RC1 artifacts and emit release evidence."""

import argparse
from contextlib import contextmanager
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys
import tarfile
import tempfile


ROOT = Path(__file__).resolve().parents[2]
BASE_VERSION = "1.0.0-rc.1"
BASE_REVISIONS = {
    "device": "80816ea110b42855a0f8d4f79ba28f0a16803562",
    "tools": "7ba214cfd89ef5e867381e737cdb1c948faf4b9e",
    "host": "de0c8ee024708287259ca5df3ac19eb99d1413b2",
}
# These digests identify the artifacts that were downloaded and installed at RC1 sign-off.
BASE_ASSETS = {
    "device": ("universal-boot", "universal-boot-source-v1.0.0-rc.1.tar.gz",
               "ac5c9c8685f64bc9e5f7e8d1a2961cb667bc8b4c00669e3472dba92e8ee2710f"),
    "tools": ("universal-boot-tools", "universal_boot_tools-1.0.0rc1-py3-none-any.whl",
              "2441de97202c53e080add5fb0414fabb0ce5b77160d974a7eefe43f263d36159"),
    "host": ("universal-boot-host", "universal_boot_host-1.0.0rc1-py3-none-any.whl",
             "4fd35cdb02210c58cf7fdaf747bc2585be1eee693c24442dfd29103817683ada"),
}


def run(*args, **kwargs):
    subprocess.run(args, check=True, **kwargs)


def baseline_assets(work, cache):
    assets = {}
    for role, (repository, name, expected) in BASE_ASSETS.items():
        path = cache / name if cache else work / name
        if not cache:
            url = f"https://github.com/X-Gen-Lab/{repository}/releases/download/v{BASE_VERSION}/{name}"
            run("curl", "--fail", "--location", "--silent", "--show-error", "--retry", "3",
                "--proto", "=https", "--proto-redir", "=https", "--output", path, url)
        with path.open("rb") as source:
            if hashlib.file_digest(source, "sha256").hexdigest() != expected:
                raise ValueError(f"RC1 artifact digest mismatch for {name}")
        assets[role] = path
    with tarfile.open(assets["device"]) as archive:
        archive.extractall(work, filter="data")
    return assets, work / f"universal-boot-v{BASE_VERSION}"


def native_device(source, build):
    run("cmake", "-S", source, "-B", build, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
        "-DUFF_BUILD_NATIVE=ON")
    run("cmake", "--build", build, "--target", "uff_native", "--parallel", "2")
    return build / "ports/native/uff_native"


def wheel(source, dest):
    dest.mkdir()
    run(sys.executable, "-m", "pip", "--disable-pip-version-check", "wheel", "--no-deps",
        "--wheel-dir", dest, source)
    (result,) = dest.glob("*.whl")
    return result


def candidate_revisions(source, declared):
    revisions = json.loads(declared.read_text()) if declared else None
    if (source / ".git").exists():
        actual = {}
        for role, path in (("device", source), ("tools", source / "tools/image"),
                           ("host", source / "tools/update")):
            actual[role] = subprocess.check_output(
                ["git", "-C", path, "rev-parse", "HEAD"], text=True).strip()
            if subprocess.check_output(["git", "-C", path, "status", "--porcelain", "--untracked-files=no"]):
                raise ValueError(f"{role} has uncommitted changes; use clean release sources")
        if revisions is not None and revisions != actual:
            raise ValueError("declared revisions differ from the checkout")
        revisions = actual
    if not isinstance(revisions, dict) or set(revisions) != set(BASE_REVISIONS) or any(
            not isinstance(v, str) or not re.fullmatch(r"[0-9a-f]{40}", v) for v in revisions.values()):
        raise ValueError("expected exact device, tools, and host Git commit IDs")
    return revisions


@contextmanager
def evidence_directory(destination):
    output = destination.resolve()
    output.parent.mkdir(parents=True, exist_ok=True)
    if output.exists() and any(output.iterdir()):
        raise ValueError(f"choose an empty output directory to preserve the previous record: {output}")
    with tempfile.TemporaryDirectory(dir=output.parent, prefix=".uff-reports-") as staging:
        reports = Path(staging) / "reports"
        reports.mkdir()
        yield reports
        # Every test has succeeded. Publish the complete set on the destination filesystem.
        reports.replace(output)


def qualify(args, work, output):
    source = args.candidate_source.resolve()
    revisions = {"baseline": BASE_REVISIONS, "candidate": candidate_revisions(source, args.candidate_commits)}
    revision_file = output / "revisions.json"
    revision_file.write_text(json.dumps(revisions, indent=2) + "\n")
    artifacts, base = baseline_assets(work, args.baseline_assets)
    old_device = native_device(base, work / "baseline-build")
    new_device = native_device(source, work / "candidate-build")
    new_tools = args.candidate_tools or wheel(source / "tools/image", work / "tools-wheel")
    new_host = args.candidate_host or wheel(source / "tools/update", work / "host-wheel")
    wheelhouse = args.wheelhouse
    if wheelhouse is None:
        wheelhouse = work / "runtime-wheels"
        run(sys.executable, "-m", "pip", "download", "--only-binary=:all:", "--no-deps",
            "--require-hashes", "--dest", wheelhouse, "-r", ROOT / "tests/integration/runtime-requirements.txt")

    retained = ["--retained-report", args.retained_report] if args.retained_report else []
    run(sys.executable, ROOT / "tests/integration/compatibility_matrix.py",
        "--baseline-native", old_device, "--candidate-native", new_device,
        "--baseline-source", base, "--baseline-library", work / "baseline-build/libuff.a",
        "--baseline-tools", artifacts["tools"], "--candidate-tools", new_tools,
        "--baseline-host", artifacts["host"], "--candidate-host", new_host,
        "--baseline-version", BASE_VERSION, "--candidate-version", (source / "VERSION").read_text().strip(),
        "--candidate-tools-version", (source / "tools/image/VERSION").read_text().strip(),
        "--candidate-host-version", (source / "tools/update/VERSION").read_text().strip(),
        "--source-commits", revision_file, "--wheelhouse", wheelhouse, "--output", output / "compatibility.json", *retained)
    run(sys.executable, ROOT / "tests/bench/state_cost.py", "--baseline-source", base,
        "--candidate-source", source, "--check-rc2", "--output", output / "state-cost.json")
    for board, profile in (("nucleo-f103rb", "board"), ("stm32f407g-disc1", "board"),
                           ("stm32f407g-disc1", "two-stage")):
        with (output / f"hil-{board}-{profile}.json").open("w") as order:
            run(sys.executable, source / "tools/hil/qualify.py", "plan", "--board",
                source / "boards" / board / f"{profile}.toml", stdout=order)
    run(sys.executable, source / "tools/image/benchmarks/release_memory.py", "--baseline-root",
        base / "tools/image", "--candidate-root", source / "tools/image", "--output", output / "release-memory.json")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output-dir", required=True, type=Path)
    parser.add_argument("--candidate-source", type=Path, default=ROOT)
    parser.add_argument("--baseline-assets", type=Path, help="directory containing the three pinned RC1 downloads")
    parser.add_argument("--candidate-tools", type=Path, help="use the actual published Tools wheel")
    parser.add_argument("--candidate-host", type=Path, help="use the actual published Host wheel")
    parser.add_argument("--candidate-commits", type=Path, help="revision map from the release for an extracted source archive")
    parser.add_argument("--retained-report", type=Path, help="replay the exact archive referenced by an earlier qualification")
    parser.add_argument("--wheelhouse", type=Path, help="pre-fetched runtime dependencies for offline replay")
    args = parser.parse_args()
    if bool(args.candidate_tools) != bool(args.candidate_host):
        parser.error("provide both candidate wheels together")
    with tempfile.TemporaryDirectory(prefix="uff-qualify-") as directory:
        with evidence_directory(args.output_dir) as reports:
            qualify(args, Path(directory), reports)
