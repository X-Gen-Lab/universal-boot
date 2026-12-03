"""Download a published candidate, install its SDK/wheels, and replay the qualification."""

import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys
import tarfile
import tempfile

from candidate_qualification import evidence_directory


OWNER = "X-Gen-Lab"
DEVICE = "universal-boot"


def tag_commit(repo, tag):
    url = f"https://github.com/{OWNER}/{repo}.git"
    ref = f"refs/tags/{tag}"
    rows = subprocess.check_output(["git", "ls-remote", url, ref, ref + "^{}"], text=True)
    refs = {name: sha for sha, name in (row.split() for row in rows.splitlines())}
    return refs.get(ref + "^{}") or refs[ref]


def fetch(repo, tag, name, dest):
    url = f"https://github.com/{OWNER}/{repo}/releases/download/{tag}/{name}"
    path = dest / name
    subprocess.run(["curl", "--fail", "--location", "--silent", "--show-error", "--retry", "3",
                    "--proto", "=https", "--proto-redir", "=https", "--output", path, url], check=True)
    return path


def download(repo, tag, directory, expected=None):
    directory.mkdir()
    manifest = fetch(repo, tag, "SHA256SUMS", directory)
    checksums = {}
    for line in manifest.read_text().splitlines():
        match = re.fullmatch(r"([0-9a-f]{64})  ([A-Za-z0-9][A-Za-z0-9_.+-]*)", line)
        if not match or match[2] in checksums:
            raise ValueError(f"malformed checksum list in {repo}")
        checksums[match[2]] = match[1]
    if expected is None:
        if len(checksums) != 1 or not next(iter(checksums)).endswith(".whl"):
            raise ValueError(f"expected a single release wheel in {repo}")
    elif set(checksums) != expected:
        raise ValueError(f"incomplete or unexpected assets in {repo}")
    for name, digest in checksums.items():
        with fetch(repo, tag, name, directory).open("rb") as stream:
            if hashlib.file_digest(stream, "sha256").hexdigest() != digest:
                raise ValueError(f"release artifact digest mismatch: {name}")
    return checksums


def verify(tag, output, work):
    if not re.fullmatch(r"v[0-9]+\.[0-9]+\.[0-9]+(?:[-+][A-Za-z0-9.+-]+)?", tag):
        raise ValueError("expected a SemVer release tag")
    output.mkdir(parents=True, exist_ok=True)
    kinds = ("source", "handbook", "qualification", "sdk-linux-x86_64")
    device_dir = work / "device"
    primary = download(DEVICE, tag, device_dir, {f"{DEVICE}-{k}-{tag}.tar.gz" for k in kinds})
    for filename in primary:
        with tarfile.open(device_dir / filename) as archive:
            archive.extractall(work, filter="data")
    source = work / f"{DEVICE}-{tag}"
    records = work / "evidence"
    revisions = json.loads((records / "candidate-qualification/revisions.json").read_text())["candidate"]
    device_commit = tag_commit(DEVICE, tag)
    if ((records / "source-commit.txt").read_text().strip() != device_commit or
            revisions["device"] != device_commit or (source / "VERSION").read_text().strip() != tag[1:]):
        raise ValueError("device tag, archived source and verification run disagree")
    receipts = {"device": {"repository": DEVICE, "tag": tag, "commit": device_commit, "sha256": primary}}
    wheels = {}
    for role, subdir in (("tools", "tools/image"), ("host", "tools/update")):
        repo = f"{DEVICE}-{role}"
        component_tag = "v" + (source / subdir / "VERSION").read_text().strip()
        sha = tag_commit(repo, component_tag)
        if sha != revisions[role]:
            raise ValueError(f"{repo} public tag differs from the verified dependency")
        hashes = download(repo, component_tag, work / role)
        wheels[role] = work / role / next(iter(hashes))
        receipts[role] = {"repository": repo, "tag": component_tag, "commit": sha, "sha256": hashes}
    for lang in ("en", "zh_CN"):
        for page in ("index", "contracts", "first-update", "qualification"):
            if not (work / "handbook" / lang / f"{page}.html").is_file():
                raise ValueError(f"missing handbook page {lang}/{page}")
    build = work / "consumer"
    subprocess.run(["cmake", "-S", source / "tests/integration/consumer", "-B", build, "-G", "Ninja",
                    "-DCMAKE_PREFIX_PATH=" + str(work / "uff-sdk")], check=True)
    subprocess.run(["cmake", "--build", build], check=True)
    subprocess.run(["ctest", "--test-dir", build, "--output-on-failure", "--no-tests=error"], check=True)
    revisions_file = work / "candidate.json"
    revisions_file.write_text(json.dumps(revisions))
    subprocess.run([sys.executable, source / "tests/integration/candidate_qualification.py",
                    "--output-dir", output, "--candidate-commits", revisions_file,
                    "--retained-report", records / "candidate-qualification/compatibility.json",
                    "--candidate-tools", wheels["tools"], "--candidate-host", wheels["host"]], check=True)
    receipts["installed_sdk_consumers"] = ["C11", "C++17"]
    receipts["physical_hil"] = "not_executed"
    (output / "published-inputs.json").write_text(json.dumps(receipts, indent=2) + "\n")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--tag", required=True)
    parser.add_argument("--output-dir", required=True, type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="uff-public-") as directory:
        with evidence_directory(args.output_dir) as reports:
            verify(args.tag, reports, Path(directory))
