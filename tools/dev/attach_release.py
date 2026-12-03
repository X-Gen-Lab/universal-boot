"""Attach an immutable release asset group and its digest file, resuming partial uploads."""

import argparse
import gzip
import hashlib
import json
from pathlib import Path
import subprocess
import tarfile
import tempfile


def validate_asset(path):
    if not path.is_file() or not path.stat().st_size:
        raise ValueError(f"empty release asset: {path.name}")
    if path.name.endswith((".tar.gz", ".tgz")):
        # tar's end-of-archive marker can precede the gzip checksum/footer.
        with gzip.open(path, "rb") as compressed:
            while compressed.read(1024 * 1024):
                pass
        with tarfile.open(path) as archive:
            if not any(member.isfile() and member.size > 0 for member in archive):
                raise ValueError(f"empty release archive: {path.name}")


def source_contents(path):
    """Compare the source tree the way Git tracks it, independent of tar metadata."""
    entries = {}
    with tarfile.open(path) as archive:
        for member in archive:
            if member.name in entries:
                raise ValueError(f"duplicate source archive entry: {member.name}")
            if member.isfile():
                with archive.extractfile(member) as src:
                    entries[member.name] = ("file", bool(member.mode & 0o111),
                                            hashlib.file_digest(src, "sha256").hexdigest())
            elif member.issym():
                entries[member.name] = ("symlink", member.linkname)
            elif not member.isdir():
                raise ValueError(f"unsupported source archive entry: {member.name}")
    return entries


def attach(repo, tag, manifest, files, temp):
    names = [path.name for path in files]
    if len(set(names)) != len(names) or manifest in names or Path(manifest).name != manifest:
        raise ValueError("expected distinct asset names and a plain checksum filename")
    release = json.loads(subprocess.check_output(
        ["gh", "release", "view", tag, "--repo", repo, "--json", "assets"], text=True))
    existing = {asset["name"]: asset for asset in release["assets"]}
    for name in {*names, manifest} & existing.keys():
        asset = existing[name]
        if asset["state"] != "uploaded" or asset["size"] <= 0:
            raise ValueError(f"incomplete release upload: {name}")
    for path in files:
        validate_asset(path)
    archived = temp / "published"
    archived.mkdir()

    def original(name):
        subprocess.run(["gh", "release", "download", tag, "--repo", repo, "--pattern", name,
                        "--dir", archived], check=True)
        path = archived / name
        if path.stat().st_size != existing[name]["size"]:
            raise ValueError(f"download size mismatch: {name}")
        return path

    def upload(path):
        subprocess.run(["gh", "release", "upload", tag, "--repo", repo, path], check=True)

    sums = []
    for path in sorted(files, key=lambda f: f.name):
        # Preserve the first upload (timestamps and test fixtures can differ on a retry).
        if path.name in existing:
            asset = original(path.name)
            validate_asset(asset)
            if path.name.startswith("universal-boot-source-") and source_contents(asset) != source_contents(path):
                raise ValueError(f"published source differs from the tagged tree: {path.name}")
        else:
            if manifest in existing:
                raise ValueError(f"published checksum list precedes missing {path.name}")
            upload(path)
            asset = path
        with asset.open("rb") as stream:
            sums.append(f"{hashlib.file_digest(stream, 'sha256').hexdigest()}  {path.name}\n")
    content = "".join(sums).encode("ascii")
    if manifest in existing:
        if original(manifest).read_bytes() != content:
            raise ValueError(f"existing release assets disagree with {manifest}")
    else:
        target = temp / manifest
        target.write_bytes(content)
        upload(target)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", required=True)
    parser.add_argument("--tag", required=True)
    parser.add_argument("--manifest", required=True)
    parser.add_argument("files", type=Path, nargs="+")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        attach(args.repo, args.tag, args.manifest, args.files, Path(work))
